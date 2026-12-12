"""Color clear dispatch preserves unrequested channels and uses view format."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ColorClear(unittest.TestCase):
    def test_clear_dispatch(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start = src.index('static void clear_color(')
        fn = src[start:src.index('\n}', start)+2]
        fixture = r'''
#include <stdint.h>
#include <assert.h>
#define VK_FORMAT_UNDEFINED 0
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_ATTACHMENT_LOAD_OP_CLEAR 2
#define VK_ATTACHMENT_STORE_OP_STORE 0
#define VK_ATTACHMENT_STORE_OP_NONE 1000301000
#define VKRED_ONCE(...) ((void)0)
#define __ANDROID__ 1
#include "nvn_clear_color.h"
#include <math.h>
typedef struct {struct {uint32_t width,height;} extent;} VkRect2D;
typedef union {float float32[4];int32_t int32[4];uint32_t uint32[4];} VkClearColorValue;
typedef union {VkClearColorValue color;} VkClearValue;
typedef struct {uint32_t aspectMask,colorAttachment;VkClearValue clearValue;} VkClearAttachment;
typedef struct {VkRect2D rect;uint32_t baseArrayLayer,layerCount;} VkClearRect;
typedef struct {int is_int,is_sint;} vkfmt_t;
static const vkfmt_t *vk_fmt(int f) {static const vkfmt_t fmt[3]={{0,0},{1,0},{1,1}};return &fmt[f];}
static int fragment_attachment_class(int f) {return f==2?1:f==3?2:0;}
static struct {int ncol,pass_open,cfmt[8];struct {struct {int format;} d;} rt_col[8];} S;
static int P_alias[8],g_s0_image,P_cleared;
static unsigned P_color_cleared;
static struct {void *im;} P_att[8];
static struct {int loadOp,storeOp;VkClearValue clearValue;} P_ca[8];
static struct {uint32_t layerCount;} P_ri;
static struct {int folded;} g_vkst;
static int calls,masked,masked_ok,last_index,begins,commits,empty;static VkClearAttachment last;
static int ends,begin_fail;
// Match the production pass lifecycle: a fresh pass loads and stores its
// attachments; a pending pass has not yet committed its Vulkan store ops.
static int begin_pass(void){begins++;if(begin_fail)return 0;if(!S.pass_open){S.pass_open=2;for(int i=0;i<8;i++){P_ca[i].storeOp=VK_ATTACHMENT_STORE_OP_STORE;P_ca[i].loadOp=0;}P_cleared=0;P_color_cleared=0;}return 1;}
static void vk_end_pass(void){assert(S.pass_open==1);ends++;S.pass_open=0;}
static int pass_commit(void){commits++;S.pass_open=1;return 1;}
static int pass_whole(VkRect2D r){return r.extent.width!=0;}
static VkRect2D scissor_rect(void){return (VkRect2D){{empty?0:32,32}};}
static int clear_masked(const p_clear_color *c,VkRect2D r){(void)r;masked++;last_index=c->index;return masked_ok;}
static int vk_cmd(void){return 0;}
static void vkCmdClearAttachments(int cb,int n,const VkClearAttachment *a,int nr,const VkClearRect *r){(void)cb;(void)n;(void)nr;assert(r->layerCount==3);calls++;last=*a;}
'''
        cases = r'''
int main(void){
    S.ncol=2; S.cfmt[0]=1; S.cfmt[1]=2; P_alias[0]=0;P_alias[1]=1;P_ri.layerCount=3;S.pass_open=1;
    p_clear_color c={0,8,{2,3,4,5}};
    clear_color(&c);assert(masked==1 && calls==0);
    masked_ok=1;clear_color(&c);assert(masked==2 && calls==0);
    c.mask=16;clear_color(&c);assert(masked==2 && calls==0);
    c.mask=15;c.index=1;clear_color(&c);assert(calls==1 && last.colorAttachment==1 && last.clearValue.color.uint32[0]==2);
    S.cfmt[1]=3;c.rgba[0]=-2;clear_color(&c);assert(calls==2 && last.clearValue.color.int32[0]==-2);
    S.cfmt[1]=1;S.rt_col[1].d.format=2;clear_color(&c);assert(calls==3 && last.clearValue.color.float32[0]==-2);
    P_alias[0]=1;c.index=0;c.mask=8;clear_color(&c);assert(masked==3 && last_index==1 && calls==3);
    c.mask=15;S.pass_open=2;clear_color(&c);assert(calls==3 && P_cleared && g_vkst.folded==1 && P_ca[1].clearValue.color.float32[0]==-2);
    S.pass_open=1; P_alias[0]=0; S.cfmt[0]=2; c.index=0; c.mask=15;
    c.rgba[0]=4294967295.0; c.rgba[1]=16777217.0; c.rgba[2]=INFINITY; c.rgba[3]=NAN;
    clear_color(&c); assert(last.clearValue.color.uint32[0]==UINT32_MAX && last.clearValue.color.uint32[1]==16777217u && last.clearValue.color.uint32[2]==UINT32_MAX && last.clearValue.color.uint32[3]==0);
    S.cfmt[0]=3; c.rgba[0]=2147483647.0; c.rgba[1]=-16777217.0; c.rgba[2]=-INFINITY;
    clear_color(&c); assert(last.clearValue.color.int32[0]==INT32_MAX && last.clearValue.color.int32[1]==-16777217 && last.clearValue.color.int32[2]==INT32_MIN && last.clearValue.color.int32[3]==0);
    empty=1;S.pass_open=2;c.mask=15;int prior=commits;
    clear_color(&c);assert(commits==prior&&S.pass_open==2);
    c.mask=0;int before=begins;clear_color(&c);assert(begins==before);
    // An active read-only render pass must end before a full clear. The
    // reopened pass folds the clear into LOAD_OP_CLEAR and stores it.
    empty=0; c=(p_clear_color){0,15,{2,3,4,5}}; S.cfmt[0]=1;
    S.pass_open=1; P_ca[0].storeOp=VK_ATTACHMENT_STORE_OP_NONE;
    int old_calls=calls,old_ends=ends,old_begins=begins,old_folded=g_vkst.folded;
    clear_color(&c);
    assert(ends==old_ends+1 && begins==old_begins+2 && S.pass_open==2);
    assert(P_ca[0].storeOp==VK_ATTACHMENT_STORE_OP_STORE && P_ca[0].loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR);
    assert(P_ca[0].clearValue.color.float32[0]==2 && P_color_cleared==1 && calls==old_calls && g_vkst.folded==old_folded+1);
    // A pending pass may restore the cleared slot in place, without
    // changing the store policy of an unrelated read-only attachment.
    P_ca[0].storeOp=VK_ATTACHMENT_STORE_OP_NONE; P_ca[1].storeOp=VK_ATTACHMENT_STORE_OP_NONE;
    old_ends=ends;old_folded=g_vkst.folded;
    clear_color(&c);
    assert(ends==old_ends && P_ca[0].storeOp==VK_ATTACHMENT_STORE_OP_STORE && P_ca[1].storeOp==VK_ATTACHMENT_STORE_OP_NONE && g_vkst.folded==old_folded+1);
    // A masked clear of an aliased slot must restore the actual target.
    S.pass_open=1;P_alias[0]=1;P_ca[1].storeOp=VK_ATTACHMENT_STORE_OP_NONE;c.mask=8;
    int old_masked=masked;old_ends=ends;
    clear_color(&c);
    assert(ends==old_ends+1 && masked==old_masked+1 && last_index==1 && P_color_cleared==2 && P_ca[1].storeOp==VK_ATTACHMENT_STORE_OP_STORE);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)/'test.c'
            p.write_text(fixture+fn+cases)
            exe = p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function',
                            '-fsanitize=undefined,float-cast-overflow','-I',str(ROOT/'nxnative/dm/gfx/nvn'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
