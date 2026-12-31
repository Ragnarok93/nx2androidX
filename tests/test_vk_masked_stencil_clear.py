"""Partial stencil clears preserve unselected stencil bits and depth/color state."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
class MaskedStencilClear(unittest.TestCase):
    def test_masked_clear_dispatch(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a=source.index('static void clear_ds(')
        body=source[a:source.index('\n}',a)+2]
        fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define VKLOG(...) ((void)0)
#define VKRED_ONCE(...) ((void)0)
enum {VK_IMAGE_ASPECT_DEPTH_BIT=2,VK_IMAGE_ASPECT_STENCIL_BIT=4,VK_ATTACHMENT_STORE_OP_STORE=0,VK_ATTACHMENT_STORE_OP_NONE=2,VK_ATTACHMENT_LOAD_OP_CLEAR=1};
typedef unsigned VkImageAspectFlags;
typedef struct{struct{int x,y;}offset;struct{unsigned width,height;}extent;} VkRect2D;
typedef struct{float depth;uint32_t stencil;} DS;
typedef union{DS depthStencil;} VkClearValue;
typedef struct{unsigned aspectMask,colorAttachment;VkClearValue clearValue;} VkClearAttachment;
typedef struct{VkRect2D rect;unsigned baseArrayLayer,layerCount;} VkClearRect;
typedef struct{float depth;int depth_mask,stencil,stencil_mask;} p_clear_ds;
static struct{int pass_open;unsigned daspect;} S;
static struct{int storeOp,loadOp;VkClearValue clearValue;} P_da,P_sa;
static struct{unsigned layerCount;} P_ri={3};
static struct{unsigned folded;} g_vkst;
static int P_cleared,g_x_tracepass,g_sub_pass,g_rs_pass_scaled,ends,masked,full,depth,fail,empty,whole,change_extent,begins;
static unsigned value,last_mask,last_ref;
static unsigned P_ds_drawn,rs_scene_active,rs_scene_omitted;
static int begin_pass(void){begins++;if(!S.pass_open){S.pass_open=2;P_da.storeOp=P_sa.storeOp=0;if(change_extent)empty=0;}return 1;}
static int pass_commit(void){S.pass_open=1;return 1;}
static void vk_end_pass(void){S.pass_open=0;ends++;}
static VkRect2D scissor_rect(void){return (VkRect2D){{0,0},{empty?0:32,32}};}
static int pass_whole(VkRect2D r){return whole&&r.extent.width;}
static int vk_cmd(void){return 1;}
static void vkCmdClearAttachments(int cb,int n,const VkClearAttachment*a,int nr,const VkClearRect*r){assert(cb&&n==1&&nr==1&&r->layerCount==3);if(a->aspectMask&2)depth++;if(a->aspectMask&4){full++;value=a->clearValue.depthStencil.stencil;}}
static int clear_stencil_masked(unsigned ref,unsigned mask,VkRect2D r){assert(r.extent.width&&r.extent.height);if(fail)return 0;pass_commit();masked++;last_mask=mask;last_ref=ref;value=(value&~mask)|(ref&mask);return 1;}
'''
        cases=r'''
int main(void){
 S.daspect=6;S.pass_open=1;value=0xa5;p_clear_ds c={.stencil=0x1b,.stencil_mask=0x0f};
 clear_ds(&c);assert(value==0xab&&masked==1&&!full&&last_mask==15&&last_ref==27&&P_ds_drawn==4);
 c.stencil_mask=0x100;clear_ds(&c);assert(masked==1&&!full&&value==0xab);
 c.stencil_mask=0xff;clear_ds(&c);assert(full==1&&value==27);
 c.stencil_mask=0x0f;c.depth_mask=1;c.depth=.5f;clear_ds(&c);assert(depth==1&&masked==2&&full==1);
 S.pass_open=2;whole=1;clear_ds(&c);assert(P_da.loadOp==1&&P_da.clearValue.depthStencil.depth==.5f&&P_cleared&&g_vkst.folded==1&&masked==3&&S.pass_open==1);
 P_da.storeOp=P_sa.storeOp=2;clear_ds(&c);assert(ends==1&&masked==4&&S.pass_open==1);
 fail=1;value=0xa5;P_ds_drawn=0;clear_ds(&c);assert(value==0xa5&&masked==4&&full==1&&P_ds_drawn==2);
 empty=1;clear_ds(&c);assert(masked==4&&full==1);empty=0;
 S.daspect=2;c.depth_mask=0;clear_ds(&c);assert(masked==4&&full==1);
 // Empty native clear cannot split a read-only pass.
 S.daspect=6;S.pass_open=1;P_da.storeOp=P_sa.storeOp=2;
 empty=1;c.depth_mask=1;c.stencil_mask=0;int prior=ends;
 clear_ds(&c);assert(ends==prior&&S.pass_open==1);
 // Scaled scissor may become nonempty when reopened.
 g_rs_pass_scaled=1;change_extent=1;whole=0;int prior_depth=depth;
 clear_ds(&c);assert(ends==prior+1&&depth==prior_depth+1);
 // No selected aspect: do not prepare a new pass.
 S.pass_open=0;c.depth_mask=0;c.stencil_mask=0x100;int prior_begins=begins;
 clear_ds(&c);assert(begins==prior_begins&&!S.pass_open);
 (void)g_sub_pass;return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(fixture+body+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        self.assertEqual(source.count('int has_stencil = fmt_has_stencil(df);'),2)
        self.assertIn('vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, mask);',source)
        self.assertIn('vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, ref);',source)
        self.assertIn('if (!stencil) cba[slot].colorWriteMask = k.mask;',source)
