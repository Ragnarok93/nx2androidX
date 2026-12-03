"""Role-specific Vulkan views cannot share incompatible usage or swizzles."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
ANDROID=ROOT/'nxnative/dm/android'
HEADERS=ROOT/'nxnative/dm/third_party/vulkan-headers/include'

class ViewUsageRoles(unittest.TestCase):
    def test_role_usage_intersects_image_and_format_support(self):
        code=r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include "gfx_vk_view_usage.h"
int main(void) {
    VkImageUsageFlags image=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_STORAGE_BIT|
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkFormatFeatureFlags feat=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|
        VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    assert(vk_view_usage(VK_VIEW_SAMPLE,image,feat)==VK_IMAGE_USAGE_SAMPLED_BIT);
    assert(vk_view_usage(VK_VIEW_STORAGE,image,feat)==VK_IMAGE_USAGE_STORAGE_BIT);
    assert(vk_view_usage(VK_VIEW_ATTACHMENT,image,feat)==VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    assert(!vk_view_usage(VK_VIEW_STORAGE,VK_IMAGE_USAGE_SAMPLED_BIT,feat));
    assert(!vk_view_usage(VK_VIEW_STORAGE,image,VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT));
    assert(!vk_view_usage(VK_VIEW_ATTACHMENT,image,VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT));
    assert(vk_view_usage(VK_VIEW_ATTACHMENT,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)==VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    assert(!vk_view_usage(99,image,feat));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(ANDROID),'-I',str(HEADERS),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_production_storage_binding_and_cache_role(self):
        tex=(ANDROID/'gfx_vk_tex.c').read_text()
        exe=(ANDROID/'gfx_vk_exec.c').read_text()
        self.assertIn('ii->imageView = storage ? vk_tex_storage_view(',exe)
        self.assertIn('if (role==VK_VIEW_STORAGE) swz=(VkComponentMapping){0};',tex)
        self.assertIn('v->attach == role',tex)
        self.assertIn('swz, aspect, role, head',tex)
        self.assertIn('uci.usage = vk_view_usage(role,im->usage,fp.optimalTilingFeatures);',tex)
        self.assertIn('return vk_tex_view_as(t,vw,dim,arrayed,VK_VIEW_STORAGE,img_out,vfmt);',tex)
