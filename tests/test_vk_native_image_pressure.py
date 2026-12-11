"""Native texture playback also reclaims completely empty image slabs."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class NativeImagePressure(unittest.TestCase):
    def test_pressure_gate_and_empty_only_reclaim(self):
        s=(A/'gfx_vk_core.c').read_text()
        start=s.index('        // All devices allocate upload scratch;',s.index('static void *zcf_pressure_main('))
        monitor=s[start:s.index('        // Invalid observations',start)]
        i=s.index('static void bc_img_blocks_pressure(int pressure,int report_bc) {')
        trim=s[i:s.index('    // These are different ownership layers:',i)]+'}\n'
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include "gfx_vk_bc_pressure.h"
#include "gfx_vk_pool_pressure.h"
#define VKLOG(...) ((void)0)
enum {IMG_CLASSES=2};
typedef struct imgblk {unsigned m,nslot,nfree;uint64_t stride;struct imgblk *next;} imgblk;
static imgblk *g_imgblk[IMG_CLASSES];
static pthread_mutex_t g_imgblk_mu=PTHREAD_MUTEX_INITIALIZER;
static struct {int has_bc,bc_cpu_mask,dev;} V={1,0,1};
static _Atomic uint64_t g_bc_available_kb,g_bc_low_ns;
static uint64_t mem_diag_ns(void){return 1;}
static unsigned released,seen;
static void vkFreeMemory(int dev,unsigned mem,void *unused){assert(dev==1&&!unused);assert(!pthread_mutex_trylock(&g_imgblk_mu));pthread_mutex_unlock(&g_imgblk_mu);released++;seen|=1u<<mem;}
'''+trim+r'''
static void monitor(int trim,int valid,uint64_t available,uint64_t total){
'''+monitor+r'''
}
static imgblk *make(unsigned mem,unsigned slots,unsigned free_slots,imgblk *next){
    imgblk *b=malloc(sizeof *b);assert(b);*b=(imgblk){mem,slots,free_slots,65536,next};return b;
}
int main(void){
    const uint64_t total=8ull*1024*1024;
    imgblk *live=make(1,8,7,NULL);
    g_imgblk[0]=make(2,8,8,live);
    g_imgblk[1]=make(3,8,8,NULL);
    monitor(1,1,1200*1024,total);assert(!released);
    assert(atomic_load(&g_bc_available_kb)==1200*1024 && !atomic_load(&g_bc_low_ns));
    monitor(1,0,0,total);assert(!released&&!atomic_load(&g_bc_low_ns));
    monitor(0,1,800*1024,total);assert(!released&&atomic_load(&g_bc_low_ns)==1);
    monitor(1,1,800*1024,total);
    assert(released==2&&seen==12&&g_imgblk[0]==live&&!g_imgblk[1]);
    monitor(1,1,0,total);assert(released==2&&atomic_load(&g_bc_low_ns)==1);
    live->nfree=8;
    monitor(1,1,0,total);assert(released==3&&seen==14&&!g_imgblk[0]);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',
                            '-Wno-unused-but-set-variable','-fsanitize=undefined','-fno-sanitize-recover=all',
                            '-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
