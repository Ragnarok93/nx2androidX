"""Stencil-only backing must support the same usages as allocated images."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]

class StencilBacking(unittest.TestCase):
    def test_negotiate_native_and_combined_backings(self):
        s=(ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        def extract(name):
            a=s.index('static VkFormat '+name+'(')
            return s[a:s.index('\n}',a)+2]+'\n'
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef unsigned VkFormat,VkImageUsageFlags,VkFormatFeatureFlags;
typedef struct {unsigned optimalTilingFeatures;} VkFormatProperties;
typedef struct {unsigned unused;} VkImageFormatProperties;
enum {VK_FORMAT_UNDEFINED, VK_FORMAT_S8_UINT,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT,VK_FORMAT_X8_D24_UNORM_PACK32,VK_FORMAT_D32_SFLOAT};
enum {VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT=1,VK_IMAGE_USAGE_SAMPLED_BIT=2,VK_IMAGE_USAGE_TRANSFER_SRC_BIT=4,VK_IMAGE_USAGE_TRANSFER_DST_BIT=8};
enum {VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT=1,VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT=2,VK_FORMAT_FEATURE_TRANSFER_SRC_BIT=4,VK_FORMAT_FEATURE_TRANSFER_DST_BIT=8};
enum {VK_IMAGE_TYPE_2D=2,VK_IMAGE_TILING_OPTIMAL=0,VK_SUCCESS=0};
static struct {int pd;} V={42};
static unsigned features[6],allowed[6],queries[6];
static void vkGetPhysicalDeviceFormatProperties(int pd,VkFormat f,VkFormatProperties *p){assert(pd==42&&f>0&&f<6);p->optimalTilingFeatures=features[f];}
static int vkGetPhysicalDeviceImageFormatProperties(int pd,VkFormat f,int type,int tiling,VkImageUsageFlags usage,unsigned flags,VkImageFormatProperties *p){assert(pd==42&&f>0&&f<6&&type==2&&tiling==0&&usage==15&&!flags&&p);queries[f]++;return allowed[f]?0:-1;}
'''+extract('vk_depth_attachment_format')+extract('vk_d24s8_attachment_format')+extract('vk_d24_attachment_format')+extract('vk_s8_attachment_format')+r'''
int main(void) {
    features[1]=1; features[2]=0; features[3]=15; allowed[3]=1;
    assert(vk_s8_attachment_format()==VK_FORMAT_D32_SFLOAT_S8_UINT);
    assert(!queries[1]&&!queries[2]&&queries[3]==1);
    features[1]=15;allowed[1]=1;assert(vk_s8_attachment_format()==VK_FORMAT_S8_UINT);
    allowed[1]=0;features[2]=15;allowed[2]=1;assert(vk_s8_attachment_format()==VK_FORMAT_D24_UNORM_S8_UINT);
    allowed[2]=0;assert(vk_s8_attachment_format()==VK_FORMAT_D32_SFLOAT_S8_UINT);
    allowed[3]=0;assert(vk_s8_attachment_format()==VK_FORMAT_UNDEFINED);
    assert(vk_d24s8_attachment_format()==VK_FORMAT_UNDEFINED);
    features[4]=1;features[5]=15;allowed[4]=allowed[5]=1;
    assert(vk_d24_attachment_format()==VK_FORMAT_D32_SFLOAT&&!queries[4]);
    features[4]=15;assert(vk_d24_attachment_format()==VK_FORMAT_X8_D24_UNORM_PACK32);
    allowed[4]=0;assert(vk_d24_attachment_format()==VK_FORMAT_D32_SFLOAT);
    allowed[5]=0;assert(vk_d24_attachment_format()==VK_FORMAT_UNDEFINED);
    puts("S8 and D24 preference, sampled/transfer requirements, refusal and fallback PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        self.assertIn('o->vk = vk_s8_attachment_format();',s)
        self.assertIn('o->vk=vk_d24_attachment_format();',s)
