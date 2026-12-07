"""Fault-inject WSI capability and acquire failures without a native window."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class WsiResult(unittest.TestCase):
    def test_failed_orientation_query_does_not_use_capabilities(self):
        s=(A/'gfx_vk_present.c').read_text()
        i=s.index('        VkSurfaceCapabilitiesKHR c;',s.index('else if (r == VK_SUBOPTIMAL_KHR && g_pre'))
        body=s[i:s.index('\n    }',i)]
        code=r'''
#include <assert.h>
typedef int VkResult;
enum { VK_SUCCESS=0,VK_ERROR_DEVICE_LOST=-4,VK_ERROR_SURFACE_LOST_KHR=-1000000000,VK_ERROR_OUT_OF_DATE_KHR=-1000001004,VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR=2,VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR=8};
typedef unsigned VkSurfaceTransformFlagBitsKHR;
typedef struct {unsigned currentTransform;} VkSurfaceCapabilitiesKHR;
static struct {int pd;} V;
static int g_surf,g_pre=2,query_result,turn,queries,failed,destroyed;
static VkResult vkGetPhysicalDeviceSurfaceCapabilitiesKHR(int pd,int surf,VkSurfaceCapabilitiesKHR *c){(void)pd;(void)surf;queries++;c->currentTransform=turn;return query_result;}
static void swap_destroy(void){destroyed++;}
static void present_fence_failure(const char *s,VkResult r){assert(s&&r==VK_ERROR_DEVICE_LOST);failed++;}
static void check(void){
'''+body+r'''
}
int main(void){query_result=-1;turn=8;check();assert(!destroyed&&!failed);query_result=VK_SUCCESS;check();assert(destroyed==1);turn=2;check();assert(destroyed==1);query_result=VK_ERROR_SURFACE_LOST_KHR;check();assert(destroyed==2);query_result=VK_ERROR_DEVICE_LOST;check();assert(failed==1&&destroyed==2&&queries==5);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_device_loss_latched_before_acquire_resources_used(self):
        s=(A/'gfx_vk_present.c').read_text()
        i=s.index('uint32_t idx; VkResult r = vkAcquireNextImageKHR')
        e=s.index('VkImage tgt =',i)
        self.assertIn('present_fence_failure("presentation acquire",r);',s[i:e])
        self.assertIn('if (r == VK_ERROR_DEVICE_LOST) present_fence_failure("queue present",r);',s)
