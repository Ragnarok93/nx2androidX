"""Exercise production depth/stencil pass transitions and clear handling."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / "nxnative/dm"


@unittest.skipUnless(shutil.which("cc"), "host C compiler required")
class DepthStore(unittest.TestCase):
    def test_read_only_depth_pass_preserves_clears_and_write_transitions(self):
        replay = (DM / "android/gfx_vk_exec.c").read_text()
        plan = replay[replay.index("static int stencil_read_only("):
                      replay.index("static VkRect2D scissor_rect(")]
        start=plan.index("// Avoid a color attachment STORE")
        finish=plan.index("static int prepare_draw_pass(")
        plan=plan[:start]+plan[finish:]
        clear = replay[replay.index("static void clear_ds("):
                       replay.index("// ---------------- formats and enums")]
        source = r'''
#define VK_NO_PROTOTYPES
#include <assert.h>
#include <vulkan/vulkan_core.h>
#include "nvn_obj.h"
#define VKLOG(...) ((void)0)
#define VKRED_ONCE(...) ((void)0)
static struct { VkPhysicalDeviceProperties props; } V;
static struct { ds_st ds; int pass_open, swmask[2]; VkImageAspectFlags daspect; } S;
static struct { VkImageUsageFlags usage; } depth = {VK_IMAGE_USAGE_SAMPLED_BIT};
static struct { typeof(depth) *im; } P_att[9];
static VkRenderingAttachmentInfo P_da, P_sa;
static VkRenderingInfo P_ri = {.layerCount = 1};
static struct { unsigned folded; } g_vkst;
static int g_x_depth, g_x_tracepass, g_sub_pass, P_cleared, g_rs_pass_scaled;
static VkAttachmentStoreOp store[17];
static VkAttachmentLoadOp load[17];
static unsigned begins, ends, clears, masked;
static int begin_pass(void) {
    if (!S.pass_open) {
        P_att[8].im = &depth;
        P_da = P_sa = (VkRenderingAttachmentInfo){
            .imageView = (VkImageView)1,
            .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        };
        P_cleared = 0;
        S.pass_open = 2;
    }
    return 1;
}
static int rs_scene_active;
static unsigned P_ds_drawn,rs_scene_omitted;
static unsigned rs_scene_tests(void){return S.ds.dt ? VK_IMAGE_ASPECT_DEPTH_BIT : 0;}
static uint64_t P_feedback_fs,current_fs;
static uint64_t terrain_feedback_draw(void) {return current_fs;}
static void terrain_feedback_start(uint64_t fs) {if (S.pass_open==2) P_feedback_fs=fs;}
static int scene_request;
static int rs_scene_draw(int defer) {return scene_request && !defer;}
static int rs_scene_after_clear(void) {return S.pass_open==1 && masked>0;}
static void rs_scene_start(unsigned slots) {
    assert(!slots && S.pass_open==2 && P_da.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD);
}
static unsigned color_read_only_slots(void) {return 0;}
static unsigned color_store_none_slots(void) {return 0;}
static int color_read_clear_pending(unsigned slots) {(void)slots;return 0;}
static void color_store_read_only(unsigned slots) {(void)slots;}
static int pass_commit(void) {
    if (S.pass_open == 2) {
        assert(P_da.storeOp == P_sa.storeOp && begins < 17);
        store[begins] = P_da.storeOp;
        load[begins++] = P_da.loadOp;
        S.pass_open = 1;
    }
    return S.pass_open == 1;
}
static void vk_end_pass(void) {
    if (S.pass_open == 2 && P_cleared) pass_commit();
    if (S.pass_open == 1) ends++;
    S.pass_open = 0; P_feedback_fs=0;
}
static VkRect2D scissor_rect(void) { return (VkRect2D){{0,0},{128,128}}; }
static int pass_whole(VkRect2D rect) { return rect.extent.width == 128; }
static VkCommandBuffer vk_cmd(void) { return (VkCommandBuffer)1; }
static void vkCmdClearAttachments(VkCommandBuffer cb, uint32_t n, const VkClearAttachment *a,
                                   uint32_t nr, const VkClearRect *r) {
    assert(cb && n == 1 && nr == 1 && P_da.storeOp == VK_ATTACHMENT_STORE_OP_STORE);
    clears++;
}
static int clear_stencil_masked(uint32_t ref,uint32_t mask,VkRect2D r) {
    assert(ref==0&&mask==1&&r.extent.width==128);
    if (!pass_commit()) return 0;
    masked++;return 1;
}
''' + plan + clear + r'''
int main(void) {
    V.props.apiVersion = VK_API_VERSION_1_3;
    S.daspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    S.ds.dt = S.ds.st = 1;
    S.swmask[0] = S.swmask[1] = 0xff;
    S.ds.fail_f = S.ds.zfail_f = S.ds.zpass_f = NVN_STENCIL_OP_KEEP;
    S.ds.fail_b = S.ds.zfail_b = S.ds.zpass_b = NVN_STENCIL_OP_KEEP;
    p_clear_ds c = {.depth_mask = 1};
    clear_ds(&c);
    assert(S.pass_open == 2 && P_cleared && begins == 0);
    assert(begin_draw_pass() && begins == 2 && ends == 1);
    assert(store[0] == VK_ATTACHMENT_STORE_OP_STORE && load[0] == VK_ATTACHMENT_LOAD_OP_CLEAR);
    assert(store[1] == VK_ATTACHMENT_STORE_OP_NONE && load[1] == VK_ATTACHMENT_LOAD_OP_LOAD);
    assert(begin_draw_pass() && begins == 2);

    S.ds.dw = 1;
    assert(begin_draw_pass() && begins == 3 && store[2] == VK_ATTACHMENT_STORE_OP_STORE);
    S.ds.dw = 0;
    S.ds.zpass_b = NVN_STENCIL_OP_REPLACE;
    assert(begin_draw_pass() && begins == 3);
    S.swmask[1] = 0;
    assert(begin_draw_pass() && begins == 4 && store[3] == VK_ATTACHMENT_STORE_OP_NONE);

    clear_ds(&c);
    assert(P_cleared && S.pass_open == 2);
    assert(begin_draw_pass() && begins == 6 && load[4] == VK_ATTACHMENT_LOAD_OP_CLEAR);
    assert(store[4] == VK_ATTACHMENT_STORE_OP_STORE && store[5] == VK_ATTACHMENT_STORE_OP_NONE);

    // A masked stencil clear cannot fold and needs a writable pass.
    c = (p_clear_ds){.stencil_mask = 1};
    clear_ds(&c);
    assert(!clears && masked == 1 && begins == 7 && store[6] == VK_ATTACHMENT_STORE_OP_STORE);
    vk_end_pass();
    V.props.apiVersion = VK_API_VERSION_1_2;
    assert(begin_draw_pass() && begins == 8 && store[7] == VK_ATTACHMENT_STORE_OP_STORE);

    // A draw can prepare a read-only pass and then fail descriptor/pipeline
    // preparation without committing it. The next writable draw must store.
    vk_end_pass();
    V.props.apiVersion = VK_API_VERSION_1_3;
    assert(prepare_draw_pass(1) && S.pass_open == 2);
    assert(P_da.storeOp == VK_ATTACHMENT_STORE_OP_NONE);
    unsigned prior_ends = ends;
    S.ds.dw = 1;
    assert(begin_draw_pass() && begins == 9 && ends == prior_ends);
    assert(store[8] == VK_ATTACHMENT_STORE_OP_STORE);

    // Full depth clear after a deferred read-only draw must store before a
    // later read-only draw loads the cleared value.
    vk_end_pass(); S.ds.dw = 0;
    assert(prepare_draw_pass(1) && S.pass_open == 2);
    prior_ends = ends;
    c = (p_clear_ds){.depth_mask = 1};
    clear_ds(&c);
    assert(S.pass_open == 2 && P_cleared && ends == prior_ends);
    assert(P_da.storeOp == VK_ATTACHMENT_STORE_OP_STORE &&
           P_sa.storeOp == VK_ATTACHMENT_STORE_OP_STORE);
    assert(begin_draw_pass() && begins == 11 && ends == prior_ends + 1);
    assert(store[9] == VK_ATTACHMENT_STORE_OP_STORE && load[9] == VK_ATTACHMENT_LOAD_OP_CLEAR);
    assert(store[10] == VK_ATTACHMENT_STORE_OP_NONE);

    vk_end_pass();
    assert(prepare_draw_pass(1) && S.pass_open == 2);
    prior_ends = ends;
    c = (p_clear_ds){.stencil_mask = 1};
    clear_ds(&c);
    assert(masked == 2 && begins == 12 && ends == prior_ends &&
           store[11] == VK_ATTACHMENT_STORE_OP_STORE);
    // The masked clear committed a native pass. The first eligible draw
    // must enter the regular scale selection path with LOAD contents.
    scene_request=1;
    assert(begin_draw_pass() && begins==13 && ends==prior_ends+1);
    scene_request=0;
    // The producer, two distinct blends and following consumer require
    // separate passes. Draws within a blend share one input snapshot.
    prior_ends = ends;
    current_fs = 1;
    assert(begin_draw_pass() && ends == prior_ends+1);
    assert(begin_draw_pass() && ends == prior_ends+1);
    current_fs = 2;
    assert(begin_draw_pass() && ends == prior_ends+2);
    current_fs = 0;
    assert(begin_draw_pass() && ends == prior_ends+3);
    // Split before the next draw enables testing on a previously unused plane.
    scene_request=rs_scene_active=g_rs_pass_scaled=1;
    rs_scene_omitted=VK_IMAGE_ASPECT_DEPTH_BIT;
    assert(begin_draw_pass() && ends==prior_ends+4);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "depth_store.c"
            exe = src.with_suffix("")
            src.write_text(source)
            subprocess.run(["cc", "-std=gnu11", "-I", str(DM / "third_party/vulkan-headers/include"),
                            "-I", str(DM / "gfx/nvn"), "-I", str(DM / "gfx/nvn/include"),
                            str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
