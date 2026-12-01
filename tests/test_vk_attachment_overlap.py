"""Overlapping bound subresources are distinguished from adjacent/disjoint ranges."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AttachmentOverlap(unittest.TestCase):
    def test_image_identity_aspect_mips_layers_and_overflow(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start = src.index('static int attachment_span_overlap(')
        end = src.index('\n}', src.index('static int attachment_views_overlap(', start))+2
        fixture = r'''#include <stdint.h>
#include <assert.h>
typedef uintptr_t VkImage;
typedef struct {uint32_t aspectMask,baseMipLevel,levelCount,baseArrayLayer,layerCount;} VkImageSubresourceRange;
'''
        cases = r'''
int main(void){
    VkImageSubresourceRange a={1,2,1,4,4}, b=a;
    assert(attachment_views_overlap(1,&a,1,&b));
    assert(!attachment_views_overlap(1,&a,2,&b));
    assert(!attachment_views_overlap(0,&a,0,&b));
    b.baseArrayLayer=7; assert(attachment_views_overlap(1,&a,1,&b));
    b.baseArrayLayer=8; assert(!attachment_views_overlap(1,&a,1,&b));
    b=a;b.baseMipLevel=3;assert(!attachment_views_overlap(1,&a,1,&b));
    b=a;b.aspectMask=2;assert(!attachment_views_overlap(1,&a,1,&b));
    b=a;b.layerCount=0;assert(!attachment_views_overlap(1,&a,1,&b));
    b=a;b.levelCount=0;assert(!attachment_views_overlap(1,&a,1,&b));
    a.baseArrayLayer=UINT32_MAX-2;a.layerCount=4;b=a;b.baseArrayLayer=UINT32_MAX;
    assert(attachment_views_overlap(1,&a,1,&b));
    b.baseArrayLayer=0;assert(!attachment_views_overlap(1,&a,1,&b));
    assert(attachment_views_overlap(1,&a,1,&a));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
