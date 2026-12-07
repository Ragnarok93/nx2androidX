"""Compatible graph replacement must keep partial fence completion evidence."""
from pathlib import Path
import subprocess
import tempfile
import unittest

A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class FgRebuildPartialRetirement(unittest.TestCase):
    def test_early_ready_slot_not_polled_again(self):
        src=(A/'dm_framegen.c').read_text()
        start=src.index('        for (unsigned i = 0; F.chain && i < NFG; ++i)')
        body=src[start:src.index('        lsfg_chain_free(F.chain);',start)]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define NFG 3
#define VK_SUCCESS 0
#define VK_TIMEOUT 2
typedef unsigned VkFence;
typedef int VkResult;
static struct {int chain,rebuild_ready;double rebuild_ready_at;struct {int pending;VkFence fence;}fr[NFG];} F;
static struct {int dev;} V;
static struct {int vkWaitForFences;} vk;
static int g_retirement_failed;
static unsigned ready,polls,releases;
static double mono_s(void){return 1.;}
static VkResult vk_wait_one_fence(int proc,int dev,VkFence f,int required){(void)proc;(void)dev;assert(!required);polls++;return ready&(1u<<f)?VK_SUCCESS:VK_TIMEOUT;}
static void vk_fg_fence_retired(VkFence f){assert(ready&(1u<<f));releases++;}
#define atomic_store(p,v) (*(p)=(v))
#define unavailable(...) ((void)0)
#define VRED(...) ((void)0)
static int rebuild(void) {
'''+body+r'''
 F.chain=F.rebuild_ready;F.rebuild_ready=0;return 1;
}
int main(void){
 (void)vk_fg_fence_retired;
 F.chain=1;F.rebuild_ready=2;F.rebuild_ready_at=1.;F.fr[0].pending=F.fr[1].pending=1;F.fr[0].fence=1;F.fr[1].fence=2;
 ready=1u<<1;assert(rebuild()==-1&&F.chain==1&&F.rebuild_ready==2);assert(polls==2&&releases==1&&!F.fr[0].pending&&F.fr[1].pending);
 assert(rebuild()==-1&&polls==3&&releases==1);ready|=1u<<2;assert(rebuild()==1&&polls==4&&releases==2&&!F.fr[1].pending&&F.chain==2&&!F.rebuild_ready&&!g_retirement_failed);
 puts("compatible rebuild partial retirement PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
