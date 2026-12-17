"""Upstream active-time and deferred-pass regressions against production excerpts."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ZeldaUpstreamLifecycle(unittest.TestCase):
    def run_c(self, source):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(source)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-Wno-unused-function', '-fsanitize=undefined', str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)

    def test_active_time_excludes_held_interval(self):
        src = (ROOT / 'nxnative/dm/host/hle_sdk16.c').read_text()
        start = src.index('HLE_FORCE("_ZN2nn2oe25GetProgramTotalActiveTimeEv"')
        fn = src[start:src.index('}', start)+1]
        self.run_c(r'''#include <stdint.h>
#include <assert.h>
#define HLE_FORCE(sym,desc,ret,name,...) ret name(__VA_ARGS__)
static uint64_t g_t0_ns=100, wall=110, guest=110;
static unsigned waits;
static uint64_t now_ns(void){return wall;}
static uint64_t guest_ns(void){return guest;}
static void guest_clock_read_wait(void){waits++;}
''' + fn + r'''
int main(void){
    assert(h_oe_ActiveTime()==10);
    wall=610;guest=110;assert(h_oe_ActiveTime()==10);
    wall=620;guest=120;assert(h_oe_ActiveTime()==20);
    assert(waits==3);
    return 0;
}''')

    def test_order_only_barrier_keeps_deferred_clear(self):
        src = (ROOT / 'nxnative/dm/android/gfx_vk_exec.c').read_text()
        i = src.index('static int deferred_clear_needs_store(')
        helper = src[i:src.index('\n}',i)+2]
        start = src.index('        case OP_BARRIER: {')
        end = src.index('break; }', src.index('vk_end_pass(); vk_img_barrier_all(vk_cmd());', start))+len('break; }')
        self.run_c(r'''#include <stdint.h>
#include <assert.h>
#define OP_BARRIER 1
#define VKLOG(...) ((void)0)
static struct {int pass_open;} S;
#define NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET 64
typedef struct { int bc_of,bc_draw,flags; struct { unsigned bpb; } plain_alias_layout; } vkimg_t;
static struct { vkimg_t *im; } P_att[8];
static int P_cleared, P_plain_alias_active,g_rs_pass_scaled;
static unsigned P_color_cleared;
''' + helper + r'''
static int g_x_listpasses,g_order_keep,g_order_pending,ends,barriers;
static void vk_end_pass(void){ends++;S.pass_open=0;}
static int vk_cmd(void){return 0;}
static void vk_img_barrier_all(int cb){(void)cb;barriers++;}
static void apply(int32_t bits){const void *a=&bits;(void)g_x_listpasses;switch(OP_BARRIER){
''' + src[start:end] + r'''
}}
int main(void){
    vkimg_t im={0};
    P_cleared=1;P_color_cleared=1;P_att[0].im=&im;
    for(int keep=0;keep<2;keep++) for(int bits=0;bits<128;bits++) {
        S.pass_open=2;g_order_keep=keep;g_order_pending=ends=barriers=0;
        apply(bits);assert(S.pass_open==2 && ends==0 && barriers==1 && !g_order_pending);
    }
    // A clear needing alias/linear publication must run before invalidation.
    im.bc_of=1;assert(deferred_clear_needs_store());im.bc_of=0;
    im.plain_alias_layout.bpb=4;assert(deferred_clear_needs_store());im.plain_alias_layout.bpb=0;
    g_rs_pass_scaled=1;assert(deferred_clear_needs_store());g_rs_pass_scaled=0;
    im.flags=64;
    S.pass_open=2;ends=barriers=0;apply(0x13);assert(!S.pass_open && ends==1 && barriers==1);
    S.pass_open=2;ends=barriers=0;apply(7);assert(S.pass_open==2 && !ends && barriers==1);
    im.flags=0;
    S.pass_open=2;ends=barriers=0;apply(0x80);assert(!S.pass_open && ends==1 && barriers==1);
    S.pass_open=1;g_order_keep=1;ends=barriers=0;apply(7);
    assert(S.pass_open==1 && g_order_pending && !ends && !barriers);
    S.pass_open=1;g_order_keep=0;apply(7);assert(!S.pass_open && ends==1 && barriers==1 && !g_order_pending);
    S.pass_open=0;apply(1);assert(ends==2 && barriers==2);
    return 0;
}''')
