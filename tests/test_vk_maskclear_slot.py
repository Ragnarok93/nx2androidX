"""Exercise the production masked clear dispatch against a synthetic render pass."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MaskClearSlot(unittest.TestCase):
    def test_typed_slots_and_exact_push_constants(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start = src.index('static int clear_masked(')
        fn = src[start:src.index('\n}',start)+2]
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include <string.h>
typedef int VkPipeline,VkCommandBuffer;
#define __ANDROID__ 1
#include "nvn_clear_color.h"
typedef struct {struct {uint32_t width,height;} extent;} VkRect2D;
typedef struct {float x,y,width,height,minDepth,maxDepth;} VkViewport;
#define VK_NULL_HANDLE 0
#define VK_PIPELINE_BIND_POINT_GRAPHICS 0
#define VK_SHADER_STAGE_FRAGMENT_BIT 16
static struct {int ncol,cfmt[8],bound_pipe;} S;
static struct {VkRect2D renderArea;} P_ri;
static struct {int pl;} g_mc;
static int g_bc_stale, slot=-1, mask, draws;
static union {float f[4]; uint32_t u[4]; int32_t i[4];} pushed;
static int fragment_attachment_class(int fmt){return fmt==2 ? 1 : fmt==3 ? 2 : 0;}
static int pipeline_for(int s,int m){slot=s;mask=m;return 1;}
/* Both signatures compile, so RED exercises the original dispatch. */
#define MC_ONE(m) pipeline_for(0,m)
#define MC_TWO(s,m) pipeline_for(s,m)
#define MC_SELECT(_1,_2,NAME,...) NAME
#define mc_pipeline(...) MC_SELECT(__VA_ARGS__,MC_TWO,MC_ONE)(__VA_ARGS__)
static int pass_commit(void){return 1;}
static int vk_cmd(void){return 1;}
static void vkCmdBindPipeline(int cb,int point,int p){(void)cb;(void)point;(void)p;}
static void vkCmdSetViewport(int cb,int first,int n,const VkViewport *v){(void)cb;(void)first;(void)n;(void)v;}
static void vkCmdSetScissor(int cb,int first,int n,const VkRect2D *r){(void)cb;(void)first;(void)n;(void)r;}
static void vkCmdPushConstants(int cb,int pl,int stage,int off,int n,const void *p){(void)cb;(void)pl;(void)stage;(void)off;assert(n==16);memcpy(&pushed,p,16);}
static void vkCmdDraw(int cb,int n,int inst,int first,int base){(void)cb;(void)n;(void)inst;(void)first;(void)base;draws++;}
'''
        cases = r'''
int main(void){
    S.ncol=8;for(int i=0;i<8;i++)S.cfmt[i]=1;
    VkRect2D r={{32,32}};P_ri.renderArea=r;
    p_clear_color c={.index=3,.mask=8,.rgba={.25,-.5,1,0}};
    assert(clear_masked(&c,r));assert(slot==3 && mask==8 && draws==1 && g_bc_stale);assert(pushed.f[0]==.25f && pushed.f[1]==-.5f && pushed.f[2]==1.f && pushed.f[3]==0.f);
    c.index=7;assert(clear_masked(&c,r));assert(slot==7 && draws==2);
    S.cfmt[7]=2;c.rgba[0]=4294967295.0;c.rgba[1]=16777217.0;c.rgba[2]=2147483649.0;c.rgba[3]=-1;
    assert(clear_masked(&c,r));assert(slot==7 && draws==3 && pushed.u[0]==UINT32_MAX && pushed.u[1]==16777217u && pushed.u[2]==2147483649u && pushed.u[3]==0);
    S.cfmt[7]=3;c.rgba[0]=2147483647.0;c.rgba[1]=-16777217.0;c.rgba[2]=-2147483648.0;c.rgba[3]=0;
    assert(clear_masked(&c,r));assert(draws==4 && pushed.i[0]==INT32_MAX && pushed.i[1]==-16777217 && pushed.i[2]==INT32_MIN && pushed.i[3]==0);
    S.cfmt[7]=0;assert(!clear_masked(&c,r));assert(draws==4);
    c.index=0;c.rgba[0]=.25;assert(clear_masked(&c,r));assert(slot==0 && draws==5 && pushed.f[0]==.25f);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+fn+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(ROOT/'nxnative/dm/gfx/nvn'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
