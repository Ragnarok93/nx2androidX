"""Do not record into a command pool after rejected-submission recovery fails."""
from pathlib import Path
import subprocess
import tempfile
import unittest

CORE=Path(__file__).resolve().parents[1]/'nxnative/dm/android/gfx_vk_core.c'

class RejectedPoolReset(unittest.TestCase):
    def test_failed_reset_does_not_restart_recording_or_advance_fence(self):
        s=CORE.read_text()
        start=s.index('            VkResult reset = vkResetCommandPool(')
        body=s[start:s.index('            VkCommandBufferBeginInfo bi',start)]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
typedef int VkResult;
enum { VK_SUCCESS=0, VK_ERROR_DEVICE_LOST=-4 };
static int reset_result,reset_calls,failure,unlocks,drops,begins,g_cur=1,g_sub_lock;
static uint64_t g_fence=7;
static struct {int dev;} V={1};
typedef struct {int pool;} vksub_t;
static VkResult vkResetCommandPool(int dev,int pool,int flags){assert(dev==1&&pool==2&&!flags);reset_calls++;return reset_result;}
static void replay_fail(const char *source,VkResult result){assert(source&&result);failure=result;}
static void vk_ubd_land_drop(void){drops++;}
static void pthread_mutex_unlock(int *lock){assert(lock==&g_sub_lock);unlocks++;}
static uint64_t recover(vksub_t *s){
'''+body+r'''
    begins++;return 0;
}
int main(void){
    vksub_t s={2};
    reset_result=VK_ERROR_DEVICE_LOST;
    assert(recover(&s)==8);
    assert(failure==reset_result&&g_cur==-1&&unlocks==1&&drops==1&&!begins&&reset_calls==1&&g_fence==7);
    reset_result=0;g_cur=1;
    assert(!recover(&s));
    assert(begins==1&&unlocks==1&&drops==1&&reset_calls==2&&g_cur==1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
