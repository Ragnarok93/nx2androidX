"""Descriptor pools retire off the producer, with the existing synchronous fallback."""
from pathlib import Path
import subprocess,tempfile,unittest
CORE=Path(__file__).resolve().parents[1]/'nxnative/dm/android/gfx_vk_core.c'
class DescriptorRetirement(unittest.TestCase):
    def test_used_prefix_and_failed_reset(self):
        s=CORE.read_text()
        def extract(name):
            i=s.index('static int '+name+'(')
            return s[i:s.index('\n}',i)+2]
        code=r'''
#include <assert.h>
#include <stdint.h>
typedef int VkResult;
enum {VK_SUCCESS=0,VK_ERROR_DEVICE_LOST=-4};
typedef struct {uint64_t fence;int ndp,dp_counted,dp_cur;unsigned dp[4];} vksub_t;
typedef struct {uint64_t fence;int rslot;} cpend;
static struct {int dev;} V={1};
static vksub_t g_slot[1];static int g_prereset=1;
static int calls,failed,fail_pool;static unsigned seen;
static VkResult vkResetDescriptorPool(int dev,unsigned p,unsigned flags){assert(dev==1&&p&&p<=4&&!flags);calls++;seen|=1u<<p;return (int)p==fail_pool?VK_ERROR_DEVICE_LOST:VK_SUCCESS;}
static void replay_fail(const char *s,VkResult r){assert(s&&r!=VK_SUCCESS);failed++;}
'''+extract('slot_reset_descriptors')+'\n'+extract('completion_reset_descriptors')+r'''
int main(void){
    vksub_t *s=g_slot;*s=(vksub_t){.fence=5,.ndp=4,.dp_counted=1,.dp_cur=1,.dp={1,2,3,4}};cpend c={5,0};
    assert(completion_reset_descriptors(&c));assert(calls==2&&seen==6&&s->dp_counted==-1&&!s->dp_cur);
    assert(slot_reset_descriptors(s)&&calls==2);
    s->dp_counted=0;s->dp_cur=0;c.fence=4;
    assert(completion_reset_descriptors(&c)&&calls==2);
    c.fence=5;g_prereset=0;
    assert(completion_reset_descriptors(&c)&&calls==2);
    assert(slot_reset_descriptors(s)&&calls==3);
    g_prereset=1;s->dp_counted=2;s->dp_cur=2;fail_pool=2;
    assert(!completion_reset_descriptors(&c)&&failed==1&&calls==5&&s->dp_counted==2&&s->dp_cur==2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        retire=s.split('static void *completion_retire_main(void *a) {',1)[1].split('static void completion_start(',1)[0]
        self.assertLess(retire.index('if (!completion_reset_commands(c)) break;'),retire.index('if (!completion_reset_descriptors(c)) break;'))
        self.assertLess(retire.index('if (!completion_reset_descriptors(c)) break;'),retire.index('g_rh=c->next'))
        recycle=s.split('static int slot_recycle(',1)[1].split('static vksub_t *cur',1)[0]
        self.assertLess(recycle.index('slot_requires_retirement(s)'),recycle.index('slot_reset_descriptors(s)'))
