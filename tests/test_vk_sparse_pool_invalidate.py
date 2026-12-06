"""Certified sparse readbacks invalidate only the required noncoherent atoms."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class SparsePoolInvalidate(unittest.TestCase):
    def test_cache_atom_union(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        start=source.index("static uint64_t pool_invalidate_sparse(")
        body=source[source.index("static unsigned pool_readback_union("):source.index("\n}",start)+2]
        copyback=source.split("static void pools_copy_back(const struct vksub *s) {",1)[1].split("\n}",1)[0]
        self.assertIn("if (s->readback_ranges) invalidated=pool_invalidate_sparse(p,writes,write_count);",copyback)
        self.assertIn("if (invalidated) pool_cache_sync(p,1,0,invalidated);",copyback)
        self.assertIn("if (!(p->flags & 0x2) && !s->readback_ranges)",copyback)
        self.assertLess(copyback.index("pool_invalidate_sparse(p,writes,write_count)"),copyback.index("pool_merge_back("))
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t VkDeviceMemory;
typedef struct {int sType;const void *pNext;VkDeviceMemory memory;uint64_t offset,size;} VkMappedMemoryRange;
#define VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE 6
#define VK_WHOLE_SIZE UINT64_MAX
#define VKCHK(x) assert((x)==0)
typedef struct {uint64_t lo,hi;VkDeviceMemory mem;int noncoherent;} vkpool_t;
enum { GW_SUB = 64 };
typedef struct { uint64_t lo, hi; } pool_write_span;
struct vksub {pool_write_span gw[GW_SUB];int ngw;};
static struct {int dev;struct {struct {uint64_t nonCoherentAtomSize;} limits;} props;} V;
static uint64_t bytes;static unsigned calls,ranges;
static uint64_t pool_size;static unsigned char seen[4096];
static int mem_diag_on(void){return 0;}
static uint64_t mem_diag_ns(void){return 0;}
static void mem_diag_note(int phase,uint64_t t,uint64_t n){(void)phase;(void)t;(void)n;}
static int vkInvalidateMappedMemoryRanges(int dev,unsigned n,const VkMappedMemoryRange *r){(void)dev;calls++;ranges=n;uint64_t last=0,atom=V.props.limits.nonCoherentAtomSize;for(unsigned i=0;i<n;i++){assert(r[i].memory==1&&r[i].sType==VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE&&!r[i].pNext);uint64_t lo=r[i].offset,hi=r[i].size==VK_WHOLE_SIZE?pool_size:lo+r[i].size;assert(lo<hi&&hi<=pool_size&&lo%atom==0&&(hi==pool_size||hi%atom==0));assert(!i||lo>last);last=hi;bytes+=hi-lo;if(pool_size<=sizeof seen)memset(seen+lo,1,hi-lo);}return 0;}
''' + body + r'''
static uint64_t invalidate(vkpool_t *pool,const struct vksub *s){
    pool_write_span buffer[GW_SUB];
    unsigned count=pool_readback_union(buffer,s->gw,(unsigned)s->ngw);
    for(unsigned i=1;i<count;i++) assert(buffer[i-1].hi<buffer[i].lo);
    return pool_invalidate_sparse(pool,buffer,count);
}
static void reset(uint64_t size,uint64_t atom){pool_size=size;V.props.limits.nonCoherentAtomSize=atom;bytes=calls=ranges=0;memset(seen,0,sizeof seen);}
static uint32_t rng=12345;static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
int main(void){
 vkpool_t p={100,100+(64ull<<20),1,1};struct vksub s={.ngw=2,.gw={{100,164},{100+(64ull<<20)-64,100+(64ull<<20)}}};reset(p.hi-p.lo,64);uint64_t got=invalidate(&p,&s);printf("64 MiB separated writes: %llu bytes, %u calls, %u ranges\n",(unsigned long long)got,calls,ranges);fflush(stdout);assert(got==128&&bytes==128&&calls==1&&ranges==2);
 for(unsigned i=0;i<10000;i++){uint64_t size=1+rnd()%4096,atom=1ull<<(rnd()%10);p=(vkpool_t){100,100+size,1,1};s.ngw=rnd()%65;unsigned char expected[4096]={0};reset(size,atom);for(int j=0;j<s.ngw;j++){uint64_t lo=rnd()%(size+200),hi=lo+1+rnd()%500;s.gw[j].lo=lo;s.gw[j].hi=hi;for(uint64_t k=0;k<size;k++){uint64_t base=k-k%atom,top=base+atom;if(top>size)top=size;if(lo<p.lo+top&&p.lo+base<hi)expected[k]=1;}}uint64_t want=0;for(uint64_t k=0;k<size;k++)want+=expected[k];got=invalidate(&p,&s);assert(got==want&&bytes==want&&calls==!!want&&!memcmp(expected,seen,size));}
 p=(vkpool_t){0,UINT64_MAX-15,1,1};s.ngw=1;s.gw[0].lo=UINT64_MAX-100;s.gw[0].hi=UINT64_MAX-20;reset(p.hi,64);got=invalidate(&p,&s);assert(got==p.hi-(s.gw[0].lo/64)*64&&calls==1);p.noncoherent=0;reset(p.hi,64);assert(!invalidate(&p,&s)&&!calls);puts("10000 atom-coverage cases, coherent bypass and allocation tail PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=20)
