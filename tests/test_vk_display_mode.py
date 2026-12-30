"""Exercise the real display poll with independent mock Android and Vulkan clocks."""
from pathlib import Path
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


class DisplayMode(unittest.TestCase):
    def test_external_route_timing_and_fallback(self):
        src = (DM/'android/gfx_vk_present.c').read_text()
        poll = src[src.index('static int display_poll('):src.index('// Compute the deadline after queue submission')]
        cooldown = src[src.index('static uint64_t pace_query_next('):src.index('static uint64_t pace_snap(')]
        vote = (DM/'android/perf_android.c').read_text().split('void dm_perf_window(ANativeWindow *w, double fps) {', 1)[1].split('\n}', 1)[0]
        code = STUBS + cooldown + poll + '\nstatic void vote(ANativeWindow *w, double fps) {' + vote + '\n}\n' + CASES
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'display'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            '-I', str(DM/'android'), '-I', str(DM/'third_party/vulkan-headers/include'),
                            '-x', 'c', '-', '-lm', '-o', str(exe)], input=code, text=True, check=True)
            subprocess.run([str(exe)], timeout=5, check=True)


STUBS = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include "gfx_vk_pace_policy.h"
#include "gfx_vk_native_fifo.h"
#include "gfx_vk_display_mode.h"
#include "gfx_vk_display_feedback.h"
#include "gfx_vk_fg_cadence.h"
#define VKLOG(...) do { if(0)printf(__VA_ARGS__); } while(0)
#define LOG VKLOG
typedef int ANativeWindow;
enum {ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT = 0};
static int votes;
static int ANativeWindow_setFrameRate(ANativeWindow *w, float fps, int type) {
    assert(w && type==ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT);
    assert(fps==(votes==0 ? 40 : 0));++votes;return 0;
}
static struct { int has_dtiming; VkDevice dev; PFN_vkGetSwapchainTimingPropertiesEXT get_swapchain_timing; } V;
static VkSwapchainKHR g_swap=(VkSwapchainKHR)1;
static dm_display_mode g_display;
static dm_display_info info={.valid=1,.display_id=0,.mode_id=3,.refresh_ns=8333333,.arr=1,.generation=2};
static int preference;
dm_display_info dm_front_display_info(void){return info;}
int dm_menu_display_pacing(void){return preference;}
static dm_display_feedback g_pres_ids;
static void present_time_reset(void) {
    dm_display_clear(&g_pres_ids);
    g_display = (dm_display_mode){0};
}
static vk_native_fifo_guard g_native_fifo;
static uint64_t now=1000000000, duration=16666667, interval=UINT64_MAX, latency;
static uint64_t g_refresh_ns,g_committed_last_present_ns,g_pace_anchor,g_pace_target,g_pace_ideal;
static uint64_t g_refresh_query_at,g_feedback_query_at,g_pace_poll_n,g_refresh_next_source,g_refresh_fast_until;
static uint64_t g_pace_slip,g_pace_real_slip;
static uint32_t g_pace_anchor_first,g_pace_anchor_id,g_pace_id=10;
static _Atomic int g_refresh_voted;
static _Atomic uint64_t g_refresh_published;
static int g_pace_on=1, queries, history, refresh_calls;
static VkResult result;
static uint64_t mono_ns(void) {return now;}
static int vk_pass_dump_user_active(void) {return 0;}
static const dm_display_output *present_time_record(uint32_t id, uint64_t ns) {
    return dm_display_record(&g_pres_ids,id,ns);
}
static VkResult timing(VkDevice dev,VkSwapchainKHR swap,VkSwapchainTimingPropertiesEXT *p,uint64_t *counter) {
    assert(dev==V.dev && swap==g_swap && !counter);
    assert(p->sType==VK_STRUCTURE_TYPE_SWAPCHAIN_TIMING_PROPERTIES_EXT && !p->pNext);
    ++queries;now+=latency;p->refreshDuration=duration;p->refreshInterval=interval;
    return result;
}
static VkResult vkGetRefreshCycleDurationGOOGLE(VkDevice dev, VkSwapchainKHR swap,VkRefreshCycleDurationGOOGLE *p) {
    assert(dev==V.dev && swap==g_swap);++refresh_calls;p->refreshDuration=8333333;return VK_SUCCESS;
}
static VkResult vkGetPastPresentationTimingGOOGLE(VkDevice dev,VkSwapchainKHR swap,uint32_t *n,VkPastPresentationTimingGOOGLE *p) {
    assert(dev==V.dev && swap==g_swap && p);++history;*n=0;return VK_SUCCESS;
}
'''
CASES = r'''
int main(void) {
    ANativeWindow window=0;
    vote(NULL,40);vote(&window,-1);vote(&window,40);vote(&window,0);assert(votes==2);
    char label[16];
    V.has_dtiming=1;
    pace_poll(1);assert(g_refresh_published==8333333 && !vk_flexible_pacing());
    // External 60 Hz mode wins over the phone's 120 Hz pacesetter.
    g_committed_last_present_ns=g_pace_anchor=g_pace_target=now;
    dm_display_map(&g_pres_ids,10,2,2,now,now,0);
    info.generation+=2;info.display_id=4;info.refresh_ns=16666667;
    pace_poll(2);
    assert(g_refresh_published==16666667 && !g_pace_anchor && !g_pace_target);
    assert(!g_committed_last_present_ns && g_pres_ids.counts[0].reset==1);
    assert(!vk_flexible_pacing() && !strcmp(dm_display_status(&g_display),"VRR --"));
    dm_display_hz_label(&g_display,label,sizeof label);assert(!strcmp(label,"MODE 60.0 HZ"));
    // ARR and changing frame rates never assert VRR. Allow explicit unsnapped pacing.
    preference=DM_PACING_FLEXIBLE;pace_poll(3);
    assert(vk_flexible_pacing() && g_display.timing==DM_REFRESH_UNKNOWN);
    preference=DM_PACING_AUTO;
    V.get_swapchain_timing=timing;result=VK_NOT_READY;pace_poll(4);
    assert(queries==1 && !vk_flexible_pacing());
    result=VK_SUCCESS;now+=99999999;pace_poll(5);assert(queries==1);
    ++now;pace_poll(6);assert(queries==2 && vk_flexible_pacing());
    assert(!strcmp(dm_display_status(&g_display),"VRR ON"));
    dm_display_hz_label(&g_display,label,sizeof label);assert(!strcmp(label,"MAX 60.0 HZ"));
    preference=DM_PACING_FIXED;pace_poll(7);assert(!vk_flexible_pacing());
    assert(g_display.timing==DM_REFRESH_VARIABLE);
    preference=DM_PACING_AUTO;pace_poll(8);assert(vk_flexible_pacing());
    // Moving from exclusive to fixed compositing at the same nominal rate.
    g_pace_anchor=now;g_pace_id=UINT32_MAX;interval=duration;now+=500000000;
    pace_poll(9);assert(!g_pace_anchor && g_pace_anchor_first==0 && !vk_flexible_pacing());
    assert(!strcmp(dm_display_status(&g_display),"VRR OFF"));
    interval=UINT64_MAX;now+=500000000;pace_poll(10);assert(vk_flexible_pacing());
    result=VK_ERROR_UNKNOWN;now+=500000000;pace_poll(11);
    assert(!vk_flexible_pacing() && !g_display.ext_ns && g_refresh_published==16666667);
    assert(dm_display_timing_kind(0,UINT64_MAX)==DM_REFRESH_UNKNOWN);
    assert(dm_display_timing_kind(16666667,0)==DM_REFRESH_UNKNOWN);
    assert(dm_display_timing_kind(16666667,8333333)==DM_REFRESH_UNKNOWN);
    assert(dm_display_timing_kind(UINT64_MAX,UINT64_MAX)==DM_REFRESH_UNKNOWN);
    // EXT alone suffices. No stale history or GOOGLE dependency on this path.
    V.has_dtiming=0;result=VK_SUCCESS;now+=500000000;duration=11111111;
    int before=history,old=refresh_calls;pace_poll(12);
    assert(history==before && refresh_calls==old && g_refresh_published==11111111 && vk_flexible_pacing());
    g_refresh_query_at=now+2000000000;now+=1600000000;pace_poll(13);
    assert(!vk_flexible_pacing() && !g_display.ext_ns);
    // A slow mode query backs off both GOOGLE entry points.
    V.has_dtiming=1;now+=500000000;latency=52000000;pace_poll(14);
    assert(history==before && refresh_calls==old && g_feedback_query_at>now);
    assert(g_refresh_query_at==g_feedback_query_at);
    // Change route during the cooldown. Stale EXT must not carry over.
    info.generation+=2;info.display_id=0;info.refresh_ns=8333333;pace_poll(15);
    assert(!vk_flexible_pacing() && !g_display.ext_ns && g_refresh_published==8333333);
    assert(history==before && refresh_calls==old);
    // Fixed and flexible cap LSFG against actual capacity. Only fixed may snap.
    assert(dm_fg_refresh_capacity(.025,16666667,1)==0);
    assert(dm_fg_refresh_capacity(1./30,16666667,1)==1);
    assert(dm_fg_refresh_capacity(.025,8333333,1)==2);
    assert(dm_fg_refresh_capacity(1./30,16670649,1)==1);
    assert(dm_fg_refresh_capacity(1./30,16683350,1)==1);
    assert(dm_fg_refresh_capacity(1./60,8341675,1)==1);
    assert(dm_fg_refresh_capacity(1./30,16949153,1)==0);
    assert(fabs(dm_fg_output_hold(1./30,1./30,30,1,16683350,1)-.016683350)<1e-10);
    assert(dm_fg_refresh_capacity(.0325,16666667,1)==0);
    assert(dm_fg_refresh_capacity(.0325,16666667,0)==1);
    assert(dm_fg_refresh_capacity(NAN,8333333,1)==0);
    assert(fabs(dm_fg_output_hold(.035,.035,0,1,16666667,1)-.0175)<1e-10);
    assert(fabs(dm_fg_output_hold(.035,.035,0,1,16666667,0)-.016666667)<1e-10);
    return 0;
}
'''


class DisplayHud(unittest.TestCase):
    def test_atlas_geometry_and_glyphs(self):
        src = (DM/'android/gfx_vk_present.c').read_text()
        chars = '\n'.join(line for line in src.splitlines() if line.startswith('#define OV_FPS_'))
        functions = src[src.index('static float ov_fps_cell('):src.index('static void ov_fps_glyphs(')]
        size = src[src.index('        g_ov.gs = (uint32_t)'):src.index('        uint32_t th = h + sh')]
        code = r'''
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include "pixel_font.h"
static struct { unsigned gs,gh; } g_ov;
static uint8_t *font;
static const uint8_t *dm_overlay_font(void) {return font;}
''' + chars + '\n' + functions + r'''
static void check(unsigned w,unsigned h) {
''' + size + r'''
    if (w==960 && h==540) assert(g_ov.gs>=2);
    assert(cols>=1);
    for(unsigned i=0;i<strlen(OV_FPS_ATLAS);++i){
        assert((i%cols+1)*ov_fps_cell()<=w);
        assert((i/cols+1)*ov_fps_height()<=g_ov.gh);
    }
}
int main(int argc,char **argv){
    assert(argc==2);
    FILE *f=fopen(argv[1],"rb");assert(f);
    fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);
    font=malloc(n);assert(font && fread(font,1,n,f)==(size_t)n);fclose(f);
    const char *samples="FPS EST -- REAL GEN 0123456789.0 HZ REF MAX MODE VRR ON OFF FLEX SOC BAT";
    for(const char *c=samples;*c;++c){
        assert(strchr(OV_FPS_CHARS,*c));
        if (*c!=' ')assert((pf_find(font,*c)->cp_adv>>8)==(unsigned)*c);
    }
    for(const char *c="SOCBAT0123456789-";*c;++c)assert(strchr(OV_FPS_HOT,*c));
    check(160,90);check(320,180);check(640,360);check(960,540);
    check(540,960);check(1920,1080);
    free(font);return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe=Path(tmp)/'hud'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(DM/'android'),
                            '-x','c','-','-lm','-o',str(exe)],input=code,text=True,check=True)
            subprocess.run([str(exe),str(DM/'third_party/fusion-pixel-font/fusion-pixel-12px-proportional-zh_tw.nxpf')],
                           check=True,timeout=5)
