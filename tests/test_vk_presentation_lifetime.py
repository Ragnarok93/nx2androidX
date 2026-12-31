"""Exercise native handoff and spatial teardown at the actual source boundaries."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class PresentationLifetime(unittest.TestCase):
    def test_native_handoff_marks_after_restore_independent_of_provenance(self):
        source = (ROOT/'gfx_vk_tex.c').read_text()
        start = source.index('vkimg_t *vk_tex_for_present(')
        end = source.index('// g_img_mu held. Mirror the native read-only', start)
        block = source[start:end]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
typedef struct { int rs_presented, scaled; } vkimg_t;
typedef int tex_t, nx_rs_draw_extent;
static vkimg_t image;
static int provenance, restore_calls;
static int vk_rs_cache_has_scaled(void) { return 0; }
static int vk_rs_preflight_view(const tex_t *t,void *v,int s,nx_rs_draw_extent *e) {
    (void)t;(void)v;(void)s;(void)e;return 0;
}
static int vk_sub_open(void) { return 1; }
void mtl_sub_begin(void) {}
uint64_t mtl_sub_commit(void) { return 1; }
int mtl_wait_guest(uint64_t a,uint64_t b) { (void)a;(void)b;return 1; }
static int vk_rs_cache_restore_all(void) { return 1; }
static void die(const char *why) { (void)why;assert(0); }
static vkimg_t *vk_tex_get(const tex_t *t,int s) { (void)s;return t?&image:NULL; }
int vk_rs_provenance(void) { return provenance; }
static int vk_rs_tracking(void) { return 0; }
#define NX_RO_PRESENT 1
static void vk_rs_note(vkimg_t *im,int note) { (void)im;(void)note; }
static int rs_is_scaled(vkimg_t *im) { return im&&im->scaled; }
static int vk_rs_require_native(vkimg_t *im) {
    assert(!im->rs_presented); // restoration occurs before exposure
    ++restore_calls;im->scaled=0;return 1;
}
'''+block+r'''
int main(void) {
    tex_t texture=0;
    assert(vk_tex_for_present(&texture)==&image && image.rs_presented);
    image=(vkimg_t){.scaled=1};provenance=1;
    assert(vk_tex_for_present(&texture)==&image && image.rs_presented);
    assert(restore_calls==1&&!image.scaled);
    assert(!vk_tex_for_present(NULL));
    return 0;
}
'''
        self.compile_run(code)

    def test_changed_presented_owner_rejected_before_allocation(self):
        source = (ROOT/'gfx_vk_tex.c').read_text()
        start = source.index('    unsigned changed=0;\n    if (!nx_rs_exchange_plan')
        end = source.index('        vk_rs_variant *next=', start)
        block = source[start:end]
        code = r'''
#include <assert.h>
#define VK_RS_GROUP_SIZE 2
typedef struct { int rs_presented; } vkimg_t;
static unsigned plan, allocs;
static int nx_rs_exchange_plan(int *states,unsigned n,unsigned w,unsigned h,unsigned *changed) {
    (void)states;(void)n;(void)w;(void)h;*changed=plan;return 1;
}
static int exchange(vkimg_t *const owners[2]) {
    int states[2]={0};unsigned w=1,h=1;
    (void)owners;
'''+block+r'''
        ++allocs;
    }
    return 2;
}
int main(void) {
    vkimg_t a={0},b={1};vkimg_t *owners[]={&a,&b};
    plan=3;assert(!exchange(owners)&&!allocs);
    plan=0;assert(exchange(owners)==1&&!allocs);
    plan=1;assert(exchange(owners)==2&&allocs==1);
    return 0;
}
'''
        self.compile_run(code)

    def test_spatial_teardown_requires_all_consumer_fences(self):
        source = (ROOT/'gfx_vk_spatial.h').read_text()
        start = source.index('static void spatial_drop_images(')
        end = source.index('static VkFormat spatial_unorm_format(', start)
        block = source[start:end]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define SP_TEMPORAL 1
#define SP_SLOTS 2
#define SP_IMAGE_COUNT 2
#define VK_TRUE 1
#define VK_SUCCESS 0
typedef unsigned VkFence;
typedef struct { unsigned width,height; } VkExtent2D;
typedef struct { VkFence last_use; } spatial_image;
static struct { unsigned dev; } V;
static struct { VkFence fence; int ctx; } g_flow;
static struct { spatial_image image[SP_IMAGE_COUNT]; VkFence fence[SP_SLOTS]; unsigned live_sources;
    uint64_t ticket,attempted_ticket,retry_after,rcas_retry_after,coordination_deferred_ticket,temporal_inapplicable_ticket;
    uint64_t query_ticket[SP_SLOTS],completion_ticket[SP_SLOTS],measured_ticket,resolve_ticket;
    int shared_output_retry,resolve_retry,supersampling;VkExtent2D resolve_extent; } g_spatial;
static unsigned ready, released, dropped, temporal_dropped;
static int vkWaitForFences(unsigned dev,unsigned n,const VkFence *f,unsigned all,uint64_t timeout) {
    (void)dev;(void)n;(void)all;(void)timeout;return (ready&(1u<<*f))?0:1;
}
static void vk_gsr2_destroy(int ctx) { (void)ctx;++temporal_dropped; }
static void spatial_release_source(unsigned slot) { ++released;g_spatial.live_sources&=~(1u<<slot); }
static void spatial_image_drop(spatial_image *im) { ++dropped;im->last_use=0; }
static void dm_recon_shared_succeeded(int *p) { *p=0; }
'''+block+r'''
int main(void) {
    g_flow.fence=1;g_flow.ctx=1;g_spatial.ticket=42;g_spatial.temporal_inapplicable_ticket=42;
    g_spatial.supersampling=1;
    g_spatial.live_sources=1;g_spatial.fence[0]=2;g_spatial.image[1].last_use=3;
    ready=1u<<1;spatial_drop_images();
    assert(!released&&!dropped&&!temporal_dropped&&g_spatial.ticket==42);
    ready|=1u<<2;spatial_drop_images();
    assert(!released&&!dropped&&!temporal_dropped&&g_spatial.ticket==42);
    ready|=1u<<3;spatial_drop_images();
    assert(!g_spatial.supersampling);
    assert(released==2&&dropped==2&&temporal_dropped==1&&!g_spatial.ticket&&!g_spatial.temporal_inapplicable_ticket);
    return 0;
}
'''
        self.compile_run(code)

    def compile_run(self, code):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)/'case.c'; src.write_text(code); exe = src.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(src),'-o',str(exe)],check=True)
            result = subprocess.run([str(exe)],capture_output=True,text=True,timeout=10)
            self.assertEqual(result.returncode,0,result.stderr)
