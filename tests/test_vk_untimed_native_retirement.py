"""Untimed native presentation leases retire from exact nonblocking fence evidence."""
from pathlib import Path
import subprocess
import tempfile
import unittest

A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class UntimedNativeRetirement(unittest.TestCase):
    def test_collection_independent_of_timestamps(self):
        src=(A/'gfx_vk_present.c').read_text()
        start=src.index('static void present_cost_collect(void) {')
        fn=src[start:src.index('\n}',start)+2]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#define VK_SUCCESS 0
#define VK_TRUE 1
#define DM_PRESENT_GPU_SLOTS 3
#define VK_NATIVE_PRESENT_CONSUMERS 11
typedef unsigned VkFence;
static struct {unsigned dev;} V;
static VkFence g_pfence[]={1,2,3};
static unsigned g_present_fence_ready,ready,polls,reads,releases;
static int g_pres_cost_queries=1;
static struct {uint64_t slot_ticket[3];} g_pres_cost={{100,0,0}};
static struct {struct {VkFence fence;} slots[VK_NATIVE_PRESENT_CONSUMERS];} g_native_consumers;
static int vkWaitForFences(unsigned dev,unsigned n,const VkFence *f,unsigned all,uint64_t timeout){(void)dev;assert(n==1&&all==VK_TRUE&&!timeout&&*f);polls++;return ready&(1u<<*f)?0:1;}
static void vk_native_present_retire(void *p,VkFence fence){assert(p==&g_native_consumers);for(unsigned i=0;i<VK_NATIVE_PRESENT_CONSUMERS;i++)if(g_native_consumers.slots[i].fence==fence){g_native_consumers.slots[i].fence=0;releases++;return;}}
static void present_cost_retire(unsigned slot){reads++;g_pres_cost.slot_ticket[slot]=0;}
'''+fn+r'''
int main(void){
 g_native_consumers.slots[0].fence=1;g_native_consumers.slots[1].fence=2;g_native_consumers.slots[2].fence=4;
 ready=(1u<<1)|(1u<<2)|(1u<<4);present_cost_collect();
 assert(polls==2&&reads==1&&releases==2&&g_native_consumers.slots[2].fence==4);
 assert(g_present_fence_ready==3);present_cost_collect();assert(polls==2&&releases==2);
 g_pres_cost_queries=0;g_native_consumers.slots[0].fence=1;g_native_consumers.slots[1].fence=3;
 present_cost_collect();assert(polls==3&&releases==3&&g_native_consumers.slots[1].fence==3);
 ready|=1u<<3;present_cost_collect();assert(polls==4&&releases==4&&g_present_fence_ready==7);
 present_cost_collect();assert(polls==4&&reads==1&&releases==4);puts("untimed native lease collection PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
