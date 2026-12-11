"""An interrupted real source must recover before more optional work is admitted."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class PresentRecoveryAdmission(unittest.TestCase):
    def test_recovery_and_device_idle_proof(self):
        s=(A/'gfx_vk_present.c').read_text()
        a=s.index('    int fg_capacity_check=dm_fg_wants_input();')
        preflight=s[a:s.index('    dm_fg_set_present_compose_ns(',a)]
        a=s.index('static int present_wait_idle(void) {')
        idle=s[a:s.index('\n}',a)+2]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <pthread.h>
#include "gfx_vk_present_slot.h"
static uint32_t g_pi;
static unsigned g_present_fence_ready,polls,capacity,g_fg_wsi_relief;
static int g_pace_source_recovery,fg_enabled=1;
static int dm_fg_wants_input(void){return fg_enabled;}
static int present_slot_ready(unsigned slot){++polls;return !!(g_present_fence_ready&(1u<<slot));}
static void dm_fg_set_present_capacity(unsigned n){capacity=n;}
static void preflight(void){
'''+preflight+r'''
}
typedef int VkResult;
#define VK_SUCCESS 0
#define VKLOG(...) ((void)0)
pthread_mutex_t g_vk_queue_mu=PTHREAD_MUTEX_INITIALIZER;
static struct {int dev;} V;
static int g_present_failed,g_overlay_upload_slot,g_overlay_use_slot;
static int g_pfence[8],idle_result;
static VkResult vkDeviceWaitIdle(int dev){(void)dev;return idle_result;}
'''+idle+r'''
int main(void){
    unsigned checks=0;
    for(unsigned m=0;m<256;m++)for(unsigned off=0;off<16;off++){
        uint32_t cursor=UINT32_MAX-7+off;
        g_pi=cursor;g_present_fence_ready=m;g_pace_source_recovery=1;polls=0;
        preflight();assert(!capacity&&!polls&&g_pi==cursor);
        g_pace_source_recovery=0;preflight();
        unsigned expected=dm_present_preflight_capacity(dm_present_batch_cursor(cursor,m),present_slot_ready);
        assert(capacity==expected);checks++;
    }
    fg_enabled=0;g_pace_source_recovery=1;polls=0;preflight();assert(capacity==3&&!polls);
    printf("%u mask/cursor recovery and healthy admission pairs PASS\n",checks);
    checks=0;
    for(unsigned m=0;m<256;m++){
        for(unsigned k=0;k<8;k++)g_pfence[k]=(m&(1u<<k))?(int)k+1:0;
        g_present_fence_ready=0;g_present_failed=0;idle_result=0;
        g_overlay_upload_slot=3;g_overlay_use_slot=4;
        assert(present_wait_idle()&&g_present_fence_ready==m);
        assert(g_overlay_upload_slot==-1&&g_overlay_use_slot==-1);
        g_present_fence_ready=0;g_present_failed=1;
        assert(present_wait_idle()&&!g_present_fence_ready);
        g_present_failed=0;idle_result=-4;g_present_fence_ready=m&3;
        g_overlay_upload_slot=3;g_overlay_use_slot=4;
        assert(!present_wait_idle()&&g_present_failed&&g_present_fence_ready==(m&3));
        assert(g_overlay_upload_slot==3&&g_overlay_use_slot==4);checks+=3;
    }
    printf("%u idle proof, failed latch and device loss cases PASS\n",checks);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-pthread','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
