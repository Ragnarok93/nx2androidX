"""Empty direct compute grids bypass preparation, with diagnostic and scaled-state exceptions."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class EmptyDirectDispatch(unittest.TestCase):
    def test_actual_dispatch_entry(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        a=source.index("static void dispatch(const p_dispatch *d) {")
        b=source.index("    // Preflight before CPU-decoded descriptors",a)
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef struct {int32_t x,y,z;uint64_t ind;} p_dispatch;
typedef struct {int unused;} vkshader_t;
static vkshader_t shader;
static struct {vkshader_t *sh[6];int pass_open;} S;
static unsigned g_compute_attempts,g_compute_failed,preflights,lands,descriptors,emits;
static int g_rs_audit,g_pd_state,g_x_tracepass=-1,g_rs_replay,scaled,crumb,mdi;
static struct {int usage;} g_sc;
static int crumbs_on(void){return crumb;}
static int mdi_log_now(void){return mdi;}
static int vk_rs_cache_has_scaled(void){return scaled;}
#define VKRED_ONCE(...) ((void)0)
''' + source[a:b] + r'''
    (void)d; ++preflights; ++lands; S.pass_open=0; ++descriptors; ++emits;
}
static void reset(void){g_rs_audit=g_pd_state=g_rs_replay=scaled=crumb=mdi=g_sc.usage=0;g_x_tracepass=-1;S.pass_open=1;S.sh[5]=&shader;}
int main(void){(void)crumbs_on;(void)mdi_log_now;(void)vk_rs_cache_has_scaled;reset();for(int i=0;i<10000;i++){p_dispatch d={2,3,4,0};if(i%3==0)d.x=0;else if(i%3==1)d.y=0;else d.z=0;dispatch(&d);}printf("10000 empty direct requests: %u preflights, %u lands, %u descriptor preparations, %u emitted dispatches\n",preflights,lands,descriptors,emits);fflush(stdout);assert(g_compute_attempts==10000&&g_compute_failed==0&&!preflights&&!lands&&!descriptors&&!emits&&S.pass_open==1);
 for(int i=0;i<9;i++){reset();p_dispatch d={0,2,3,0};if(i==0)d.ind=123;else if(i==1)d.x=1;else if(i==2)g_rs_audit=1;else if(i==3)g_pd_state=1;else if(i==4)g_sc.usage=1;else if(i==5)g_x_tracepass=-2;else if(i==6)crumb=1;else if(i==7)mdi=1;else g_rs_replay=scaled=1;unsigned before=emits;dispatch(&d);assert(emits==before+1&&!S.pass_open);}
 reset();g_rs_replay=1;p_dispatch z={0,1,1,0};dispatch(&z);assert(emits==9&&S.pass_open);S.sh[5]=0;dispatch(&z);assert(g_compute_failed==1&&emits==9);puts("nonempty, indirect, capture, trace, scaled state and missing shader guards PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
