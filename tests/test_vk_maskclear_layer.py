"""Verify the real masked-clear dispatch selects and covers all pass layers."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MaskClearLayer(unittest.TestCase):
    def test_layer_routing_and_capability_fallback(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start = src.index('static int clear_masked(')
        fn = src[start:src.index('\n}',start)+2]
        start = src.index('static int clear_stencil_masked(')
        fn += '\n' + src[start:src.index('\n}',start)+2]
        fixture = r'''#include <stdint.h>
#include <assert.h>
#define __ANDROID__ 1
#include "nvn_clear_color.h"
typedef int VkPipeline,VkCommandBuffer;
typedef struct {struct {uint32_t width,height;} extent;} VkRect2D;
typedef struct {float x,y,width,height,minDepth,maxDepth;} VkViewport;
#define VK_NULL_HANDLE 0
#define VK_PIPELINE_BIND_POINT_GRAPHICS 0
#define VK_SHADER_STAGE_FRAGMENT_BIT 16
#define VK_STENCIL_FACE_FRONT_AND_BACK 3
static struct {int ncol,cfmt[8],bound_pipe;} S;
static struct {VkRect2D renderArea;uint32_t layerCount;} P_ri;
static struct {int has_vertex_layer,has_gs;} V;
static struct {int pl;} g_mc;
static int g_bc_stale,mode=-1,fail_vertex,draws;
static unsigned instances,write_mask,reference;
static int fragment_attachment_class(int fmt){(void)fmt;return 0;}
static int pipeline_for(unsigned slot,int mask,int m){assert((slot==0 && mask==8)||(slot==8&&mask==0));mode=m;return !(m==1 && fail_vertex);}
#define MC_TWO(s,m) pipeline_for(s,m,0)
#define MC_THREE(s,m,l) pipeline_for(s,m,l)
#define MC_SELECT(_1,_2,_3,NAME,...) NAME
#define mc_pipeline(...) MC_SELECT(__VA_ARGS__,MC_THREE,MC_TWO)(__VA_ARGS__)
static int commit_ok=1;
static int pass_commit(void){return commit_ok;}
static int vk_cmd(void){return 1;}
static void vkCmdBindPipeline(int cb,int point,int p){(void)cb;(void)point;(void)p;}
static void vkCmdSetViewport(int cb,int first,int n,const VkViewport *v){(void)cb;(void)first;(void)n;(void)v;}
static void vkCmdSetScissor(int cb,int first,int n,const VkRect2D *r){(void)cb;(void)first;(void)n;(void)r;}
static void vkCmdPushConstants(int cb,int pl,int stage,int off,int n,const void *p){(void)cb;(void)pl;(void)stage;(void)off;(void)n;(void)p;}
static void vkCmdSetStencilWriteMask(int cb,int faces,unsigned mask){assert(cb==1&&faces==3);write_mask=mask;}
static void vkCmdSetStencilReference(int cb,int faces,unsigned ref){assert(cb==1&&faces==3);reference=ref;}
static void vkCmdDraw(int cb,int n,unsigned inst,int first,int base){(void)cb;assert(n==3 && first==0 && base==0);instances=inst;draws++;}
'''
        cases = r'''
int main(void){
    S.ncol=1;S.cfmt[0]=1;
    VkRect2D r={{32,32}};P_ri.renderArea=r;
    p_clear_color c={.index=0,.mask=8};
    P_ri.layerCount=1;assert(clear_masked(&c,r));assert(mode==0 && instances==1 && draws==1);
    P_ri.layerCount=32;V.has_vertex_layer=1;V.has_gs=1;
    assert(clear_masked(&c,r));assert(mode==1 && instances==32 && draws==2);
    fail_vertex=1;assert(clear_masked(&c,r));assert(mode==2 && instances==32 && draws==3);
    V.has_vertex_layer=0;assert(clear_masked(&c,r));assert(mode==2 && instances==32 && draws==4);
    V.has_gs=0;assert(!clear_masked(&c,r));assert(draws==4);
    V.has_vertex_layer=1;assert(!clear_masked(&c,r));assert(draws==4);
    P_ri.layerCount=0;assert(clear_masked(&c,r));assert(mode==0 && instances==1 && draws==5);
    commit_ok=0;assert(!clear_masked(&c,r));assert(draws==5);
    commit_ok=1;P_ri.layerCount=1;S.bound_pipe=9;g_bc_stale=0;
    assert(clear_stencil_masked(0xa5,0xf0,r)&&mode==0&&instances==1&&draws==6&&write_mask==0xf0&&reference==0xa5&&!S.bound_pipe&&g_bc_stale);
    P_ri.layerCount=32;V.has_vertex_layer=V.has_gs=1;fail_vertex=0;
    assert(clear_stencil_masked(0x12,0x0f,r)&&mode==1&&instances==32&&draws==7&&write_mask==15&&reference==18);
    fail_vertex=1;assert(clear_stencil_masked(1,1,r)&&mode==2&&instances==32&&draws==8);
    V.has_vertex_layer=0;assert(clear_stencil_masked(2,2,r)&&mode==2&&draws==9);
    V.has_gs=0;assert(!clear_stencil_masked(3,3,r)&&draws==9);
    P_ri.layerCount=1;commit_ok=0;S.bound_pipe=9;g_bc_stale=0;
    assert(!clear_stencil_masked(3,3,r)&&draws==9&&S.bound_pipe==9&&!g_bc_stale);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+fn+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-variable',
                            '-fsanitize=undefined','-I',str(ROOT/'nxnative/dm/gfx/nvn'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
