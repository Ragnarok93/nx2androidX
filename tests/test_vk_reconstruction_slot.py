"""Reconstruction must not block the required real frame on an optional slot."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class ReconstructionSlot(unittest.TestCase):
    def test_busy_slot_uses_nonblocking_fallback(self):
        s=(A/'gfx_vk_spatial.h').read_text()
        start=s.index('    VkResult slot_result=spatial_wait(')
        body=s[start:s.index('    spatial_forget_fence(fence);',start)]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <string.h>
enum {VK_SUCCESS=0,VK_TIMEOUT=2,VK_ERROR_DEVICE_LOST=-4,SP_NATIVE=0};
typedef int VkResult;
#define SP_TEMPORAL 1
static struct {uint64_t report_slot_wait_ns;} g_spatial;
static struct {uint64_t ticket;unsigned resource_streak;} g_flow;
static int result,required_seen,releases,failures,bypasses,cancels;
static int spatial_wait(int fence,uint64_t *ns,int required){assert(fence==2&&ns==&g_spatial.report_slot_wait_ns);required_seen=required;return required&&result==VK_TIMEOUT?VK_SUCCESS:result;}
static void spatial_report(int req,int act,const char *why,uint64_t ticket){assert(req==1&&act==SP_NATIVE&&ticket==9&&!strcmp(why,"reconstruction GPU slot busy"));bypasses++;}
static void vk_quality_recovery_temporal_cancel(void){cancels++;}
static int reconstruct(void){int fence=2,requested=1,wants_flow=1;uint64_t ticket=9;
'''+body+r'''
    releases++;return 1;
submit_error: failures++;return -1;
recovery_failed: return 0;
}
int main(void){
    g_flow.ticket=8;g_flow.resource_streak=9;result=VK_TIMEOUT;
    assert(!reconstruct()&&!required_seen&&!releases&&!failures&&bypasses==1&&cancels==1);
    assert(!g_flow.ticket&&!g_flow.resource_streak);
    result=VK_SUCCESS;assert(reconstruct()==1&&releases==1);
    result=VK_ERROR_DEVICE_LOST;assert(reconstruct()==-1&&failures==1&&releases==1);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_reclaim_precedes_format_query_and_allocation(self):
        s=(A/'gfx_vk_spatial.h').read_text().split('static int spatial_image_ready(',1)[1].split('typedef struct { float sizes',1)[0]
        self.assertLess(s.index('spatial_wait(s->last_use'),s.index('vkGetPhysicalDeviceImageFormatProperties'))
        self.assertLess(s.index('vkGetPhysicalDeviceImageFormatProperties'),s.index('spatial_image_drop(s)'))
