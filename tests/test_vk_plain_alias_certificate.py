"""A full stored color clear can certify every nonconflicting alias producer."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PlainAliasCertificate(unittest.TestCase):
    def test_multi_target_clear_and_conflict_rejection(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start = src.index('static void guest_store_clear(void) {')
        if 'static void plain_alias_store_clear(void) {' in src:
            start = src.index('static void plain_alias_store_clear(void) {')
        end = src.index('\n}',src.index('static void guest_store_clear(void) {',start))+2
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include <stddef.h>
#include <string.h>
#define VK_FORMAT_R8G8B8A8_UNORM 1
#define VK_ATTACHMENT_LOAD_OP_CLEAR 2
#define VK_ATTACHMENT_STORE_OP_STORE 1
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_CONTENT_GPU 1
static uint64_t g_tex_frame=10,g_guest_clear_revision=1;
static uint64_t mtl_last_fence(void){return 20;}
typedef struct {struct {int x,y;} offset;struct {unsigned width,height;} extent;} VkRect2D;
typedef struct {unsigned aspectMask,baseMipLevel,levelCount,baseArrayLayer,layerCount;} VkImageSubresourceRange;
typedef struct {unsigned bpb;} nvn_texlayout;
typedef struct {uint64_t pool;int64_t off,size;unsigned fmt,levels,layers,d,samples,w,h;int rs_backing,bc_of;nvn_texlayout plain_alias_layout;
uint64_t wseq,guest_clear_frame,guest_clear_write,guest_clear_submit,content_seq,plain_alias_write;unsigned content_kind;} vkimg_t;
static struct {vkimg_t *im;VkImageSubresourceRange range;} P_att[9];
static struct {unsigned imageView,loadOp,storeOp,resolveImageView;} P_ca[8];
static struct {VkRect2D renderArea;unsigned layerCount,colorAttachmentCount;void *pDepthAttachment,*pStencilAttachment;} P_ri;
static unsigned P_color_cleared;
static int g_pass_wmem;
'''
        cases = r'''
static vkimg_t a,b,c;
static void setup(void){
    memset(P_att,0,sizeof P_att);memset(P_ca,0,sizeof P_ca);
    a=(vkimg_t){.pool=1,.off=0,.size=4096,.fmt=1,.levels=1,.layers=1,.d=1,.samples=1,.w=32,.h=16,.plain_alias_layout={4},.wseq=3,.content_seq=10,.content_kind=1};
    b=a;b.off=4096;b.fmt=2;b.wseq=4;b.content_seq=11;
    P_att[0].im=&a;P_att[1].im=&b;
    P_att[0].range=P_att[1].range=(VkImageSubresourceRange){1,0,1,0,1};
    P_ca[0].imageView=P_ca[1].imageView=1;P_ca[0].loadOp=P_ca[1].loadOp=2;P_ca[0].storeOp=P_ca[1].storeOp=1;
    P_ri.renderArea=(VkRect2D){{0,0},{32,16}};P_ri.layerCount=1;P_ri.colorAttachmentCount=2;P_ri.pDepthAttachment=P_ri.pStencilAttachment=NULL;P_color_cleared=3;
}
int main(void){
    setup();guest_store_clear();assert(a.plain_alias_write==3 && b.plain_alias_write==4);assert(!a.guest_clear_write && !b.guest_clear_write);
    setup();b.off=2048;guest_store_clear();assert(!a.plain_alias_write && !b.plain_alias_write);
    setup();P_ca[1].storeOp=0;guest_store_clear();assert(a.plain_alias_write==3 && !b.plain_alias_write);
    setup();P_att[1].range.baseMipLevel=1;guest_store_clear();assert(a.plain_alias_write==3 && !b.plain_alias_write);
    setup();P_color_cleared=1;guest_store_clear();assert(a.plain_alias_write==3 && !b.plain_alias_write);
    setup();P_ri.renderArea.extent.width=16;guest_store_clear();assert(!a.plain_alias_write && !b.plain_alias_write);
    setup();c=a;P_att[8].im=&c;P_ri.pDepthAttachment=&c;guest_store_clear();assert(!a.plain_alias_write && b.plain_alias_write==4);
    setup();P_ri.colorAttachmentCount=1;P_att[1].im=NULL;guest_store_clear();assert(a.plain_alias_write==3 && a.guest_clear_write==3);
    setup();g_pass_wmem=1;guest_store_clear();assert(!a.plain_alias_write && !b.plain_alias_write);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
