"""Live settings and source-frame mode transitions; no device dependency."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
CODE=r"""
#include <assert.h>
#include "gfx_vk_resolution_live.h"
int main(void) {
    nx_rs_live_config c=nx_rs_live_unpack(0);
    assert(c.mode==NX_RS_OFF && c.min==75 && c.max==100);
    assert(!nx_rs_live_pack((nx_rs_live_config){2,95,70}));
    c=nx_rs_live_max(c,75);c=nx_rs_live_min(c,80);assert(c.min==80&&c.max==80);
    c=nx_rs_live_max(c,75);assert(c.min==75&&c.max==75);
    assert(nx_rs_snap(-1)==75 && nx_rs_snap(203)==200);
    assert(nx_rs_slider_value(-1)==75 && nx_rs_slider_value(2)==200);
    assert(!nx_rs_live_pack((nx_rs_live_config){1,70,100}));
    assert(!nx_rs_live_pack((nx_rs_live_config){1,75,201}));
    assert(!nx_rs_live_pack((nx_rs_live_config){2,75,127}));
    for(unsigned lo=75;lo<=200;lo+=5) {
        assert(nx_rs_slider_value(nx_rs_slider_fraction(lo))==(int)lo);
        for(unsigned hi=lo;hi<=200;hi+=5) {
            unsigned saved=nx_rs_live_pack((nx_rs_live_config){2,lo,hi});
            c=nx_rs_live_unpack(nx_rs_live_load(saved));
            assert(c.mode==2 && c.min==lo && c.max==hi);
            assert(!nx_rs_live_load(saved|(1u<<21)));
        }
        nx_rs_live_policy fixed={0};unsigned requested=0;
        unsigned config=nx_rs_live_pack((nx_rs_live_config){1,75,lo});
        assert(nx_rs_live_update(&fixed,config,60,1,0,0,0,&requested) && requested==lo);
    }
    assert(!nx_rs_live_load(0) && !nx_rs_live_load(3|(75<<2)|(85<<9)));
    assert(!nx_rs_live_load(1|(55<<2)|(105<<9)));
    c=nx_rs_live_unpack(nx_rs_live_load(1|(50<<2)|(65<<9)));
    assert(c.mode==1 && c.min==75 && c.max==75);
    c=nx_rs_live_unpack(nx_rs_live_load(2|(80<<2)|(95<<9)));
    assert(c.mode==2 && c.min==80 && c.max==95);
    assert(nx_rs_live_load((50<<2)|(100<<9))==NX_RS_DEFAULT);
    c=(nx_rs_live_config){NX_RS_FIXED,75,75};
    unsigned packed=nx_rs_live_pack(c),out=0;
    nx_rs_live_policy p={0};
    assert(nx_rs_live_update(&p,packed,60,1,0,0,0,&out)&&out==75);
    for(unsigned i=2;i<20;i++)assert(!nx_rs_live_update(&p,packed,60,i,i,40000,5000,&out));
    c.mode=NX_RS_ADAPTIVE;c.max=90;packed=nx_rs_live_pack(c);
    assert(nx_rs_live_update(&p,packed,60,20,12,40000,5000,&out)&&out==90);
    for(unsigned i=21;i<=31;i++)assert(!nx_rs_live_update(&p,packed,60,i+8,i,40000,5000,&out));
    assert(nx_rs_live_update(&p,packed,60,40,32,40000,5000,&out)&&out==85);
    c.mode=NX_RS_OFF;packed=nx_rs_live_pack(c);
    assert(nx_rs_live_update(&p,packed,60,41,33,40000,5000,&out)&&out==100);
    assert(!nx_rs_live_update(&p,packed,60,42,34,40000,5000,&out));
    c.mode=NX_RS_ADAPTIVE;c.min=75;packed=nx_rs_live_pack(c);
    assert(nx_rs_live_update(&p,packed,(unsigned)-1,43,35,40000,5000,&out)&&out==90);
    for(unsigned i=44;i<150;i++)assert(!nx_rs_live_update(&p,packed,(unsigned)-1,i,i,40000,5000,&out));
}
"""
class LiveResolutionTests(unittest.TestCase):
    def test_live_modes_and_bounds(self):
        cc=shutil.which("cc") or shutil.which("clang")
        if not cc:self.skipTest("C compiler required")
        with tempfile.TemporaryDirectory() as d:
            c=Path(d)/"live.c";exe=Path(d)/"live"
            c.write_text(CODE)
            subprocess.run([cc,"-std=c11","-Wall","-Wextra","-Werror","-I",str(ROOT/"nxnative/dm/gfx/nvn"),str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True)

    def test_production_frame_packets_and_restore(self):
        replay=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        start=replay.index("static unsigned g_rs_frame_request;")
        end=replay.index('#include "gfx_vk_resolution_compute_probe.inc"',start)
        code=r"""
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "gfx_vk_resolution_frame.h"
#include "nvn_dynres_policy.h"
#define VKLOG(...) ((void)0)
static int g_rs_scopes=1,active,can_restore,released;
static int vk_rs_cache_has_scaled(void) {return active;}
static int vk_rs_cache_restore_all(void) {if (!can_restore) return 0;active=0;return 1;}
static void vk_rs_release_dormant(void) {released++;}
""" + replay[start:end] + r"""
int main(void) {
    g_rs_frame_request=100;
    assert(!vk_rs_set_scale_request(70) && !vk_rs_set_scale_request(127));
    assert(!vk_rs_set_scale_request(205) && !vk_rs_wants_sync_snapshot());
    uint64_t epoch=1ull<<40;
    unsigned prior=100;
    for(unsigned pct=75;pct<=200;pct+=5) {
        assert(vk_rs_set_scale_request(pct));
        g_rs_recorded_passes=prior==100?0:301;
        vk_rs_publish_source_frame(++epoch);
        assert(nx_rs_percent(vk_rs_live_recorded())==prior);
        assert(nx_rs_recorded_passes(vk_rs_live_recorded())==(prior==100?0u:301u));
        assert(!g_rs_recorded_passes && vk_rs_wants_sync_snapshot()==(pct!=100));
        resolution_latch_frame();
        assert(g_rs_frame.epoch==epoch && g_rs_frame.target==pct);
        prior=pct;
    }
    active=1;
    assert(vk_rs_set_scale_request(100));
    g_rs_recorded_passes=2;
    vk_rs_publish_source_frame(++epoch);
    assert(nx_rs_percent(vk_rs_live_recorded())==200);
    assert(nx_rs_recorded_passes(vk_rs_live_recorded())==2);
    int before=released;
    resolution_latch_frame();
    assert(active && g_rs_frame.target==200 && released==before);
    can_restore=1;
    resolution_latch_frame();
    assert(!active && g_rs_frame.target==100 && released==before+1);
    assert(!vk_rs_wants_sync_snapshot());
    resolution_latch_frame();
    assert(released==before+1);
}
"""
        with tempfile.TemporaryDirectory() as d:
            c=Path(d)/"packets.c";exe=c.with_suffix("")
            c.write_text(code)
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-I",str(ROOT/"nxnative/dm/gfx/nvn"),str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
