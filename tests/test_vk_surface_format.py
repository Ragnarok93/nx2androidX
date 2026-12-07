"""Surface format negotiation must use an advertised SDR pair."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class SurfaceFormat(unittest.TestCase):
    def test_advertised_sdr_pair(self):
        code=r'''
#include <stdint.h>
#include <assert.h>
typedef unsigned VkFormat;
enum {VK_FORMAT_UNDEFINED=0,VK_FORMAT_R8G8B8A8_UNORM=37,VK_FORMAT_R8G8B8A8_SRGB=43,VK_FORMAT_B8G8R8A8_UNORM=44,VK_COLOR_SPACE_SRGB_NONLINEAR_KHR=0,HDR=1000104008};
typedef struct {VkFormat format;unsigned colorSpace;} VkSurfaceFormatKHR;
#include "gfx_vk_surface_format.h"
int main(void){
    VkFormat f=99;
    VkSurfaceFormatKHR mixed[]={{43,HDR},{44,0},{37,0}};
    assert(dm_present_sdr_format(mixed,3,43,&f)&&f==37);
    assert(dm_present_sdr_format(mixed,3,44,&f)&&f==44);
    VkSurfaceFormatKHR none[]={{43,HDR},{37,HDR}};f=99;
    assert(!dm_present_sdr_format(none,2,43,&f)&&f==99);
    VkSurfaceFormatKHR any[]={{0,0}};
    assert(dm_present_sdr_format(any,1,43,&f)&&f==43);
    assert(!dm_present_sdr_format(any,0,43,&f));
    assert(!dm_present_sdr_format(any,1,0,&f));
    assert(!dm_present_sdr_format(0,1,43,&f));
    any[0].colorSpace=HDR;assert(!dm_present_sdr_format(any,1,43,&f));
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        s=(A/'gfx_vk_present.c').read_text().split('static int swap_make(void) {',1)[1].split('static void barrier(',1)[0]
        self.assertLess(s.index('dm_present_sdr_format('),s.index('vkCreateSwapchainKHR('))
        self.assertIn('if (r==VK_ERROR_DEVICE_LOST) present_fence_failure("presentation surface setup",r);',s)
