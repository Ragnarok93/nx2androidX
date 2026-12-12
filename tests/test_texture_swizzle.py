"""NVN view selectors override texture selectors, retaining format channel mapping."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class TextureSwizzle(unittest.TestCase):
    def test_view_override_format_mapping_and_attachment_identity(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        helper=source[source.index('static VkComponentSwizzle swz_comp'):source.index('__thread VkFormat vk_view_fmt')]
        code=r'''
#include <vulkan/vulkan_core.h>
#include <stdint.h>
#include <assert.h>
#include <stddef.h>
typedef struct {int set_swz;uint16_t swz;} tex_t;
typedef struct {int set_swizzle;uint8_t swz[4];} view_t;
#include "gfx_vk_view_usage.h"
''' + helper + r'''
static unsigned channel(VkComponentSwizzle sw,unsigned self) {
    const unsigned pixel[]={0,0,255,128,7,255,64};
    return sw==VK_COMPONENT_SWIZZLE_IDENTITY?pixel[self]:pixel[sw];
}
int main(void) {
    VkComponentMapping format={0},out;
    // The parent replicates red. A view selecting green must still read the
    // original green channel, not the parent's replicated red (128 vs 7).
    tex_t t={.set_swz=1,.swz=2|(2<<3)|(2<<6)|(2<<9)};
    view_t v={.set_swizzle=1,.swz={3,3,3,5}};
    out=sample_swizzle(&format,&t,&v,0);
    assert(channel(out.r,VK_COMPONENT_SWIZZLE_R)==7);
    assert(channel(out.g,VK_COMPONENT_SWIZZLE_G)==7);
    assert(channel(out.a,VK_COMPONENT_SWIZZLE_A)==64);
    // An explicit identity view overrides a nonidentity parent too.
    v=(view_t){.set_swizzle=1,.swz={2,3,4,5}};
    out=sample_swizzle(&format,&t,&v,0);assert(out.g==VK_COMPONENT_SWIZZLE_G);
    // With no view selection, the parent's selection is retained.
    v.set_swizzle=0;out=sample_swizzle(&format,&t,&v,0);assert(out.g==VK_COMPONENT_SWIZZLE_R);
    // Format-level remaps/constants are applied once after choosing selectors.
    format=(VkComponentMapping){VK_COMPONENT_SWIZZLE_B,VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_ONE};
    v=(view_t){.set_swizzle=1,.swz={4,0,1,5}};
    out=sample_swizzle(&format,&t,&v,0);
    assert(out.r==VK_COMPONENT_SWIZZLE_R && out.g==VK_COMPONENT_SWIZZLE_ZERO && out.b==VK_COMPONENT_SWIZZLE_ONE && out.a==VK_COMPONENT_SWIZZLE_ONE);
    out=sample_swizzle(&format,&t,&v,1);assert(!out.r&&!out.g&&!out.b&&!out.a);
    t.set_swz=0;out=sample_swizzle(&format,&t,NULL,0);assert(out.r==format.r && out.a==format.a);
    format=(VkComponentMapping){0};
    out=sample_aspect_swizzle(&format,&t,NULL,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_STENCIL_BIT);
    assert(out.r==VK_COMPONENT_SWIZZLE_R&&out.g==VK_COMPONENT_SWIZZLE_R&&
           out.b==VK_COMPONENT_SWIZZLE_R&&out.a==VK_COMPONENT_SWIZZLE_R);
    for(unsigned k=0;k<1296;k++){
        unsigned n=k;t.set_swz=1;t.swz=0;v.set_swizzle=1;
        for(unsigned j=0;j<4;j++){v.swz[j]=n%6;n/=6;t.swz|=(uint16_t)(v.swz[j]<<(3*j));}
        VkComponentMapping a=sample_aspect_swizzle(&format,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_STENCIL_BIT);
        VkComponentMapping b=sample_aspect_swizzle(&format,&t,NULL,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_STENCIL_BIT);
        VkComponentSwizzle x[]={a.r,a.g,a.b,a.a},y[]={b.r,b.g,b.b,b.a};
        for(unsigned j=0;j<4;j++){
            VkComponentSwizzle e=v.swz[j]==0?VK_COMPONENT_SWIZZLE_ZERO:v.swz[j]==1?VK_COMPONENT_SWIZZLE_ONE:VK_COMPONENT_SWIZZLE_R;
            assert(x[j]==e&&y[j]==e);
        }
    }
    // Explicit view override still takes precedence over a different parent.
    t.swz=0;v=(view_t){.set_swizzle=1,.swz={4,0,5,1}};
    out=sample_aspect_swizzle(&format,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_STENCIL_BIT);
    assert(out.r==VK_COMPONENT_SWIZZLE_R&&out.g==VK_COMPONENT_SWIZZLE_ZERO&&
           out.b==VK_COMPONENT_SWIZZLE_R&&out.a==VK_COMPONENT_SWIZZLE_ONE);
    for(int role=VK_VIEW_ATTACHMENT;role<=VK_VIEW_STORAGE;role++){
        out=sample_aspect_swizzle(&format,&t,&v,role,VK_IMAGE_ASPECT_STENCIL_BIT);
        assert(!out.r&&!out.g&&!out.b&&!out.a);
    }
    t.set_swz=0;v.set_swizzle=0;
    out=sample_aspect_swizzle(&format,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(!out.r&&!out.g&&!out.b&&!out.a);
    // BOTW's D16 shadow-array descriptors explicitly request R,0,0,1.
    // The native depth mapping is equivalent and avoids undefined ONE.
    t=(tex_t){.set_swz=1,.swz=2|(1<<9)};
    v=(view_t){.set_swizzle=1,.swz={2,0,0,1}};
    out=sample_aspect_swizzle(&format,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(!out.r&&!out.g&&!out.b&&!out.a);
    out=sample_aspect_swizzle(&format,&t,NULL,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(!out.r&&!out.g&&!out.b&&!out.a);
    out=sample_aspect_swizzle(&format,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_COLOR_BIT);
    assert(out.r==VK_COMPONENT_SWIZZLE_R&&out.g==VK_COMPONENT_SWIZZLE_ZERO&&out.b==VK_COMPONENT_SWIZZLE_ZERO&&out.a==VK_COMPONENT_SWIZZLE_ONE);
    v=(view_t){.set_swizzle=1,.swz={2,2,2,2}};
    out=sample_aspect_swizzle(&format,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(out.r==VK_COMPONENT_SWIZZLE_R&&out.g==VK_COMPONENT_SWIZZLE_R&&out.b==VK_COMPONENT_SWIZZLE_R&&out.a==VK_COMPONENT_SWIZZLE_R);
    v=(view_t){.set_swizzle=1,.swz={2,3,4,5}};
    out=sample_aspect_swizzle(&format,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(!out.r&&!out.g&&!out.b&&!out.a);
    v=(view_t){.set_swizzle=1,.swz={2,0,0,0}};
    out=sample_aspect_swizzle(&format,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_DEPTH_BIT);
    assert(out.a==VK_COMPONENT_SWIZZLE_ZERO);
    out=sample_aspect_swizzle(&format,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_STENCIL_BIT);
    assert(out.r==VK_COMPONENT_SWIZZLE_R&&out.g==VK_COMPONENT_SWIZZLE_ZERO&&out.b==VK_COMPONENT_SWIZZLE_ZERO&&out.a==VK_COMPONENT_SWIZZLE_ZERO);
}
'''
        with tempfile.TemporaryDirectory() as folder:
            src=Path(folder)/'test.c';src.write_text(code);exe=Path(folder)/'test'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(ROOT/'nxnative/dm/android'),'-I',str(ROOT/'nxnative/dm/third_party/vulkan-headers/include'),str(src),'-o',str(exe)],check=True)
            result=subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
