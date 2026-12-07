"""Test the BC4 backing policy against a deterministic Vulkan format query."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / "nxnative/dm"
CODE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include "gfx_vk_bc4_view_policy.h"
static int calls;
static VkResult original = VK_ERROR_FORMAT_NOT_SUPPORTED, plain = VK_SUCCESS;
static uint32_t limit = 4096, block_limit=4096;
static VKAPI_ATTR VkResult VKAPI_CALL query(VkPhysicalDevice pd, VkFormat f,
        VkImageType t, VkImageTiling til, VkImageUsageFlags usage,
        VkImageCreateFlags flags, VkImageFormatProperties *p) {
    (void)pd; (void)f; (void)t; (void)til;
    ++calls;
    *p = (VkImageFormatProperties){.maxExtent={limit,limit,limit},
        .maxMipLevels=16,.maxArrayLayers=256,.sampleCounts=VK_SAMPLE_COUNT_1_BIT};
    if (flags & VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT) {
        p->maxExtent=(VkExtent3D){block_limit,block_limit,block_limit};return original;
    }
    assert(!(flags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT));
    assert(!(usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    assert(flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    return plain;
}
int main(void) {
    assert(vk_bc4_carrier_requested("1", NULL));
    assert(vk_bc4_carrier_requested(NULL, "1"));
    assert(vk_bc4_carrier_requested("", "1"));
    assert(vk_bc4_carrier_requested("1", "0"));
    assert(!vk_bc4_carrier_requested("0", "1"));
    assert(!vk_bc4_carrier_requested("0false", "1"));
    assert(!vk_bc4_carrier_requested(NULL, "0"));
    assert(!vk_bc4_carrier_requested(NULL, ""));
    assert(!vk_bc4_carrier_requested(NULL, NULL));
    VkImageCreateInfo c = {.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags=VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT |
            VK_IMAGE_CREATE_EXTENDED_USAGE_BIT | VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
        .imageType=VK_IMAGE_TYPE_3D,.format=VK_FORMAT_BC4_UNORM_BLOCK,
        .extent={32,32,32},.mipLevels=6,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,
        .tiling=VK_IMAGE_TILING_OPTIMAL,.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkImageCreateInfo saved=c;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==1 && calls==2);
    assert(c.flags==VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    assert(c.usage==(saved.usage & ~(VkImageUsageFlags)VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    assert(c.extent.depth==32 && c.mipLevels==6);
    assert(vk_bc4_standin_mode(1,1)==2);
    assert(vk_bc4_standin_mode(0,1)==0);
    assert(vk_bc4_standin_mode(1,0)==1);
    assert(vk_bc4_standin_mode(2,1)==2);
    c=saved; calls=0; original=VK_SUCCESS;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==0 && calls==1 && c.flags==saved.flags);
    // Query success alone is not sufficient. Prefer a legal plain image
    // when the original combination's returned geometry is too small.
    c=saved;calls=0;block_limit=16;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==1&&calls==2);
    assert(c.flags==VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    c=saved;calls=0;limit=16;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==-1&&calls==2&&c.flags==saved.flags&&c.usage==saved.usage);
    block_limit=limit=4096;
    c=saved;c.mipLevels=17;calls=0;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==-1&&calls==2&&c.flags==saved.flags);
    c=saved;c.arrayLayers=257;calls=0;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==-1&&calls==2);
    c=saved;c.samples=VK_SAMPLE_COUNT_2_BIT;calls=0;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==-1&&calls==2);
    c=saved;calls=0;original=plain=VK_ERROR_FORMAT_NOT_SUPPORTED;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==-1 && calls==2 && c.flags==saved.flags);
    plain=VK_SUCCESS; limit=16; calls=0;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==-1 && calls==2 && c.flags==saved.flags);
    calls=0; original=VK_ERROR_OUT_OF_HOST_MEMORY;
    assert(vk_bc4_plain_image(&c,VK_NULL_HANDLE,query)==-1 && calls==1);
    return 0;
}
'''

@unittest.skipUnless(shutil.which("cc"), "host C compiler required")
class Bc4ViewPolicy(unittest.TestCase):
    def test_exact_format_query_and_driver_scope(self):
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp) / "case.c"
            exe = c.with_suffix("")
            c.write_text(CODE)
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(DM / "android"),
                            "-I", str(DM / "third_party/vulkan-headers/include"),
                            str(c), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
