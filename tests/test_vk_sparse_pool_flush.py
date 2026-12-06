"""Sparse dirty block uploads flush a bounded union of noncoherent cache atoms."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class SparsePoolFlush(unittest.TestCase):
    def test_cache_atom_union(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        start=source.index("// Dirty blocks arrive in ascending order.")
        end=source.index("\n}",source.index("static void pool_flush_finish(",start))+2
        body=source[start:end]
        sync=source.split("static void vk_pools_sync_(VkCommandBuffer cb) {",1)[1].split("\n}",1)[0]
        self.assertIn("pool_cache_sync(p, 0, 0, size);",sync)
        self.assertLess(sync.index("memcpy(p->shadow + off, lo + off, n)"),sync.index("pool_flush_add(&flush,p,off,off+n);"))
        self.assertLess(sync.index("if (p->baseline && !p->baseline_complete)"),sync.index("pool_flush_finish(&flush,p);"))
        self.assertLess(sync.index("pool_flush_finish(&flush,p);"),sync.index("p->stamp0 = p->stamp;"))
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t VkDeviceMemory;
typedef struct {int sType; const void *pNext; VkDeviceMemory memory; uint64_t offset,size;} VkMappedMemoryRange;
#define VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE 6
#define VK_WHOLE_SIZE UINT64_MAX
#define VKCHK(x) assert((x)==0)
typedef struct {uint64_t lo,hi;VkDeviceMemory mem;int noncoherent;} vkpool_t;
static struct {int dev;struct {struct {uint64_t nonCoherentAtomSize;} limits;} props;} V;
static uint64_t pool_size,bytes;static unsigned calls,ranges;
static unsigned char seen[4096];
static int mem_diag_on(void){return 0;}
static uint64_t mem_diag_ns(void){return 0;}
static void mem_diag_note(int phase,uint64_t t,uint64_t n){(void)phase;(void)t;(void)n;}
static int vkFlushMappedMemoryRanges(int dev,unsigned n,const VkMappedMemoryRange *r){(void)dev;calls++;ranges=n;uint64_t last=0,atom=V.props.limits.nonCoherentAtomSize;for(unsigned i=0;i<n;i++){assert(r[i].memory==1&&r[i].sType==VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE&&!r[i].pNext);uint64_t lo=r[i].offset,hi=r[i].size==VK_WHOLE_SIZE?pool_size:lo+r[i].size;assert(lo<hi&&hi<=pool_size&&lo%atom==0&&(hi==pool_size||hi%atom==0));assert(!i||lo>last);last=hi;bytes+=hi-lo;if(pool_size<=sizeof seen)memset(seen+lo,1,hi-lo);}return 0;}
''' + body + r'''
static void reset(uint64_t size,uint64_t atom){pool_size=size;V.props.limits.nonCoherentAtomSize=atom;bytes=calls=ranges=0;memset(seen,0,sizeof seen);}
static uint32_t rng=12345;static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
int main(void){vkpool_t p={0,64ull<<20,1,1};reset(p.hi,64);
 pool_flush_batch batch={0};pool_flush_add(&batch,&p,0,65536);pool_flush_add(&batch,&p,p.hi-65536,p.hi);pool_flush_finish(&batch,&p);
 printf("64 MiB separated dirty blocks: %llu bytes, %u calls, %u ranges\n",(unsigned long long)bytes,calls,ranges);fflush(stdout);assert(bytes==131072&&calls==1&&ranges==2);
 for(unsigned i=0;i<10000;i++){uint64_t size=1+rnd()%4096,atom=1ull<<(rnd()%10);p=(vkpool_t){0,size,1,1};reset(size,atom);batch=(pool_flush_batch){0};unsigned char expected[4096]={0};for(uint64_t lo=0;lo<size;lo+=8){if(rnd()%4)continue;uint64_t hi=size-lo<8?size:lo+8;pool_flush_add(&batch,&p,lo,hi);uint64_t start=lo-lo%atom,end=hi+(atom-hi%atom)%atom;if(end>size)end=size;memset(expected+start,1,end-start);}unsigned runs=0;uint64_t first=size,last=0;for(uint64_t k=0;k<size;k++)if(expected[k]){if(!k||!expected[k-1])runs++;if(first==size)first=k;last=k+1;}if(runs>64)memset(expected+first,1,last-first);uint64_t want=0;for(uint64_t k=0;k<size;k++)want+=expected[k];pool_flush_finish(&batch,&p);assert(bytes==want&&calls==!!want&&!memcmp(expected,seen,size)&&ranges==(runs>64?1:runs));}
 p=(vkpool_t){0,UINT64_MAX-15,1,1};reset(p.hi,64);batch=(pool_flush_batch){0};pool_flush_add(&batch,&p,UINT64_MAX-100,UINT64_MAX-20);pool_flush_finish(&batch,&p);assert(bytes==p.hi-((UINT64_MAX-100)/64)*64&&calls==1);p.noncoherent=0;reset(p.hi,64);batch=(pool_flush_batch){0};pool_flush_add(&batch,&p,0,64);pool_flush_finish(&batch,&p);assert(!calls);puts("10000 atom-coverage cases, bounded fallback, coherent bypass and tail PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
