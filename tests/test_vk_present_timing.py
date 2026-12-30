"""Exercise the Android presentation history without a Vulkan device."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SOURCE = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/gfx_vk_present.c'


class PresentTiming(unittest.TestCase):
    def test_surface_query_failure_retries_without_consuming_invalid_formats(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the surface query check')
        src = SOURCE.read_text(encoding='utf-8')
        start = src.index('    VkSurfaceCapabilitiesKHR caps;', src.index('static int swap_make(void)'))
        query = src[start:src.index('    if (g_sfmt != g_want)', start)]
        harness = r'''
#include <assert.h>
#include <vulkan/vulkan_core.h>
#include "gfx_vk_surface_format.h"
static struct { VkPhysicalDevice pd; } V;
static VkSurfaceKHR g_surf;
static VkFormat g_sfmt;
static const VkFormat g_want = VK_FORMAT_R8G8B8A8_SRGB;
static VkResult cap_result, format_result;
static unsigned available, queried;

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
    VkPhysicalDevice d, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR *caps) {
    (void)d; (void)s; (void)caps;
    return cap_result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceFormatsKHR(
    VkPhysicalDevice d, VkSurfaceKHR s, uint32_t *count, VkSurfaceFormatKHR *formats) {
    (void)d; (void)s;
    queried++;
    if (format_result < 0) return format_result;
    assert(*count >= available);
    *count = available;
    if (available) formats[0] = (VkSurfaceFormatKHR){g_want,VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    return format_result;
}
static int read_surface(void) {
    VkResult r;
''' + query + r'''
    return 1;
surface_unavailable:
    return 0;
}
int main(void) {
    cap_result = VK_ERROR_SURFACE_LOST_KHR;
    assert(!read_surface() && !queried);
    cap_result = VK_SUCCESS;
    format_result = VK_ERROR_SURFACE_LOST_KHR;
    assert(!read_surface() && queried == 1 && g_sfmt == VK_FORMAT_UNDEFINED);
    format_result = VK_SUCCESS;
    assert(!read_surface() && queried == 2 && g_sfmt == VK_FORMAT_UNDEFINED);
    available = 1;
    assert(read_surface() && queried == 3 && g_sfmt == g_want);
    format_result = VK_INCOMPLETE;
    assert(read_surface() && queried == 4 && g_sfmt == g_want);
}
'''
        headers = SOURCE.parents[1] / 'third_party/vulkan-headers/include'
        with tempfile.TemporaryDirectory(prefix='nx2a_surface_query_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(headers), '-I', str(SOURCE.parent),
                            str(c), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_swapchain_recreated_on_window_resize(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the resize check')
        src = SOURCE.read_text(encoding='utf-8')
        start = src.index('static int swap_make(void)')
        prefix = src[start:src.index('    VkAndroidSurfaceCreateInfoKHR', start)]
        harness = r'''
#include <assert.h>
#include <stdint.h>
typedef struct { int width, height; } ANativeWindow;
static ANativeWindow *g_win, *current;
static int g_swap, destroys, g_present_failed, fail_retirement;
static struct { uint32_t width, height; } g_sext;
static ANativeWindow *dm_front_window(void) { return current; }
static int ANativeWindow_getWidth(ANativeWindow *w) { return w->width; }
static int ANativeWindow_getHeight(ANativeWindow *w) { return w->height; }
static void swap_destroy(void) { destroys++; if(fail_retirement) {g_present_failed=1;return;} g_swap = 0; }
''' + prefix + r'''
    return 2;
}
int main(void) {
    ANativeWindow w = {3200, 1440}; current = g_win = &w;
    g_swap = 1; g_sext.width = 3200; g_sext.height = 1440;
    assert(swap_make() == 1 && destroys == 0);
    w.width = 1440; w.height = 3200;
    assert(swap_make() == 2 && destroys == 1);
    g_swap = 1; g_sext.width = 1440; g_sext.height = 3200;
    w.width = 3200; w.height = 1440;
    assert(swap_make() == 2 && destroys == 2);
    g_swap = 1; w.width = 0;
    assert(swap_make() == 1 && destroys == 2);
    fail_retirement=1;w.width=3200;w.height=1440;
    assert(!swap_make()&&g_present_failed&&g_swap==1&&destroys==3);
    assert(!swap_make()&&destroys==3);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_present_resize_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_ticket_history(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the presentation history check')
        src = SOURCE.read_text(encoding='utf-8')
        history = src[src.index('enum { PRES_TIMES'):src.index('static VkSurfaceKHR g_surf')]
        harness = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include "gfx_vk_display_feedback.h"
#include "gfx_vk_display_mode.h"
''' + history + r'''
int main(void) {
    assert(present_time_get(0) == 0);
    assert(present_time_get(1) == 0);
    present_time_begin(1, 0);
    assert(present_time_get(1) == 0);  // queued is not displayed
    present_time_map(42, 1, 1, 1, 1, 2);
    present_time_begin(2, 0);
    present_time_map(43, 2, 2, 1, 1, 2);
    present_time_record(43, 2000000000ull);  // results need not be in ticket order
    present_time_record(42, 1000000000ull);
    assert(present_time_get(1) == 1);
    assert(present_time_get(2) == 2);
    present_time_record(43, 0);
    assert(present_time_get(2) == 2);
    present_time_map(44, 0, 0, 1, 1, 2);  // a menu redraw has a Vulkan ID but no game ticket
    present_time_record(44, 3000000000ull);
    assert(present_time_get(2) == 2);
    assert(present_time_get(0) == 0);

    present_time_begin(3, 0);
    present_time_map(42 + PRES_TIMES, 3, 3, 1, 1, 2);
    present_time_record(42, 9000000000ull);  // overwritten Vulkan ID mapping
    assert(present_time_get(3) == 0);
    present_time_record(42 + PRES_TIMES, 3000000000ull);
    assert(present_time_get(3) == 3);
    present_time_begin(1 + PRES_TIMES, 0);
    present_time_map(200, 1, 1, 1, 1, 2);  // a delayed result must not overwrite a newer ticket
    present_time_record(200, 9000000000ull);
    assert(present_time_get(1) == 0);
    assert(present_time_get(1 + PRES_TIMES) == 0);

    present_time_begin(5, 7000000000ull);  // no display times: the hand-over time stands in at once
    assert(present_time_get(5) == 7);
    assert(g_pres_recorded);
    present_time_reset();
    assert(!g_pres_recorded && g_display_epoch==1);
    assert(present_time_get(2) == 0);
    present_time_begin(3, 0);
    present_time_record(42 + PRES_TIMES, 9000000000ull);  // old swapchain feedback
    assert(present_time_get(3) == 0);
    present_time_map(UINT32_MAX, 3, 3, 1, 1, 2);
    present_time_record(UINT32_MAX, 3000000000ull);
    assert(present_time_get(3) == 3);
    present_time_begin(4, 0);
    present_time_map(0, 4, 4, 1, 1, 2);  // Vulkan's 32-bit present ID may wrap
    present_time_record(0, 4000000000ull);
    assert(present_time_get(4) == 4);
    present_time_begin(5, 0);  // failed, headless or unsupported presents get no result
    assert(present_time_get(5) == 0);
    // A rebuild can erase registrations of sources already queued. Only
    // confirmed real output on the new swapchain may re-arm an empty slot.
    present_time_begin(10,0);present_time_begin(11,0);
    present_time_map(90,10,10,1,1,2);
    present_time_reset();
    assert(!present_time_record(90,9000000000ull));
    present_time_map(91,10,10,1,1,2);
    assert(present_time_get(10)==0);
    assert(present_time_record(91,10000000000ull));
    assert(present_time_get(10)==10);
    present_time_map(92,11,11,1,1,2);
    assert(present_time_record(92,11000000000ull));
    assert(present_time_get(11)==11);
    present_time_begin(12+PRES_TIMES,0);
    present_time_map(93,12,12,1,1,2);
    assert(present_time_record(93,12000000000ull));
    assert(present_time_get(12)==0&&present_time_get(12+PRES_TIMES)==0);
    present_time_map(94,0,13,1,1,2);
    assert(present_time_record(94,13000000000ull));
    assert(present_time_get(13)==0&&present_time_get(0)==0);
    assert(!present_time_record(91,14000000000ull)&&present_time_get(10)==10);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_present_timing_') as tmp:
            c = Path(tmp) / 'check.c'
            exe = Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread', '-I', str(SOURCE.parent), str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


    def test_out_of_date_retry_refits_destination(self):
        src = SOURCE.read_text(encoding='utf-8')
        a = src.index('    uint32_t idx; VkResult r = present_acquire_slot')
        block = src[a:src.index('\n    }',a)+7]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "gfx_vk_reconstruction_limits.h"
typedef struct {uint32_t width,height;} VkExtent2D;
typedef int VkResult;
enum {VK_SUCCESS=0,VK_ERROR_OUT_OF_DATE_KHR=-1,VK_NULL_HANDLE=0,VK_TIMEOUT=2};
static uint64_t mono_ns(void){return 1;}
static int window_retiring(void){return 0;}
static struct{int dev;} V;
static int g_swap=1,g_acq[1]={1};
static VkExtent2D g_sext,next;
static unsigned attempts,destroys,makes,rejections;
static int first_result,make_ok;
static VkExtent2D picture_extent(int w,int h){
    uint32_t dw=0,dh=0;
    if(w>0&&h>0)dm_recon_picture_extent((uint32_t)w,(uint32_t)h,g_sext.width,g_sext.height,&dw,&dh);
    return (VkExtent2D){dw,dh};
}
static VkResult vkAcquireNextImageKHR(int dev,int swap,uint64_t wait,int sem,int fence,uint32_t *idx){(void)dev;(void)swap;(void)wait;(void)sem;(void)fence;*idx=0;return ++attempts==1?first_result:VK_SUCCESS;}
''' + src[src.index('static VkResult present_acquire_slot('):src.index('static void present_source_submitted(uint64_t ticket);')] + r'''
static void swap_destroy(void){destroys++;g_swap=0;}
static int swap_make(void){makes++;if(!make_ok)return 0;g_sext=next;g_swap=1;return 1;}
static void present_acquire_rejected(uint64_t source,int meta,uint64_t start,unsigned n,int r){assert(source&&meta&&start&&n==1&&r==VK_ERROR_OUT_OF_DATE_KHR);rejections++;}
static unsigned out_w,out_h;static int out_x,out_y;
static int run(int optional){int cw=1920,ch=1080;VkExtent2D picture=picture_extent(cw,ch);uint32_t dw=picture.width,dh=picture.height;int dx=((int)g_sext.width-(int)dw)/2,dy=((int)g_sext.height-(int)dh)/2;uint64_t acquire_wait=50000000,source_ticket=1,acquire_start=1;int with_meta=1,k=0;double period=1./60;unsigned acquire_attempts=0;
''' + block + r'''
    if(r!=VK_SUCCESS)return 0;
    assert(acquire_attempts==attempts);
    out_w=dw;out_h=dh;out_x=dx;out_y=dy;return 1;
}
static void reset(VkExtent2D target,int initial){g_sext=(VkExtent2D){1920,1080};next=target;attempts=destroys=makes=rejections=0;first_result=initial;make_ok=1;}
int main(void){
 reset((VkExtent2D){720,1280},VK_ERROR_OUT_OF_DATE_KHR);assert(run(0)&&attempts==2&&destroys==1&&makes==1);assert(out_w==720&&out_h==405&&out_x==0&&out_y==437);
 reset((VkExtent2D){2560,1440},VK_ERROR_OUT_OF_DATE_KHR);assert(run(0)&&out_w==2560&&out_h==1440&&out_x==0&&out_y==0);
 reset((VkExtent2D){2400,1080},VK_ERROR_OUT_OF_DATE_KHR);assert(run(0)&&out_w==1920&&out_h==1080&&out_x==240&&out_y==0);
 reset((VkExtent2D){0,0},VK_ERROR_OUT_OF_DATE_KHR);assert(!run(0)&&attempts==1);
 reset((VkExtent2D){720,1280},VK_ERROR_OUT_OF_DATE_KHR);assert(!run(1)&&attempts==1&&!destroys&&!makes);
 reset((VkExtent2D){720,1280},VK_ERROR_OUT_OF_DATE_KHR);make_ok=0;assert(!run(0)&&attempts==1&&rejections==1);
 reset((VkExtent2D){720,1280},VK_SUCCESS);assert(run(0)&&attempts==1&&!makes&&out_w==1920&&out_h==1080);
 puts("swapchain retry: portrait, enlargement, letterbox, invalid geometry, optional failure and steady-state PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(SOURCE.parent),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)


if __name__ == '__main__':
    unittest.main()
