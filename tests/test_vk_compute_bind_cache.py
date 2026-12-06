"""Keep compute binding state exact across compatible dispatches and invalidations."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class ComputeBindCache(unittest.TestCase):
    def test_actual_binding_cache(self):
        source=(A/"gfx_vk_exec.c").read_text()
        a=source.rindex("static struct {",0,source.index("} g_compute_bind;"))
        b=source.index("static void dispatch(const p_dispatch *d) {",a)
        code=r'''
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
typedef uint64_t VkCommandBuffer,VkPipeline,VkPipelineLayout,VkDescriptorSet;
#define VK_PIPELINE_BIND_POINT_COMPUTE 1
static unsigned pipelines,descriptors;
static uint64_t g_cmd_gen=1,g_set_epoch=1;
static int g_x_nobc;
static VkPipeline actual_p;
static VkPipelineLayout actual_l;
static VkDescriptorSet actual_s;
static uint32_t actual_n,actual_offsets[96];
static void vkCmdBindPipeline(VkCommandBuffer cb,int bp,VkPipeline p){assert(cb&&bp==1&&p);++pipelines;actual_p=p;}
static void vkCmdBindDescriptorSets(VkCommandBuffer cb,int bp,VkPipelineLayout l,uint32_t first,uint32_t count,const VkDescriptorSet *set,uint32_t n,const uint32_t *offsets){assert(cb&&bp==1&&l&&!first&&count==1&&*set&&n<=96);++descriptors;actual_l=l;actual_s=*set;actual_n=n;if(n)memcpy(actual_offsets,offsets,n*4);}
''' + source[a:b] + r'''
static void verify(VkCommandBuffer cb,VkPipeline p,VkPipelineLayout l,VkDescriptorSet s,uint32_t n,const uint32_t *offsets){compute_bind(cb,p,l,s,n,offsets);assert(actual_p==p&&actual_l==l&&actual_s==s&&actual_n==n&&(!n||!memcmp(actual_offsets,offsets,n*4)));}
int main(void){uint32_t d[96]={0};for(int i=0;i<10000;i++)verify(1,2,3,4,2,d);printf("10000 requests: %u pipeline binds, %u descriptor binds\n",pipelines,descriptors);fflush(stdout);assert(pipelines==1&&descriptors==1);d[1]=256;verify(1,2,3,4,2,d);assert(pipelines==1&&descriptors==2);verify(1,2,3,5,2,d);assert(pipelines==1&&descriptors==3);verify(1,2,6,5,2,d);assert(pipelines==1&&descriptors==4);verify(1,7,6,5,2,d);assert(pipelines==2&&descriptors==5);verify(1,7,6,5,1,d);assert(pipelines==2&&descriptors==6);++g_cmd_gen;verify(1,7,6,5,1,d);assert(pipelines==3&&descriptors==7);++g_set_epoch;verify(1,7,6,5,1,d);assert(pipelines==4&&descriptors==8);verify(2,7,6,5,1,d);assert(pipelines==5&&descriptors==9);compute_bind_invalidate();actual_p=999;actual_s=999;verify(2,7,6,5,1,d);assert(pipelines==6&&descriptors==10);g_x_nobc=1;verify(2,7,6,5,1,d);verify(2,7,6,5,1,d);assert(pipelines==8&&descriptors==12);g_x_nobc=0;uint32_t rng=42;for(unsigned i=0;i<100000;i++){rng=rng*1664525u+1013904223u;if((rng&127)==0){compute_bind_invalidate();actual_p=999;actual_s=999;}if((rng&63)==0)++g_cmd_gen;d[0]=(rng>>8)&3;d[1]=(rng>>12)&3;verify(1+(rng>>16)%2,1+(rng>>18)%4,1+(rng>>20)%3,1+(rng>>24)%5,(rng>>28)%3,d);}puts("100000 mixed transitions PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_replay_invalidation_wiring(self):
        source=(A/"gfx_vk_exec.c").read_text()
        dispatch=source.split("static void dispatch(const p_dispatch *d) {",1)[1].split("\n}",1)[0]
        self.assertLess(dispatch.index("compute_bind(cb, p, layout, set"),dispatch.index("vkCmdDispatchIndirect"))
        depth=source.split("static int depth_scale(",1)[1].split("\n}",1)[0]
        self.assertLess(depth.index("compute_bind_invalidate();"),depth.index("vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dsc.p)"))
