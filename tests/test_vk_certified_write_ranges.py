"""Keep certified readback gaps untouched until range capacity requires a hull."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class CertifiedWriteRanges(unittest.TestCase):
    def test_sparse_and_capacity_coverage(self):
        src=(A/'gfx_vk_core.c').read_text()
        a=src.index('static void sub_gpu_wrote(uint64_t a, uint64_t n) {')
        fn=src[a:src.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
enum {GW_SUB=64};
typedef struct {int copied_pools,readback_ranges,ngw;struct {uint64_t lo,hi;} gw[GW_SUB];} vksub_t;
static vksub_t g_slot[1];static int g_cur=0;
'''+fn+r'''
static uint64_t total(void){uint64_t n=0;for(int k=0;k<g_slot[0].ngw;k++)n+=g_slot[0].gw[k].hi-g_slot[0].gw[k].lo;return n;}
static int covers(uint64_t x){for(int k=0;k<g_slot[0].ngw;k++)if(g_slot[0].gw[k].lo<=x&&x<g_slot[0].gw[k].hi)return 1;return 0;}
static uint32_t rnd=123456;static uint32_t next(void){rnd^=rnd<<13;rnd^=rnd>>17;rnd^=rnd<<5;return rnd;}
int main(void){
 vksub_t *s=g_slot;s->copied_pools=s->readback_ranges=1;
 sub_gpu_wrote(0,64);sub_gpu_wrote(65536,64);
 printf("tracked bytes: %llu\n",(unsigned long long)total());fflush(stdout);
 assert(s->ngw==2&&total()==128);
 sub_gpu_wrote(64,65472);assert(s->ngw==1&&total()==65600);
 sub_gpu_wrote(8,16);assert(s->ngw==1);
 s->ngw=0;s->readback_ranges=0;sub_gpu_wrote(0,64);sub_gpu_wrote(65536,64);
 assert(s->ngw==1&&total()==65600);
 s->ngw=0;s->readback_ranges=1;
 for(unsigned k=0;k<64;k++)sub_gpu_wrote(k*1024,4);
 assert(s->ngw==64);sub_gpu_wrote(65536,4);assert(s->ngw<=64);
 for(unsigned k=0;k<=64;k++)assert(covers(k*1024)&&covers(k*1024+3));
 for(unsigned it=0;it<2000;it++){
    unsigned char wanted[512]={0};s->ngw=0;
    for(unsigned k=0;k<100;k++){
        unsigned lo=next()%512,n=1+next()%12;if(n>512-lo)n=512-lo;
        memset(wanted+lo,1,n);sub_gpu_wrote(lo,n);assert(s->ngw<=64);
        for(unsigned j=0;j<512;j++)if(wanted[j])assert(covers(j));
    }
 }
 s->ngw=0;s->copied_pools=0;sub_gpu_wrote(1,1);assert(!s->ngw);
 puts("2000 randomized range histories PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=20)
