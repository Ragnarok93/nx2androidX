"""The guest packed-color table must retain full Vulkan enumerants."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
ANDROID=ROOT/'nxnative/dm/android'

class PackedFormatIds(unittest.TestCase):
    def test_real_format_table_preserves_extension_values(self):
        src=(ANDROID/'gfx_vk_tex.c').read_text()
        start=src.index('enum { K_NONE, K_FLOAT, K_INT, K_SINT };')
        end=src.index('static vkfmt_t g_fmt',start)
        table=src[start:end]
        # Compile the production table without requiring a system Vulkan SDK.
        # Real enum values for the affected formats; unrelated IDs are sentinels.
        names=sorted(set(re.findall(r'VK_FORMAT_[A-Z0-9_]+',table)))
        special={'VK_FORMAT_A4B4G4R4_UNORM_PACK16':1000340001,
                 'VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR':1000470000,
                 'VK_FORMAT_B5G6R5_UNORM_PACK16':5}
        enum=',\n'.join(f'{name}={special.get(name,100+i)}' for i,name in enumerate(names))
        code='#include <stdint.h>\n#include <assert.h>\ntypedef enum {\n'+enum+'\n} VkFormat;\n'+table+r'''
int main(void) {
    assert(FT[0x39].vk==VK_FORMAT_A4B4G4R4_UNORM_PACK16);
    assert(FT[0x3a].vk==VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR && FT[0x3a].noalpha);
    assert(FT[0x3b].vk==VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR && !FT[0x3b].noalpha);
    assert(FT[0x3c].vk==VK_FORMAT_B5G6R5_UNORM_PACK16);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_optional_format_admission(self):
        core=(ANDROID/'gfx_vk_core.c').read_text()
        tex=(ANDROID/'gfx_vk_tex.c').read_text()
        self.assertIn('on[non++] = "VK_KHR_maintenance5";',core)
        self.assertIn('VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_4444_FORMATS_FEATURES_EXT)[1]',core)
        self.assertIn('VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR)[0]',core)
        self.assertIn('if (enabled) vkGetPhysicalDeviceFormatProperties(V.pd,e.vk,&packed);',tex)
        self.assertIn('o->vk = e.vk;',tex)
