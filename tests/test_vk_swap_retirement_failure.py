"""A failed device-idle proof must prevent swapchain retirement and recreation."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class SwapRetirementFailure(unittest.TestCase):
    def test_failed_idle_retains_swapchain_and_stops_recreation(self):
        source = (ROOT/'gfx_vk_present.c').read_text()
        start = source.index('static int present_wait_idle(void)') if 'static int present_wait_idle(void)' in source else source.index('static void present_wait_idle(void)')
        wait = source[start:source.index('// Source-level GPU presentation estimate', start)]
        start = source.index('static void swap_destroy(void) {')
        destroy = source[start:source.index('// The objects of the rotated copy', start)]
        start = source.index('static int swap_make(void) {')
        make = source[start:source.index('    VkAndroidSurfaceCreateInfoKHR si', start)]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>
#define VK_SUCCESS 0
#define VK_NULL_HANDLE 0
#define VK_ERROR_DEVICE_LOST -4
#define VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR 1
typedef int VkResult;
typedef int ANativeWindow;
static struct { unsigned dev,inst; } V={1,1};
static int g_present_failed,idle_result;
static unsigned g_pfence[8]={1,2,3,4,5,6,7,8},g_present_fence_ready;
static int g_overlay_upload_slot,g_overlay_use_slot;
static unsigned g_swap,g_surf,g_pre,g_nsimg,g_sview[2],g_done_sem[2];
static unsigned waits,destroyed,resets,collects,creates;
static struct { uint64_t ticket; int policy; } g_flow;
static struct { uint64_t ticket,coordination_deferred_ticket; } g_spatial;
static struct { uint32_t width,height; } g_sext={1920,1080};
static int g_recon_source;
static ANativeWindow window1,window2,*g_win,*front;
pthread_mutex_t g_vk_queue_mu=PTHREAD_MUTEX_INITIALIZER;
static VkResult vkDeviceWaitIdle(unsigned dev) { assert(dev);++waits;return idle_result; }
static void vk_quality_recovery_fg_cancel(void) { ++resets; }
static void vk_quality_recovery_temporal_cancel(void) {}
static void pace_reset(void) {}
static void dm_flow_budget_invalidate(int *p) { (void)p; }
static void dm_recon_source_invalidate(int *p) { (void)p; }
static void vk_guest_flow_surface_reset(void) {}
static void present_time_reset(void) {}
static void present_cost_reset(void) {}
static void present_native_collect(void) { ++collects; }
static void ov_fb_drop(void) { ++destroyed; }
static void rot_drop_image(void) { ++destroyed; }
static void vkDestroyImageView(unsigned dev,unsigned obj,void *p) { assert(dev&&obj&&!p);++destroyed; }
#define vkDestroySemaphore vkDestroyImageView
#define vkDestroySwapchainKHR vkDestroyImageView
#define vkDestroySurfaceKHR vkDestroyImageView
#define VKLOG(...) ((void)0)
static ANativeWindow *dm_front_window(void) { return front; }
static int ANativeWindow_getWidth(ANativeWindow *w) { (void)w;return 1920; }
static int ANativeWindow_getHeight(ANativeWindow *w) { (void)w;return 1080; }
'''+wait+destroy+make+r'''
    ++creates;return 1;
}
static void setup(void) {
    g_present_fence_ready=0;
    g_win=&window1;front=&window2;g_swap=10;g_surf=11;g_nsimg=1;g_sview[0]=12;g_done_sem[0]=13;
    g_spatial.ticket=42;g_flow.ticket=42;g_present_failed=0;g_overlay_upload_slot=3;g_overlay_use_slot=4;waits=destroyed=resets=collects=creates=0;
}
int main(int argc,char **argv) {
    (void)argv;
    setup();idle_result=VK_ERROR_DEVICE_LOST;
    if(argc>1) {
        swap_destroy();assert(waits==1&&!destroyed&&!resets&&!collects&&g_swap==10&&g_surf==11&&g_nsimg==1);
        assert(g_sview[0]==12&&g_done_sem[0]==13&&g_spatial.ticket==42&&g_present_failed&&g_overlay_upload_slot==3&&g_overlay_use_slot==4);
        return 0;
    }
    assert(!swap_make());assert(waits==1&&!destroyed&&!creates&&g_win==&window1&&g_present_failed);
    assert(!swap_make()&&waits==1&&!creates&&!g_present_fence_ready);
    setup();idle_result=VK_SUCCESS;
    assert(swap_make());assert(waits==1&&destroyed==6&&collects==1&&resets==1&&creates==1&&g_win==&window2&&!g_present_failed&&g_overlay_upload_slot==-1&&g_overlay_use_slot==-1);
    assert(g_present_fence_ready==255);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'case.c';src.write_text(code);exe=src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',str(src),'-o',str(exe)],check=True)
            for args in ([str(exe)], [str(exe),'destroy']):
                with self.subTest(args=args[1:]):
                    result=subprocess.run(args,capture_output=True,text=True,timeout=10)
                    self.assertEqual(result.returncode,0,result.stderr)
