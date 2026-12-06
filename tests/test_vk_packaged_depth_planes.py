"""Packaged depth uploads use the actual per-aspect Vulkan transfer encoding."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
TEX=ROOT/'nxnative/dm/android/gfx_vk_tex.c'

class PackagedDepthPlanes(unittest.TestCase):
    def test_production_depth_conversion(self):
        s=TEX.read_text()
        start=s.index('static void vk_d24s8_unpack_upload(')
        end=s.index('\n}',s.index('static void vk_d32s8_unpack_upload(',start))+2
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>
'''+s[start:end]+r'''
int main(void) {
    uint32_t d[4]={0x12000000,0x347fffff,0x56ffffff,0x78000001};
    uint8_t stencil[4]={0};float z;
    vk_d24s8_unpack_native((uint8_t*)d,stencil,4);
    assert(d[0]==0&&d[1]==0x7fffff&&d[2]==0xffffff&&d[3]==1);
    assert(stencil[0]==0x12&&stencil[1]==0x34&&stencil[2]==0x56&&stencil[3]==0x78);
    vk_d24_unpack_depth((uint8_t*)d,4);
    memcpy(&z,&d[0],4);assert(z==0.f);
    memcpy(&z,&d[1],4);assert(z>0.49999f&&z<0.5f);
    memcpy(&z,&d[2],4);assert(z==1.f);
    memcpy(&z,&d[3],4);assert(z>0.f&&z<0.000001f);
    uint32_t combined[6]={0x3f800000,0xaabbcc12,0x3e800000,0x12345634,0,0xabcdef56};
    vk_d32s8_unpack_upload((uint8_t*)combined,stencil,3);
    assert(combined[0]==0x3f800000&&combined[1]==0x3e800000&&combined[2]==0);
    assert(stencil[0]==0x12&&stencil[1]==0x34&&stencil[2]==0x56);
    uint32_t f[2]={0x12ffffff,0x34000000};
    vk_d24s8_unpack_upload((uint8_t*)f,stencil,2);
    assert(f[0]==0x3f800000&&f[1]==0&&stencil[0]==0x12&&stencil[1]==0x34);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_upload_integration(self):
        s=TEX.read_text().split('static void pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f) {',1)[1].split('static int packaged_tex(',1)[0]
        self.assertIn('t->d.format==0x31 ? VK_IMAGE_ASPECT_STENCIL_BIT',s)
        self.assertIn('vk_d24s8_unpack_native(dst,stencil,n)',s)
        self.assertIn('vk_d32s8_unpack_upload(dst,stencil,n)',s)
        self.assertIn('vk_d24_unpack_depth(dst,slab/4)',s)
        self.assertIn('sr.imageSubresource.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT',s)
