"""Run the production sweep and reload path with controlled fences and staging."""
from pathlib import Path
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


def function(text, signature):
    start = text.index(signature)
    return text[start:text.index('\n}', start)+2] + '\n'


class ColdArray(unittest.TestCase):
    def test_lifecycle(self):
        tex = (SRC / 'gfx_vk_tex.c').read_text()
        core = (SRC / 'gfx_vk_core.c').read_text()
        sweep = tex[tex.index('enum { PKG_IDLE'):tex.index('// The keys are gathered first')]
        completion = next(line for line in tex.splitlines()
                          if 'if (complete && recorded_upload) im->bc_reload=0;' in line)
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "radv_test_flags.h"
#include "gfx_vk_bc_pressure.h"
#define VKLOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
enum { VK_CONTENT_CPU=2, NVN_TEXTURE_FLAGS_IMAGE=1, NVN_TEXTURE_FLAGS_LINEAR=2,
       NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET=4, NVN_TEXTURE_FLAGS_SPARSE=8,
       NVN_TEXTURE_TARGET_2D_ARRAY=4, VK_IMAGE_LAYOUT_GENERAL=1, VK_IMAGE_USAGE_STORAGE_BIT=8 };
typedef struct {
    uint64_t native_bc_bytes, used, pkg_complete_seq, content_seq, pkg_used, pool,
        last_use, pkg_complete_serial, pkg_retry_frame, pkg_retry_seq;
    int64_t size, off;
    const unsigned char *pkg_mem;
    size_t pkg_len;
    unsigned layers;
    int nvn_format, packaged, content_kind, pkg_upload_pending, pkg_sparse, gpu_w,
        wseq, novl, plain_alias_incomplete, bc_of, bc_draw, bc4_mask, rs_backing,
        present_backing, rs_presented, d, samples, levels, flags, img, mem, sub, target,
        layout, lin_mem, bc_reload, bc4_mask_disabled, bc_tried, usage, pkg_released, looked;
} vkimg_t;
typedef struct { uint64_t pool; int64_t off; uint64_t description; } akey;
#include "gfx_vk_bc_residency.h"
#include "gfx_vk_bc_cold.h"
static vk_bc_cold g_bc_cold;
static pthread_mutex_t g_img_mu=PTHREAD_MUTEX_INITIALIZER;
static struct { int has_bc; } V={1};
typedef struct { unsigned cap,klen; unsigned char *keys; vkimg_t **vals; } nvn_hmap;
static nvn_hmap g_by_key,g_by_serial;
static _Atomic uint64_t g_bc_low_ns;
static int capture,open_sub,failed,releases,recover;
static uint64_t done=6,g_img_n,g_img_bytes,g_img_evicted;
static vkimg_t *dropped;
static uint64_t mem_diag_ns(void) { return NX_BC_SAMPLE_MAX_NS+100; }
static int vk_pass_dump_user_active(void) { return capture; }
static int vk_sub_open(void) { return open_sub; }
static int vk_replay_failure(void) { return failed; }
static uint64_t vk_fence_done(void) { return done; }
static void registry_report(void) {}
static void registry_history_sweep(void) {}
static int vk_rs_tracking(void) { return 0; }
static void ro_report(void) {}
int vk_pool_remap_ro(void *p,size_t n) { (void)p; (void)n; return 0; }
int nvn_dirty_defrag(int (*f)(void *,size_t)) {
    (void)f;
    if (recover) g_bc_low_ns=0;
    return 0;
}
static int nvn_dirty_runs(void) { return 0; }
static int nvn_dirty_released(void) { return releases; }
static void nvn_dirty_release(const void *p,size_t n) { assert(p && n); releases++; }
static void nvn_hm_del(nvn_hmap *h,const akey *k) {
    assert(h==&g_by_key);
    for (unsigned i=0;i<h->cap;i++) {
        if (memcmp(h->keys+i*h->klen,k,sizeof *k)) continue;
        dropped=h->vals[i];
        --h->cap;
        h->vals[i]=h->vals[h->cap];
        memmove(h->keys+i*h->klen,h->keys+h->cap*h->klen,h->klen);
        return;
    }
    abort();
}
static void img_drop(vkimg_t *im) {
    assert(im==dropped && im->pkg_released && im->last_use<=done);
}
""" + function(core, 'int vk_bc_cold_pressure(void) {') + sweep + r"""
typedef struct { unsigned char *mem; uint64_t serial; struct { size_t size; } L; } tex_t;
typedef struct { int compressed,dec; } vkfmt_t;
static uint64_t g_pkg_n,g_pkg_ns,g_pkg_bytes;
static unsigned char uploaded[128];
static int fail_stage;
static void pkg_upload_(vkimg_t *im,const tex_t *t,const vkfmt_t *f) {
    assert(f->compressed && !im->pkg_complete_seq && !im->looked);
    im->content_seq++;
    int complete=!fail_stage,recorded_upload=1;
    memcpy(uploaded,t->mem,complete ? t->L.size : 8);
""" + completion + r"""
}
""" + function(tex, 'static void pkg_upload(vkimg_t *im,') + function(tex, 'static vkimg_t *bc_reload_array(') + r"""
static void sweep_at(uint64_t frame) { g_tex_frame=frame-1; vk_tex_sweep(); }
int main(void) {
    unsetenv("DM_VK_TEXDUMP"); unsetenv("DM_VK_POOL_PRESSURE_TRIM"); unsetenv("DM_VK_BC_ARRAY_TRIM");
    unsigned char guest[128]={1};
    vkimg_t a={.nvn_format=0x46,.native_bc_bytes=12ull<<20,.layers=83,.levels=10,
        .img=1,.mem=1,.d=1,.samples=1,.pool=2,.off=128,.size=128,.layout=1,.target=4,
        .pkg_mem=guest,.pkg_len=128,.pkg_complete_serial=1,.content_seq=3,.pkg_complete_seq=3,
        .content_kind=VK_CONTENT_CPU,.packaged=1,.used=300,.pkg_used=300,.last_use=7};
    assert(vk_bc_can_retire(&a,2100,1800,7));
#define EXCLUDE(field,val) do { vkimg_t x=a; x.field=val; assert(!vk_bc_can_retire(&x,2100,1800,7)); } while(0)
    EXCLUDE(used,301); EXCLUDE(pkg_used,301); EXCLUDE(used,2200); EXCLUDE(last_use,0);
    EXCLUDE(last_use,8); EXCLUDE(sub,1); EXCLUDE(pkg_len,127); EXCLUDE(off,INT64_MAX);
    EXCLUDE(usage,8); EXCLUDE(bc4_mask_disabled,1); EXCLUDE(bc_tried,1); EXCLUDE(layers,1);
    EXCLUDE(target,1); EXCLUDE(layout,0); EXCLUDE(native_bc_bytes,65ull<<20);
    EXCLUDE(plain_alias_incomplete,1); EXCLUDE(novl,1); EXCLUDE(gpu_w,1); EXCLUDE(wseq,1);
    EXCLUDE(pkg_sparse,1); EXCLUDE(pkg_upload_pending,1); EXCLUDE(pkg_complete_seq,2);
    EXCLUDE(present_backing,1); EXCLUDE(rs_backing,1); EXCLUDE(bc_reload,1);
    vkimg_t b=a,c=a,serial=a;
    b.off=256; b.native_bc_bytes*=2; c.off=384; c.used++; serial.used=1;
    akey keys[]={{2,128,1},{2,256,1},{2,384,1}};
    vkimg_t *images[]={&a,&b,&c},*unkeyed[]={&serial};
    g_by_key=(nvn_hmap){3,sizeof(akey),(unsigned char *)keys,images};
    g_by_serial=(nvn_hmap){1,0,NULL,unkeyed};
    sweep_at(2100); assert(!dropped && releases==4);
    g_bc_low_ns=99; assert(!vk_bc_cold_pressure());
    g_bc_low_ns=100; assert(vk_bc_cold_pressure());
    setenv("DM_VK_BC_ARRAY_TRIM","0",1); assert(!vk_bc_cold_pressure());
    setenv("DM_VK_BC_ARRAY_TRIM","1",1); setenv("DM_VK_POOL_PRESSURE_TRIM","0",1);
    assert(!vk_bc_cold_pressure()); unsetenv("DM_VK_POOL_PRESSURE_TRIM");
    setenv("DM_VK_TEXDUMP","1",1); assert(!vk_bc_cold_pressure()); unsetenv("DM_VK_TEXDUMP");
    sweep_at(2400); assert(!dropped);
    done=7; capture=1; sweep_at(2700); capture=0;
    open_sub=1; sweep_at(3000); open_sub=0;
    failed=1; sweep_at(3300); failed=0;
    recover=1; sweep_at(3600); recover=0;
    assert(!dropped && !g_bc_cold.count);
    g_bc_low_ns=100; sweep_at(3900);
    assert(dropped==&b && g_by_key.cap==2 && releases==4 && g_bc_cold.count==1);
    akey key={2,256,1},other={2,255,2};
    uintptr_t addr=(uintptr_t)guest;
    vk_bc_cold copy=g_bc_cold;
    assert(!vk_bc_claim(&copy,&other,addr,1,4000) && copy.count==1);
    assert(!vk_bc_claim(&copy,&other,addr,2,4000) && !copy.count);
    copy=g_bc_cold;
    assert(!vk_bc_claim(&copy,&key,addr+1,128,4000) && !copy.count);
    copy=g_bc_cold; vk_bc_forget_pool(&copy,3); assert(copy.count==1);
    vk_bc_forget_pool(&copy,2); assert(!copy.count);
    for (int i=0;i<VK_BC_RETIRED_MAX;i++) {
        akey k={2,i*128,1}; vkimg_t x=a; x.off=k.off;
        assert(vk_bc_remember(&copy,&k,&x,3900));
    }
    assert(!vk_bc_remember(&copy,&key,&b,3900));
    vk_bc_forget_pool(&copy,2); assert(!copy.count);
    vkimg_t fresh={.native_bc_bytes=b.native_bc_bytes,.layers=83,.size=128};
    fresh.bc_reload=vk_bc_claim(&g_bc_cold,&key,addr,128,4000);
    assert(fresh.bc_reload && !g_bc_cold.count && g_bc_cold.hold_until==9400);
    tex_t t={guest,123,{128}}; vkfmt_t f={1,0};
    fail_stage=1;
    assert(!bc_reload_array(&fresh,&t,&f) && !fresh.looked && fresh.pkg_upload_pending);
    vkimg_t superseded=fresh; superseded.content_seq++;
    assert(bc_reload_array(&superseded,&t,&f)==&superseded && !superseded.pkg_upload_pending);
    g_tex_frame+=3; assert(!bc_reload_array(&fresh,&t,&f) && g_pkg_n==1);
    guest[0]=99; guest[127]=77; fail_stage=0; g_tex_frame++;
    assert(bc_reload_array(&fresh,&t,&f)==&fresh && !fresh.bc_reload && fresh.looked);
    assert(!memcmp(uploaded,guest,128) && g_pkg_n==2 && !fresh.pkg_upload_pending);
    dropped=NULL; sweep_at(9300); assert(!dropped);
    sweep_at(9600); assert(dropped==&a && g_by_key.cap==1 && releases==4);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'cold'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O2',
                            '-pthread', '-I', str(SRC), '-x', 'c', '-', '-o', str(exe)],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True)
