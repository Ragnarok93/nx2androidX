"""Batch independent uniform transfer regions without reordering or losing write tracking."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
class UniformTransferBatch(unittest.TestCase):
    def test_batch_limits_and_ordered_output(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        body=source.split("void vk_ubd_land(VkCommandBuffer cb) {",1)[1].split("\n}",1)[0]
        loop=body.split("    vk_img_barrier_all(cb);",2)[1]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t VkBuffer,VkDeviceSize,VkCommandBuffer;
typedef struct {uint64_t srcOffset,dstOffset,size;} VkBufferCopy;
static struct {uint64_t lo,hi;VkBuffer sb;VkDeviceSize so;} g_ubd[512];
static VkBuffer dst[512];static VkDeviceSize offset[512];static int g_nubd;
static unsigned commands,regions,writes;
static uint8_t source[2][4096],actual[2][4096],expected[2][4096];
static void vkCmdCopyBuffer(VkCommandBuffer cb,VkBuffer sb,VkBuffer db,unsigned count,const VkBufferCopy *r){
 assert(cb==1&&sb>=1&&sb<=2&&db>=3&&db<=4&&count>0&&count<=16);++commands;regions+=count;
 for(unsigned i=0;i<count;i++){assert(r[i].size&&r[i].srcOffset+r[i].size<=4096&&r[i].dstOffset+r[i].size<=4096);for(unsigned j=0;j<i;j++)assert(r[i].dstOffset>=r[j].dstOffset+r[j].size||r[j].dstOffset>=r[i].dstOffset+r[i].size);memcpy(actual[db-3]+r[i].dstOffset,source[sb-1]+r[i].srcOffset,r[i].size);}
}
static void sub_gpu_wrote(uint64_t a,uint64_t n){assert(writes<(unsigned)g_nubd);while(!dst[writes])++writes;assert(g_ubd[writes].lo==a&&g_ubd[writes].hi-a==n);++writes;}
static void emit(void){VkCommandBuffer cb=1;
''' + loop + r'''
}
static void add(unsigned sb,unsigned db,unsigned so,unsigned off,unsigned n){int i=g_nubd++;g_ubd[i].lo=10000+off;g_ubd[i].hi=g_ubd[i].lo+n;g_ubd[i].sb=sb;g_ubd[i].so=so;dst[i]=db;offset[i]=off;if(db)memcpy(expected[db-3]+off,source[sb-1]+so,n);}
static void check(void){emit();while(writes<(unsigned)g_nubd&&!dst[writes])++writes;assert(writes==(unsigned)g_nubd);assert(!memcmp(actual,expected,sizeof actual));}
static void reset(void){g_nubd=0;commands=regions=writes=0;memset(actual,0,sizeof actual);memset(expected,0,sizeof expected);}
int main(void){for(unsigned j=0;j<2;j++)for(unsigned i=0;i<4096;i++)source[j][i]=(uint8_t)(i*13+j*117+(i>>8));
 for(unsigned i=0;i<64;i++)add(1,3,i*8,i*16,8);
 check();printf("64 independent copies: commands=%u regions=%u\n",commands,regions);fflush(stdout);assert(commands==4&&regions==64);reset();
 add(1,3,0,0,16);add(1,3,16,8,16);add(1,3,32,24,8);check();assert(commands==2);reset();
 add(1,3,0,32,8);add(1,3,8,16,8);add(1,3,16,24,8);check();assert(commands==2);reset();
 add(1,3,0,0,8);add(2,3,8,8,8);add(2,4,16,16,8);add(2,0,24,24,8);add(2,4,32,32,8);check();assert(commands==4);reset();
 uint32_t rng=123;for(unsigned trial=0;trial<10000;trial++){unsigned count=1+trial%96;for(unsigned i=0;i<count;i++){rng=rng*1664525u+1013904223u;unsigned sb=1+(rng>>30)%2,db=3+(rng>>29)%2;if((rng&31)==0)db=0;unsigned n=1+(rng>>16)%64;unsigned so=(rng>>8)%4032;rng=rng*1664525u+1013904223u;unsigned off=(rng>>8)%4032;add(sb,db,so,off,n);}check();reset();}
 puts("10000 randomized transfer batches: byte equivalence, range isolation and ordered tracking PASS");return 0;}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
