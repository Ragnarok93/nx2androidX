"""Exercise replay selection, private attachments and transfer commands without an ICD."""
from pathlib import Path
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1]/"nxnative/dm"
VK = DM/"android"
NVN = DM/"gfx/nvn"


def section(path, start, end):
    src = (VK/path).read_text()
    a = src.index(start)
    return src[a:src.index(end, a)]


class SceneReplay(unittest.TestCase):
    def test_private_draw_and_attachment_transfers(self):
        types = section("gfx_vk.h", "typedef struct vkimg vkimg_t;",
                        "// Replay thread, outside any render pass.")
        draw = section("gfx_vk_exec.c", "static int rs_scene_draw(int defer)",
                       "static uint64_t terrain_feedback_draw")
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d)/"scene"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-parameter", "-Wno-unused-function",
                            "-I", DM/"third_party/vulkan-headers/include",
                            "-I", VK, "-I", NVN, "-I", NVN/"include",
                            "-x", "c", "-", "-o", exe], text=True, check=True,
                           input=PREAMBLE + types + DRIVER + draw + CASES)
            subprocess.run([exe], check=True, timeout=10)


PREAMBLE = r"""
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "nvn_obj.h"
#include "gfx_vk_resolution_extent.h"
#include "gfx_vk_resolution_work.h"
"""

DRIVER = r"""
static struct { VkPhysicalDeviceProperties props; } V;
static struct { vkimg_t *im; unsigned w,h,layers; VkFormat fmt; } P_att[9];
static VkRenderingInfo P_ri;
static VkRenderingAttachmentInfo P_ca[8],P_da,P_sa;
static nx_rs_raster g_rs_raster;
static nx_rs_work g_rs_work;
static struct {unsigned target;} g_rs_frame;
typedef struct {uint64_t key; int writes;} shader;
static shader vs={87,0},fs={22,0};
static struct { unsigned rt_n,pass_open,rast_discard,pass_w,pass_h; shader *sh[3]; ds_st ds; p_depth_bounds bounds; } S;
enum { VK_CONTENT_GPU=1 };
static void vk_tex_note_content_write(vkimg_t *im,unsigned kind){assert(kind==VK_CONTENT_GPU);im->content_seq++;}
static unsigned g_pass_draws,g_tf_in_pass;
static int g_rs_pass_scaled,g_rs_scopes=1,g_tf_on,g_pd_state,g_x_nobar,g_x_color,g_x_depth;
static int g_bis_on,g_x_listpasses,P_plain_alias_active;
static vkimg_t g_s0_image,images[9];
static unsigned allocs,imports,exports,fail_at;
static int vertex_debug_mode(uint64_t k){return 0;}
static int shader_wmem(shader *s){return s && s->writes;}
static int vk_rs_cache_has_scaled(void){return 0;}
static VkCommandBuffer vk_cmd(void){return VK_NULL_HANDLE;}
static void vk_img_barrier_all(VkCommandBuffer cb){}
typedef struct {int is_int,compressed,dec;} vkfmt_t;
static const vkfmt_t *vk_fmt(int fmt){static const vkfmt_t f={0};return &f;}
static vk_rs_variant *vk_rs_scene_view(const vkimg_t *im,unsigned w,unsigned h,VkFormat fmt) {
    if (++allocs==fail_at) return NULL;
    vk_rs_variant *v=calloc(1,sizeof *v);
    assert(v);
    v->logical_w=im->w;v->logical_h=im->h;
    v->physical_w=w;v->physical_h=h;v->format=im->fmt;v->aspect=im->aspect;
    v->image=(VkImage)(uintptr_t)(100+allocs);
    v->view=(VkImageView)(uintptr_t)(100+allocs);
    return v;
}
static void vk_rs_variant_retire(vk_rs_variant *v){free(v);}
static int rs_scene_transfer_prepare(const nx_rs_raster *r){return 0;}
static void rs_scene_transfer(VkCommandBuffer cb,VkImage a,VkImage b,VkImageAspectFlags aspect,
                              VkOffset3D from,VkOffset3D to,unsigned bytes){abort();}
#define VKLOG(...) ((void)0)
#define format_properties_cached(fn,pd,fmt) ((VkFormatProperties){.optimalTilingFeatures= \
    VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT})
#define vkCmdPipelineBarrier(a,b,c,d,e,f,g,h,i,barrier) ((void)(barrier))
#define vkCmdCopyImage(a,b,c,d,e,f,copy) ((void)(copy),abort())
void vkCmdBlitImage(VkCommandBuffer cb,VkImage src,VkImageLayout sl,VkImage dst,VkImageLayout dl,
                    uint32_t count,const VkImageBlit *blit,VkFilter filter) {
    int store=(uintptr_t)src>=100;
    assert(store!=((uintptr_t)dst>=100));
    unsigned index=(unsigned)(uintptr_t)(store?dst:src)-1;
    if(index==9 && images[8].img==(VkImage)(uintptr_t)10) index=8;
    assert(index<9 && count==1 && filter==VK_FILTER_NEAREST);
    assert(blit->srcSubresource.aspectMask&images[index].aspect);
    assert(blit->srcSubresource.aspectMask==blit->dstSubresource.aspectMask);
    if(index==8) assert(store); // Native depth/stencil is never resampled for a comparison.
    VkOffset3D n=store?blit->dstOffsets[1]:blit->srcOffsets[1];
    VkOffset3D p=store?blit->srcOffsets[1]:blit->dstOffsets[1];
    assert((unsigned)n.x==S.pass_w && (unsigned)n.y==S.pass_h);
    assert((unsigned)p.x==(S.pass_w*g_rs_frame.target+50)/100);
    assert((unsigned)p.y==(S.pass_h*g_rs_frame.target+50)/100);
    if(store)exports++;else imports++;
}
#include "gfx_vk_resolution_scene.inc"
"""

