"""Compare packaged color batches against independent per-region writes."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / "nxnative/dm"


class PackagedCopyBatch(unittest.TestCase):
    def test_copy_offsets_boundaries_and_staged_prefix(self):
        source = (DM / "android/gfx_vk_tex.c").read_text()
        start = source.index("enum { PKG_COPY_REGIONS")
        end = source.index("static void pkg_upload_(", start)
        upload_end = source.index("\nstatic int packaged_tex(", end)
        upload = source[end:upload_end]
        self.assertLess(upload.index("pkg_copy_add("), upload.index("\nfinish:"))
        self.assertLess(upload.index("pkg_copy_flush("), upload.index("vk_tex_note_content_write("))
        self.assertIn("if (f->dec && !blocks) {im->pkg_upload_pending=1;goto finish;}", upload)
        fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

enum { BUFFERS = 3, CAPACITY = 4096, SUBRESOURCES = 64, TEXELS = 64 };
static uint8_t storage[BUFFERS][CAPACITY];
static uint8_t actual[SUBRESOURCES][TEXELS], expected[SUBRESOURCES][TEXELS];
static unsigned calls, regions, cursor;
static VkBuffer buffers[SUBRESOURCES];

static void vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer buffer, VkImage image,
                                   VkImageLayout layout, uint32_t count,
                                   const VkBufferImageCopy *copies) {
    assert(cb == (VkCommandBuffer)1 && image == (VkImage)2);
    assert(layout == VK_IMAGE_LAYOUT_GENERAL && count > 0);
    calls++;
    regions += count;
    for (unsigned i = 0; i < count; i++) {
        const VkBufferImageCopy *r = &copies[i];
        unsigned k = r->imageSubresource.mipLevel * 8 + r->imageSubresource.baseArrayLayer;
        size_t bytes = r->imageExtent.width * r->imageExtent.height * r->imageExtent.depth;
        assert(k == cursor && buffer == buffers[cursor++]);
        assert(r->imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
        assert(r->imageSubresource.layerCount == 1 && !r->bufferRowLength && !r->bufferImageHeight);
        assert(!r->imageOffset.x && !r->imageOffset.y && !r->imageOffset.z);
        assert(bytes <= TEXELS && r->bufferOffset + bytes <= CAPACITY);
        memcpy(actual[k], storage[(uintptr_t)buffer - 1] + r->bufferOffset, bytes);
    }
}

""" + source[start:end] + r"""
static uint32_t state = 0x33499a8u;
static uint32_t random_word(void) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

static unsigned compare(unsigned count, unsigned group) {
    pkg_copy_batch batch = {0};
    memset(actual, 0xcc, sizeof actual);
    memset(expected, 0xcc, sizeof expected);
    calls = regions = cursor = 0;
    unsigned expected_calls = 0, pending = 0, previous = BUFFERS;
    for (unsigned k = 0; k < count; k++) {
        unsigned b = (k / group) % BUFFERS;
        unsigned width = 8 >> (k / 8 % 4);
        unsigned height = 1 + random_word() % 8;
        uint64_t offset = (uint64_t)k * TEXELS;
        buffers[k] = (VkBuffer)(uintptr_t)(b + 1);
        VkBufferImageCopy copy = {
            .bufferOffset = offset,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, k / 8, k % 8, 1},
            .imageExtent = {width, height, 1}
        };
        memcpy(expected[k], storage[b] + k * TEXELS, width * height);
        if (previous != b || pending == PKG_COPY_REGIONS) {
            expected_calls++;
            pending = 0;
        }
        previous = b;
        pending++;
        pkg_copy_add((VkCommandBuffer)1, (VkImage)2, &batch, buffers[k], copy);
    }
    // A short staged prefix models deswizzle refusing the next subresource.
    pkg_copy_flush((VkCommandBuffer)1, (VkImage)2, &batch);
    pkg_copy_flush((VkCommandBuffer)1, (VkImage)2, &batch);
    assert(!batch.count && calls == expected_calls && regions == count);
    assert(!memcmp(actual, expected, sizeof actual));
    return calls;
}

int main(void) {
    for (unsigned b = 0; b < BUFFERS; b++)
        for (unsigned i = 0; i < CAPACITY; i++)
            storage[b][i] = (uint8_t)random_word();
    for (unsigned i = 0; i < 4000; i++) {
        unsigned count = random_word() % (SUBRESOURCES + 1);
        compare(count, 1 + random_word() % SUBRESOURCES);
    }
    assert(compare(64, 64) == 4);
    assert(compare(64, 17) == 7);
    assert(compare(64, 1) == 64);
    puts("4000 byte-exact copy streams PASS; one-buffer 64-region case: 64 -> 4 commands");
}
"""
        with tempfile.TemporaryDirectory() as folder:
            src = Path(folder) / "copy.c"
            exe = src.with_suffix("")
            src.write_text(fixture)
            includes = DM / "third_party/vulkan-headers/include"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-O2", "-fsanitize=undefined", "-fno-sanitize-recover=all",
                            "-I", str(includes), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
