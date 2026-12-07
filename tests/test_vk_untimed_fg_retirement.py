"""FG leases retire without timestamps, even if source admission returns early."""
from pathlib import Path
import subprocess
import tempfile
import unittest

A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class UntimedFgRetirement(unittest.TestCase):
    def test_completed_untimed_slots(self):
        src=(A/'dm_framegen.c').read_text()
        start=src.find('static void fg_collect_untimed(void) {')
        fn=src[start:src.index('\n}',start)+2] if start>=0 else ''
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define NFG 3
#define VK_TRUE 1
#define VK_SUCCESS 0
typedef unsigned VkFence;
typedef struct {VkFence fence;int pending;} fg_slot;
static struct {int timing_queries;fg_slot fr[NFG];} F;
static struct {int dev;} V;
static unsigned ready,polls,retired;
static int wait_fence(int dev,unsigned n,const VkFence *f,int all,uint64_t timeout){(void)dev;assert(n==1&&all&&!timeout&&*f);++polls;return !(ready&(1u<<*f));}
static struct {int (*vkWaitForFences)(int,unsigned,const VkFence *,int,uint64_t);} vk={wait_fence};
static void vk_fg_fence_retired(VkFence fence){assert(ready&(1u<<fence));retired|=1u<<fence;}
'''+(fn or 'static void fg_collect_untimed(void) {(void)vk;(void)V;(void)vk_fg_fence_retired;}')+r'''
int main(void){
 F.fr[0]=(fg_slot){1,1};F.fr[1]=(fg_slot){2,1};F.fr[2]=(fg_slot){3,0};ready=(1u<<1)|(1u<<3);
 fg_collect_untimed();assert(polls==2&&retired==(1u<<1)&&!F.fr[0].pending&&F.fr[1].pending);
 ready|=1u<<2;fg_collect_untimed();assert(polls==3&&retired==6&&!F.fr[1].pending);fg_collect_untimed();assert(polls==3);
 F.timing_queries=1;F.fr[2].pending=1;fg_collect_untimed();assert(polls==3&&F.fr[2].pending);
 puts("untimed FG lease retirement PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        body=src.rsplit('int dm_fg_frame(vkimg_t *im, const int *crop, int flip_y, unsigned encoding, unsigned source_reset,',1)[1]
        self.assertLess(body.index('fg_collect_untimed();'),body.index('if(F.requested_flow!=flow)'))
        self.assertLess(body.index('fg_collect_untimed();'),body.index('if (!im || !im->img'))