CASES = r"""
static void open_group(unsigned pct,unsigned frame,unsigned w,unsigned h,int mrt) {
    S.sh[0]=&vs; S.sh[1]=&fs; S.pass_open=2; S.rt_n=mrt?6:1;
    S.pass_w=w; S.pass_h=h;
    rs_scene_frame(pct,frame);
    nx_rs_work_frame(&g_rs_work,frame);
    g_rs_frame.target=pct;
    imports=exports=0;
    memset(P_att,0,sizeof P_att);
    memset(P_ca,0,sizeof P_ca);
    P_da=P_sa=(VkRenderingAttachmentInfo){0};
    P_ri=(VkRenderingInfo){.renderArea.extent={w,h},.layerCount=1,
        .colorAttachmentCount=S.rt_n,.pColorAttachments=P_ca,.pDepthAttachment=mrt?&P_da:NULL};
    // Sparse MRT, two inactive aliases, no proof of direct guest addresses.
    const VkFormat formats[9]={37,43,0,37,0,122,0,0,126};
    for(unsigned i=0;i<9;i++) if(formats[i] && (mrt || !i)) {
        vkimg_t *im=&images[i];
        *im=(vkimg_t){.img=(VkImage)(uintptr_t)(i+1),.fmt=formats[i],.usage=i==8?0x27:0x17,
            .aspect=i==8?2:1,.w=w,.h=h,.levels=1,.d=1,.samples=1,.layers=1,
            .target=NVN_TEXTURE_TARGET_2D,.layout=VK_IMAGE_LAYOUT_GENERAL,.content_seq=im->content_seq+1};
        P_att[i].im=im;P_att[i].w=w;P_att[i].h=h;P_att[i].fmt=im->fmt;P_att[i].layers=1;
        VkRenderingAttachmentInfo *a=i==8?&P_da:&P_ca[i];
        *a=(VkRenderingAttachmentInfo){.imageView=(VkImageView)(uintptr_t)(i+1),
            .loadOp=VK_ATTACHMENT_LOAD_OP_LOAD,
            .storeOp=i==8?VK_ATTACHMENT_STORE_OP_NONE:VK_ATTACHMENT_STORE_OP_STORE};
    }
}
static void finish(unsigned draws,unsigned writes) {
    if (rs_scene_active) rs_scene_end(vk_cmd(),writes,0);
    nx_rs_work_end(&g_rs_work,draws,g_rs_pass_scaled);
    g_rs_pass_scaled=0;
}
static void combined(unsigned frame,uint64_t seq) {
    open_group(155,frame,1384,780,1);
    images[8].aspect=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
    images[8].fmt=P_att[8].fmt=VK_FORMAT_D24_UNORM_S8_UINT;
    images[8].content_seq=seq;
    P_da.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    P_sa=P_da;P_ri.pStencilAttachment=&P_sa;
    S.ds.dt=S.ds.st=1;
}
int main(void) {
    V.props.limits.maxFramebufferWidth=V.props.limits.maxFramebufferHeight=8192;
    unsigned frame=0;
    for(unsigned pct=75;pct<=200;pct+=5) for(int mrt=0;mrt<=1;mrt++) {
        unsigned w=mrt?1152:1366,h=mrt?648:768;
        open_group(pct,++frame,w,h,mrt);
        assert(!rs_scene_draw(1));
        fs.writes=1;assert(!rs_scene_draw(0));fs.writes=0;
        if(pct==100){assert(!rs_scene_draw(0));continue;}
        assert(rs_scene_draw(0) && !rs_scene_after_clear());
        S.pass_open=1;
        assert(rs_scene_after_clear());
        g_pass_draws=1;assert(!rs_scene_after_clear());g_pass_draws=0;
        g_tf_in_pass=1;assert(!rs_scene_after_clear());g_tf_in_pass=0;
        S.pass_open=2;rs_scene_start(0);
        S.pass_open=1;assert(!rs_scene_after_clear());
        assert(rs_scene_active && g_rs_pass_scaled && imports==(mrt?4u:1u));
        assert(rs_scene_omitted==(mrt?VK_IMAGE_ASPECT_DEPTH_BIT:0));
        assert(P_ri.renderArea.extent.width==(w*pct+50)/100);
        assert(P_ri.renderArea.extent.height==(h*pct+50)/100);
        assert((uintptr_t)P_ca[0].imageView>=100 && !P_ca[2].imageView && !P_ca[4].imageView);
        assert(images[0].w==w && images[0].h==h && images[0].rs_guest_addr==0);
        finish(998,0x2b);assert(exports==(mrt?4u:1u));
    }
    // A failure in the middle of a group must leave every native view intact.
    open_group(75,++frame,1152,648,1);
    fail_at=allocs+3;rs_scene_start(0);
    assert(!imports && !exports && !rs_scene_active && !g_rs_pass_scaled);
    assert((uintptr_t)P_ca[0].imageView==1 && (uintptr_t)P_da.imageView==9);
    assert(P_ri.renderArea.extent.width==1152);finish(998,0);
    // Equal, inclusive and strict depth tests all need the same grid.
    // Reject an untracked native prepass before imports or view mutation.
    S.ds.dt=1;
    unsigned prior_allocs=allocs;
    open_group(75,++frame,1152,648,1);rs_scene_start(0);
    assert(!g_rs_pass_scaled && !imports && !exports && (uintptr_t)P_da.imageView==9 && allocs==prior_allocs);
    finish(998,0);
    open_group(75,++frame,1152,648,1);
    P_da.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;P_da.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    rs_scene_start(0);
    assert(g_rs_pass_scaled && imports==4);
    rs_scene_end(vk_cmd(),0x2b,rs_scene_publish_ds(images+8,VK_IMAGE_ASPECT_DEPTH_BIT));
    finish(998,0);assert(exports==5);
    // LOAD hits on every plane, including depth with STORE_NONE.
    open_group(75,++frame,1152,648,1);
    for(unsigned i=0;i<9;i++)if(P_att[i].im)images[i].content_seq--;
    rs_scene_start(0);assert(g_rs_pass_scaled && imports==0);
    finish(998,1);assert(exports==1);
    // Aliased color must still reimport even when matching Z stays resident.
    open_group(75,++frame,1152,648,1);
    for(unsigned i=0;i<9;i++)if(P_att[i].im)images[i].content_seq--;
    images[3].novl=1;
    rs_scene_start(0);assert(g_rs_pass_scaled && imports==1);finish(998,1);
    // A native Z write invalidates even a matching image handle.
    open_group(75,++frame,1152,648,1);
    for(unsigned i=0;i<8;i++)if(P_att[i].im)images[i].content_seq--;
    images[3].novl=1;
    rs_scene_start(0);assert(!g_rs_pass_scaled && !imports);finish(998,0);
    // A native full clear establishes an exact value. No depth round-trip
    // is needed, even when the scale changes and the physical slot retires.
    P_da.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;P_da.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    P_da.clearValue.depthStencil.depth=.625f;
    assert(rs_scene_publish_ds(images+8,0)==VK_IMAGE_ASPECT_DEPTH_BIT);
    open_group(125,++frame,1152,648,1);images[8].content_seq--;
    rs_scene_start(0);assert(g_rs_pass_scaled && imports==4);
    assert(P_da.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR && P_da.clearValue.depthStencil.depth==.625f);
    assert(!rs_scene_publish_ds(images+8,0));
    finish(998,1);assert(exports==1);
    // Even an apparently matching sequence cannot prove an aliased value.
    open_group(125,++frame,1152,648,1);images[8].content_seq--;images[8].novl=1;
    rs_scene_start(0);assert(!g_rs_pass_scaled && !imports);finish(998,0);
    rs_scene_frame(100,++frame);
    open_group(125,++frame,1152,648,1);images[8].content_seq-=2;
    rs_scene_start(0);assert(!g_rs_pass_scaled && !imports);finish(998,0);
    open_group(75,++frame,1152,648,1);images[8].samples=4;
    rs_scene_start(0);assert(!g_rs_pass_scaled && !imports);finish(998,0);
    // A combined surface alternates with a second same-sized Z target.
    // Both remain resident. Only a real stencil change can publish S.
    combined(++frame,100);
    P_da.loadOp=P_sa.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
    rs_scene_start(0);assert(g_rs_pass_scaled);
    VkImageView first=P_da.imageView;
    rs_scene_end(vk_cmd(),0,rs_scene_publish_ds(images+8,images[8].aspect));
    finish(998,0);assert(exports==2);
    combined(++frame,200);
    images[8].img=(VkImage)(uintptr_t)10;
    P_da.loadOp=P_sa.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
    rs_scene_start(0);assert(g_rs_pass_scaled && P_da.imageView!=first);
    rs_scene_end(vk_cmd(),0,rs_scene_publish_ds(images+8,images[8].aspect));
    finish(998,0);assert(exports==2);
    combined(++frame,101);
    rs_scene_start(0);assert(g_rs_pass_scaled && P_da.imageView==first);
    assert(P_da.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD && P_sa.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD);
    rs_scene_end(vk_cmd(),0,rs_scene_publish_ds(images+8,VK_IMAGE_ASPECT_STENCIL_BIT));
    finish(998,0);assert(exports==1);
    combined(++frame,102);
    rs_scene_start(0);assert(g_rs_pass_scaled && P_da.imageView==first);
    assert(!rs_scene_publish_ds(images+8,0));
    finish(998,0);assert(!exports);
    combined(++frame,102);images[8].plain_alias_incomplete=1;
    rs_scene_start(0);assert(!g_rs_pass_scaled && !imports);finish(998,0);
    rs_scene_frame(100,++frame);
}
"""
