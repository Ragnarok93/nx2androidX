"""Clear-only passes publish precisely the color attachments actually modified."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ClearPublication(unittest.TestCase):
    def test_clear_only_and_draw_pass_publication(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        def extract(name):
            start = src.index(name)
            return src[start:src.index('\n}',start)+2]
        clear = extract('static void clear_color(')
        end = extract('void vk_end_pass(void) {')
        mask = extract('static unsigned bc_copyback_mask(') if 'static unsigned bc_copyback_mask(' in src else ''
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include "gfx_vk_resolution_range.h"
#include "gfx_vk_resolution_work.h"
static nx_rs_work g_rs_work;
#include <stdatomic.h>
#include <stdlib.h>
#define __ANDROID__ 1
#include "nvn_clear_color.h"
#define VK_NULL_HANDLE 0
#define VK_FORMAT_UNDEFINED 0
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_ATTACHMENT_LOAD_OP_LOAD 0
#define VK_ATTACHMENT_LOAD_OP_CLEAR 1
#define VK_ATTACHMENT_LOAD_OP_DONT_CARE 2
#define VK_ATTACHMENT_STORE_OP_STORE 0
#define VK_ATTACHMENT_STORE_OP_DONT_CARE 1
#define VK_ATTACHMENT_STORE_OP_NONE 1000301000
#define VKLOG(...) ((void)0)
#define VKRED_ONCE(...) ((void)0)
typedef struct {struct {uint32_t width,height;} extent;} VkRect2D;
typedef union {float float32[4];int32_t int32[4];uint32_t uint32[4];} VkClearColorValue;
typedef union {VkClearColorValue color;} VkClearValue;
typedef struct {uint32_t aspectMask,colorAttachment;VkClearValue clearValue;} VkClearAttachment;
typedef struct {VkRect2D rect;uint32_t baseArrayLayer,layerCount;} VkClearRect;
static int fragment_attachment_class(int f){(void)f;return 0;}
static struct {int ncol,pass_open,cfmt[8],rp_pass,pass_w,pass_h,bound_pipe;} S;
static int P_alias[8],g_s0_image,P_cleared;
static unsigned P_color_cleared,P_color_drawn;
static struct {int *im;} P_att[9];
static struct {int storeOp;} P_da;
static struct {unsigned target;} g_rs_frame;
static uint64_t P_feedback_fs;
static int g_rs_replay,rs_scene_active;
static unsigned scene_writes,P_ds_drawn;
static unsigned rs_scene_publish_ds(int *im,unsigned mask){assert(im);return mask;}
static void rs_scene_end(int cb,unsigned mask,unsigned ds){(void)cb;scene_writes=mask|(ds<<7);rs_scene_active=0;}
static struct {int loadOp,storeOp;VkClearValue clearValue;} P_ca[8];
static int g_pass_wmem;
static struct {uint32_t layerCount;void *pDepthAttachment;} P_ri;
static struct {int folded;} g_vkst;
static int images[8],masked_ok,commit_ok=1,whole=1,empty,recorded;
static unsigned published,backed,linear;
static unsigned g_pass_draws;static int g_x_listpasses,g_pd_frame_has_scene,g_input_pending,g_x_tracepass=-1,g_sub_pass,g_lin_back=1,g_tf_in_pass,g_rs_pass_scaled;
static int g_pass_bb[4];static unsigned g_rs_recorded_passes;static _Atomic int g_pd_user_pending;
static struct {unsigned pw,ph;} g_rs_raster,g_capture_largest_scaled;
typedef int Dl_info;
static int dladdr(void *p,Dl_info *di){(void)p;(void)di;return 0;} /* unreachable diagnostic branch uses base below */
static void list_reads(const char *s){(void)s;}
static int capture_level_timeline(int n){return n;}
static int begin_pass(void){return 1;}
void vk_end_pass(void);
static int pass_commit(void){if(!commit_ok)return 0;S.pass_open=1;return 1;}
static int pass_whole(VkRect2D r){return whole && r.extent.width!=0;}
static VkRect2D scissor_rect(void){return (VkRect2D){{empty?0:32,32}};}
static int clear_masked(const p_clear_color *c,VkRect2D r){(void)c;(void)r;if(!masked_ok || !pass_commit())return 0;recorded++;return 1;}
static int vk_cmd(void){return 0;}
static void vkCmdClearAttachments(int cb,int n,const VkClearAttachment *a,int nr,const VkClearRect *r){(void)cb;(void)n;(void)a;(void)nr;(void)r;recorded++;}
static void vkCmdEndRenderPass(int cb){(void)cb;}
static void vkCmdEndRendering(int cb){(void)cb;}
static void guest_staged_timing_end(int cb){(void)cb;} /* timing is exercised by its own fixture */
static void input_capture_end_pass(void){}
enum { VK_CONTENT_GPU = 1 };
static void vk_tex_note_content_write(int *im,unsigned kind){(void)im;(void)kind;}
static void vk_tex_bc_alias_publish(int cb,int *im){(void)cb;if(im)published|=1u<<*im;}
static void vk_pass_ts(int end,uint32_t w,uint32_t h,uint32_t fmt,uint32_t draws){(void)end;(void)w;(void)h;(void)fmt;(void)draws;}
static void pass_dump(void){}
static void guest_store_clear(void){}
static void crumb_mark(int n){(void)n;}
int setenv(const char *a,const char *b,int c){(void)a;(void)b;(void)c;return 0;}
'''
        fixture = fixture.replace('typedef int Dl_info;', 'typedef struct {void *dli_fbase;} Dl_info;')
        if 'bc_draw_back(written)' in end or 'bc_draw_back(bc_copyback_mask(written))' in end:
            fixture += 'static void bc_draw_back(unsigned mask){backed=mask;}\nstatic void lin_back(unsigned mask){linear=mask;}\n'
        else:
            fixture += 'static void bc_draw_back(void){backed=255;}\nstatic void lin_back(void){linear=255;}\n'
        cases = r'''
static void reset(int open){S.pass_open=open;g_pass_draws=0;P_cleared=0;P_color_cleared=P_color_drawn=0;published=backed=linear=0;recorded=0;masked_ok=1;commit_ok=1;whole=1;empty=0;g_pass_wmem=0;for(int i=0;i<8;i++){P_ca[i].loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;P_ca[i].storeOp=VK_ATTACHMENT_STORE_OP_STORE;}}
int main(void){
    S.ncol=8;for(int i=0;i<8;i++){S.cfmt[i]=1;P_alias[i]=i;images[i]=i;P_att[i].im=&images[i];}
    P_ri.layerCount=1;
    p_clear_color c={.index=2,.mask=15};
    reset(1);clear_color(&c);assert(recorded==1);vk_end_pass();assert(published==4 && backed==4 && linear==4);
    reset(2);clear_color(&c);assert(recorded==0 && P_cleared);vk_end_pass();assert(published==4 && backed==4 && linear==4);
    reset(1);c.mask=8;P_alias[2]=5;clear_color(&c);assert(recorded==1);vk_end_pass();assert(published==32 && backed==32 && linear==32);
    reset(1);masked_ok=0;clear_color(&c);vk_end_pass();assert(!recorded && !published && !backed && !linear);
    reset(1);empty=1;clear_color(&c);vk_end_pass();assert(!recorded && !published && !backed && !linear);
    reset(2);commit_ok=0;clear_color(&c);vk_end_pass();assert(!recorded && !published && !backed && !linear);
    reset(1);g_pass_draws=1;P_color_drawn=0x24;vk_end_pass();assert(published==0x24 && backed==0x24 && linear==0x24);
    reset(1);g_pass_draws=1;P_color_drawn=0x24;g_pass_wmem=1;vk_end_pass();assert(backed==255 && linear==0x24);
    reset(1);g_pass_draws=1;P_color_drawn=0x24;P_ca[1].loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    P_ca[3].storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;P_ca[6].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
    vk_end_pass();assert(backed==0x6e && linear==0x24);
    reset(1);g_pass_draws=1;P_color_drawn=0x88;P_feedback_fs=1;rs_scene_active=1;
    vk_end_pass();assert(scene_writes==0x88 && !P_feedback_fs && !rs_scene_active && published==0x88);
    reset(1);g_rs_replay=1;g_rs_frame.target=75;g_rs_pass_scaled=1;rs_scene_active=1;
    P_att[8].im=&images[0];P_da.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    P_color_cleared=2;P_ds_drawn=2;g_pass_draws=1;vk_end_pass();
    assert(scene_writes==0x102 && g_rs_recorded_passes==1 && !g_rs_pass_scaled && published==2);

    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+clear+'\n'+mask+'\n'+end+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-variable','-Wno-unused-function',
                            '-fsanitize=undefined','-I',str(ROOT/'nxnative/dm/gfx/nvn'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
