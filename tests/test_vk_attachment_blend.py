"""Use the effective attachment format for graphics blend decisions."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AttachmentBlend(unittest.TestCase):
    def test_blending_tracks_effective_view(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start = src.index('static int fragment_attachment_class(VkFormat fmt) {')
        classifier = src[start:src.index('\n}', start)+2]
        start = src.index('    for (int i = 0; i < S.ncol; i++) {',
                          src.index('    // attachments and blending\n'))
        loop = src[start:src.index('\n    }', start)+6]
        formats = sorted(set(re.findall(r'VK_FORMAT_[A-Z0-9_]+', classifier)))
        fixture = r'''#include <stdint.h>
#include <stddef.h>
#include <assert.h>
typedef enum {VK_FORMAT_UNDEFINED=0, VK_FORMAT_R8G8B8A8_UNORM, ''' + ', '.join(formats) + r'''} VkFormat;
'''
        fixture += r'''
static struct {int ncol; VkFormat cfmt[8]; void *sh[2];
    struct {uint32_t mask;} chmask; struct {uint32_t blend_en;} color;
    int rt_has_col[8]; struct {struct {int format;} d;} rt_col[8];
    struct {unsigned src_rgb,dst_rgb,src_a,dst_a,eq_rgb,eq_a;} blend[8];} S;
static struct {VkFormat cfmt[8]; uint32_t wmask[8],blend_en;
    struct {unsigned src,dst,srca,dsta,eq,eqa;} bl[8];} k;
static void run(uint32_t outputs) {
    k.blend_en=0;
'''
        cases = r'''
}
int main(void) {
    S.ncol=1; S.sh[1]=&S; S.chmask.mask=15; S.color.blend_en=1; S.rt_has_col[0]=1;
    S.blend[0].src_rgb=5; S.blend[0].dst_rgb=6;
    /* Normalized storage with integer attachment override: no blend. */
    S.rt_col[0].d.format=0; S.cfmt[0]=VK_FORMAT_R8G8B8A8_UINT;
    run(1); assert(k.blend_en==0 && k.wmask[0]==15);
    S.cfmt[0]=VK_FORMAT_R8G8B8A8_SINT; run(1); assert(k.blend_en==0);
    /* Integer storage with normalized attachment override: blend requested. */
    S.rt_col[0].d.format=1; S.cfmt[0]=VK_FORMAT_R8G8B8A8_UNORM;
    run(1); assert(k.blend_en==1 && k.bl[0].src==5 && k.bl[0].dst==6);
    S.rt_col[0].d.format=0; run(1); assert(k.blend_en==1);
    run(0); assert(k.blend_en==0 && k.wmask[0]==0);
    S.cfmt[0]=VK_FORMAT_UNDEFINED; run(1); assert(k.blend_en==0 && k.wmask[0]==0);
    // MIN/MAX ignore factors, including secondary-source factors. Other
    // equations must retain their exact factors, independently for RGB/alpha.
    S.cfmt[0]=VK_FORMAT_R8G8B8A8_UNORM; S.color.blend_en=1;
    S.blend[0].src_rgb=0x10; S.blend[0].dst_rgb=0x11;
    S.blend[0].src_a=0x12; S.blend[0].dst_a=0x13;
    for(unsigned rgb=1;rgb<=5;rgb++) for(unsigned alpha=1;alpha<=5;alpha++){
        S.blend[0].eq_rgb=rgb; S.blend[0].eq_a=alpha; run(1);
        assert(k.blend_en==1 && k.wmask[0]==15 && k.bl[0].eq==rgb && k.bl[0].eqa==alpha);
        assert(k.bl[0].src==(rgb>=4?2:0x10) && k.bl[0].dst==(rgb>=4?2:0x11));
        assert(k.bl[0].srca==(alpha>=4?2:0x12) && k.bl[0].dsta==(alpha>=4?2:0x13));
    }
    S.cfmt[0]=VK_FORMAT_R8G8B8A8_UNORM; S.color.blend_en=0;
    run(1); assert(k.blend_en==0 && k.wmask[0]==15);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)/'test.c'
            # The classifier must be declared before the actual pipeline loop.
            split = fixture.index('static void run(')
            p.write_text(fixture[:split]+classifier+'\n'+fixture[split:]+loop+cases)
            exe = p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function',
                            '-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
