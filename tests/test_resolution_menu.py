"""Compile the exported APK's pacing, resolution and settings code."""
from pathlib import Path
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


class ResolutionMenu(unittest.TestCase):
    def test_settings_and_source_budget(self):
        source = (DM / 'android/front_android.c').read_text()
        settings = source[source.index('static char g_root['):source.index('// The standalone NativeActivity exposes')]
        controls = source[source.index('static void menu_display_pacing_step('):source.index('static void menu_fsr_sharp(')]
        code = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gfx_vk_resolution_live.h"
enum {DM_GAME_FPS_TARGET=0, DM_FG_FLOW_ADAPTIVE=-1, DM_FG_MODE_ADAPTIVE=1,
      SP_NATIVE=0, SP_FSR1=1, OV_N=1, DM_AOV_N=1, OV_OPACITY_MIN=20, OV_OPACITY_MAX=80};
#define OVE_SCALE_MIN 0.5f
#define OVE_SCALE_MAX 2.0f
#define LOG(...) ((void)0)
static const struct {const char *name;} OV_LAYOUTS[1][1]={{{"menu"}}};
static int hook,gl;
static _Atomic int g_menu_cfg_ver;
int dm_fps_lock_supported(void){return hook;}
int dm_render_scale_supported(void){return 0;}
int dm_graphics_scale_actual_pct(void){return 100;}
int dm_opmode(void){return 0;}
int dm_spatial_mode(void){return 0;}
int dm_rcas_restore(int a,int b){(void)b;return a;}
int dm_rcas_enabled(void){return 0;}
int dm_recon_output_height(void){return 0;}
int dm_recon_parse_height(const char *v){return atoi(v);}
int dm_fg_flow_normalize(int v){return v;}
int dm_fg_flow_mode(int v){return v<0;}
int spatial_mode_restore(int v){return v;}
int spatial_mode_valid(int v){return v>=0;}
int dm_zelda_elapsed_rate(int v){assert(hook);return v;}
int vk_rs_live_available(void){return 1;}
unsigned vk_rs_live_recorded(void){return 0;}
unsigned dm_gl_rs_percent(void){return gl?100:0;}
static int redraws,taps;
void dm_overlay_redraw(void){redraws++;}
void dm_haptics_android_tap(void){taps++;}
int ov_settings_max(int tab){return tab;}
void menu_scroll_set(int tab,int position){assert(tab==2 && position==2);}
""" + settings + controls + r"""
static void reload(void) {
    atomic_store(&g_set_rs_live,NX_RS_DEFAULT);
    atomic_store(&g_set_rs_fps,0);
    atomic_store(&g_set_rate,0);
    atomic_store(&g_set_display_pacing,0);
    settings_load();
}
int main(void) {
    strcpy(g_root,".");
    assert(dm_menu_display_pacing()==0);
    FILE *bad=fopen("settings.txt","w");assert(bad);
    fputs("display_pacing=-1\ndisplay_pacing=3\ndisplay_pacing=invalid\n",bad);
    fclose(bad);reload();
    assert(dm_menu_display_pacing()==0);
    for (gl=0;gl<2;gl++) {
        remove("settings.txt");
        hook=0;
        reload();
        assert(dm_menu_rs_mode()==NX_RS_OFF && dm_graphics_target_fps()==0);
        menu_drs_toggle();
        assert(dm_menu_rs_mode()==NX_RS_FIXED);
        for (int pct=75;pct<=200;pct+=5) {
            menu_rs_max(pct); settings_save(); reload();
            assert(dm_menu_rs_mode()==NX_RS_FIXED && dm_menu_rs_max()==pct);
            nx_rs_live_policy live={0};
            unsigned requested=0;
            assert(nx_rs_live_update(&live,dm_rs_live_config(),60,1,0,0,0,&requested));
            assert(requested==(unsigned)pct);
        }
        menu_rs_max(75);
        menu_rs_mode_step(1);
        assert(dm_menu_rs_mode()==NX_RS_ADAPTIVE);
        assert(dm_menu_drs_min()==75 && dm_menu_rs_max()==100);
        menu_drs_min(85);
        menu_rs_max(120);
        int order[]={30,40,60,40,30,60};
        for (int i=0;i<6;i++) {
            menu_rate_step(i<3 ? 1 : -1);
            reload();
            assert(dm_rs_target_fps()==order[i] && dm_menu_rate()==order[i]);
            assert(dm_graphics_target_fps()==0 && atomic_load(&g_set_rate)==0);
            assert(dm_menu_rs_mode()==NX_RS_ADAPTIVE);
            assert(dm_menu_drs_min()==85 && dm_menu_rs_max()==120);
        }
        // Exported title gains a source hook. The old resolution budget
        // must not silently change its gameplay speed.
        hook=1; reload();
        assert(dm_graphics_target_fps()==0);
        // Both directions wrap. A display choice must survive a fresh load
        // without changing the title's source cadence or resolution budget.
        int pacing[]={1,2,0,2,1,0};
        atomic_store(&g_set_rate,40);
        for (int i=0;i<6;i++) {
            int version=g_menu_cfg_ver, count=redraws, feedback=taps;
            menu_display_pacing_step(i<3 ? 1 : -1);
            assert(g_menu_cfg_ver==version+1 && redraws==count+1 && taps==feedback+1);
            assert(dm_menu_display_pacing()==pacing[i]);
            reload();
            assert(dm_menu_display_pacing()==pacing[i] && dm_graphics_target_fps()==40);
            assert(g_set_rs_fps==60 && dm_menu_rs_mode()==NX_RS_ADAPTIVE);
        }
        atomic_store(&g_set_rate,0);
        int hooked[]={30,40,60,-1};
        for(int i=0;i<4;i++) {
            menu_rate_step(1); reload();
            assert(dm_rs_target_fps()==hooked[i] && dm_graphics_target_fps()==hooked[i]);
        }
        hook=0;
        menu_rs_mode_step(1);
        assert(dm_menu_rs_mode()==NX_RS_OFF);
        menu_rate_step(1);
        assert(dm_graphics_target_fps()==0 && atomic_load(&g_set_rate)==-1);
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'menu'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-variable',
                            '-I', DM / 'gfx/nvn', '-x', 'c', '-', '-o', exe], input=code, text=True, check=True)
            subprocess.run([exe], cwd=tmp, env={}, check=True)
