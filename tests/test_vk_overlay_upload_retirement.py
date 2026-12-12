"""Only the last atlas staging-buffer reader can prevent panel writes."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class OverlayUploadRetirement(unittest.TestCase):
    def test_production_retirement(self):
        s=(A/'gfx_vk_present.c').read_text()
        start=s.index('static VkResult present_wait_slot(')
        body=s[start:s.index('#ifdef __ANDROID__',start)]
        code=r'''
#include <stdint.h>
#include <assert.h>
typedef uintptr_t VkFence;
typedef int VkResult;
#define VK_TRUE 1
#define VK_SUCCESS 0
#define VK_TIMEOUT 2
static struct {int dev;} V;
static VkFence g_pfence[8]={1,2,3,4,5,6,7,8};
static unsigned calls,g_present_fence_ready;
static uint64_t waited_timeout;
static VkResult result;
static VkFence waited;
static uint64_t clock_ns;
static int retiring;
static uint64_t mono_ns(void){return clock_ns;}
static int window_retiring(void){return retiring;}
static VkResult vkWaitForFences(int d,uint32_t n,const VkFence *f,int all,uint64_t timeout) {
    (void)d;assert(n==1&&all==VK_TRUE);
    ++calls;clock_ns+=timeout;if(timeout)retiring=1;waited=*f;waited_timeout=timeout;return result;
}
'''+body+r'''
int main(void) {
    assert(overlay_upload_ready(0)&&!calls);
    g_overlay_upload_slot=3;
    overlay_upload_retire(4);
    assert(g_overlay_upload_slot==3);
    result=VK_TIMEOUT;
    assert(!overlay_upload_ready(0)&&calls==1&&waited==4&&!waited_timeout&&g_overlay_upload_slot==3);
    assert(!overlay_upload_ready(1)&&calls==2&&waited_timeout==20000000ull&&g_overlay_upload_slot==3);
    retiring=0;result=VK_SUCCESS;
    assert(overlay_upload_ready(0)&&calls==3&&!waited_timeout&&g_overlay_upload_slot==-1);
    assert(overlay_upload_ready(1)&&calls==3);
    g_overlay_upload_slot=7;overlay_upload_retire(7);
    assert(overlay_upload_ready(0)&&calls==3);
    // No previous atlas use: no device drain, not even a fence poll.
    assert(overlay_atlas_ready(0)&&calls==3);
    g_overlay_upload_slot=1;g_overlay_use_slot=5;
    overlay_upload_retire(1);
    assert(g_overlay_upload_slot==-1&&g_overlay_use_slot==5);
    result=VK_TIMEOUT;
    assert(!overlay_atlas_ready(0)&&calls==4&&waited==6&&!waited_timeout&&g_overlay_use_slot==5);
    assert(!overlay_atlas_ready(1)&&calls==5&&waited_timeout==20000000ull);
    retiring=0;result=VK_SUCCESS;g_overlay_upload_slot=2;
    assert(overlay_atlas_ready(0)&&calls==6&&g_overlay_use_slot==-1&&g_overlay_upload_slot==-1);
    g_overlay_upload_slot=3;g_overlay_use_slot=7;
    overlay_upload_retire(7);
    assert(overlay_atlas_ready(0)&&calls==6&&g_overlay_upload_slot==-1);
    // Known completion avoids another driver call, even when a later
    // overlay consumer independently asks about the same slot.
    g_present_fence_ready|=1u<<4;g_overlay_use_slot=4;
    result=VK_TIMEOUT;assert(overlay_atlas_ready(0)&&calls==6);
    g_overlay_upload_slot=4;assert(overlay_upload_ready(1)&&calls==6);
    g_present_fence_ready&=~(1u<<4);g_overlay_upload_slot=4;
    assert(!overlay_upload_ready(0)&&calls==7);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_staging_write_and_fence_reuse_order(self):
        s=(A/'gfx_vk_present.c').read_text()
        start=s.index('static int overlay_ready(')
        body=s[start:s.index('// ---- frame pacing',start)]
        self.assertLess(body.index('if (!overlay_upload_ready(redraw)) return 0;'),body.index('ov_panel(menu,scroll)'))
        self.assertLess(body.index('vkCmdCopyBufferToImage(cb, g_ov.up'),body.index('g_overlay_upload_slot=(int)k;'))
        self.assertLess(s.index('overlay_upload_retire(k);'),s.index('vkResetFences(V.dev,1,&g_pfence[k])'))
        self.assertNotIn('VkFence f[8];',body)
        self.assertIn('overlay_ready(cb, k, menu, period < 0)',s)
        self.assertLess(body.index('if (!overlay_atlas_ready(redraw)) return 0;'),body.index('vkDestroyImageView(V.dev, g_ov.view'))
        self.assertNotIn('present_wait_idle()',body)
        self.assertIn('g_overlay_use_slot=(int)k;',body)
        self.assertIn('if (overlay) {\n        g_overlay_use_slot=(int)k;',s)
