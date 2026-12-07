"""Depthscale descriptor sets follow submission ownership and reuse immutable bindings."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class DepthDescriptorLifetime(unittest.TestCase):
    def test_submission_epochs_and_replacement(self):
        src=(A/'gfx_vk_exec.c').read_text()
        a=src.index('static int dsc_set_ready(')
        fn=src[a:src.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
typedef unsigned VkDescriptorSet,VkBuffer,VkDescriptorSetLayout;
typedef uint64_t VkDeviceSize;
#define VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET 2
#define VK_DESCRIPTOR_TYPE_STORAGE_BUFFER 7
static struct {unsigned dev;} V;
static struct {VkDescriptorSetLayout dl;VkBuffer b[2];VkDeviceSize n[2];VkDescriptorSet set;uint64_t set_epoch;} g_dsc={.dl=1,.b={3,4},.n={4096,4096}};
static uint64_t g_set_epoch=1;
static unsigned allocs,writes,live_sets;
typedef struct {VkBuffer b;VkDeviceSize off,range;} VkDescriptorBufferInfo;
typedef struct {unsigned sType;void *next;VkDescriptorSet set;unsigned binding,element,count,type;void *image;const VkDescriptorBufferInfo *buffer;void *view;} VkWriteDescriptorSet;
static VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout l){assert(l==1);live_sets++;return ++allocs;}
static void vkUpdateDescriptorSets(unsigned dev,unsigned n,const VkWriteDescriptorSet *w,unsigned copies,void *p){
    (void)dev;assert(n==2&&!copies&&!p);
    assert(w[0].buffer->b==g_dsc.b[0]&&w[1].buffer->b==g_dsc.b[1]);
    assert(w[0].buffer->range==1024&&w[1].buffer->range==1024);writes++;
}
'''+fn+r'''
int main(void){
    assert(dsc_set_ready(1024));VkDescriptorSet first=g_dsc.set;
    assert(dsc_set_ready(1024)&&g_dsc.set==first&&writes==1);
    g_set_epoch++;live_sets=0;
    assert(dsc_set_ready(1024)&&g_dsc.set!=first&&writes==2);
    VkDescriptorSet next=g_dsc.set;g_dsc.b[0]=9;g_dsc.set=0;
    assert(dsc_set_ready(1024)&&g_dsc.set!=next&&writes==3);
    assert(dsc_set_ready(1024)&&writes==3);
    for(unsigned i=0;i<200;i++){
        g_set_epoch++;live_sets=0;assert(dsc_set_ready(1024));assert(live_sets==1);
        assert(dsc_set_ready(1024)&&live_sets==1);
    }
    printf("%u descriptor writes across 202 epochs; same-epoch reuse PASS\n",writes);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_allocation_precedes_both_planes(self):
        src=(A/'gfx_vk_exec.c').read_text()
        a=src.index('static int depth_scale(')
        fn=src[a:src.index('\n}',a)]
        loop=fn.index('for (int a = 0; a < 2; a++)')
        self.assertEqual(fn.count('dsc_buf('),2)
        self.assertLess(fn.rindex('dsc_buf('),loop)
        self.assertLess(fn.index('dsc_set_ready('),loop)
        self.assertNotIn('g_dsc.dp',src)
        self.assertIn('vk_dsl_register(g_dsc.dl,lb,2)',src)
