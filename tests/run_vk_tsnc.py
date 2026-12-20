"""Build and run the same Vulkan TSNC probe as the exported APK."""
from pathlib import Path
import struct
import sys
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT/'nxnative/dm/android'


def build(tmp):
    spv = tmp/'probe.spv'
    subprocess.run(['glslc', '--target-env=vulkan1.1', '-O',
                    str(SRC/'shaders/tsnc_decode.comp'), '-o', str(spv)], check=True)
    subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(spv)], check=True)
    blob = spv.read_bytes()
    words = struct.unpack('<%dI' % (len(blob)//4), blob)
    (tmp/'tsnc_decode_comp.spv.h').write_text(
        'static const uint32_t tsnc_decode_comp_spv[]={' + ','.join(map(hex,words)) + '};')
    source = (SRC/'gfx_vk_tsnc.c').read_text()
    (tmp/'probe.inc').write_text(source.replace('#include "gfx_vk.h"', ''))
    exe = tmp/'tsnc'
    subprocess.run(['cc','-O2','-std=gnu11','-Wall','-Wextra','-Werror','-I',str(tmp),
                    '-I',str(SRC),str(ROOT/'tests/run_vk_tsnc.c'),'-lvulkan','-lm',
                    '-o',str(exe)], check=True)
    return exe


def build_cold(tmp):
    """Compile the Android uploader and reload logic against the host Vulkan loader."""
    tex = (SRC/'gfx_vk_tex.c').read_text()
    probe = (SRC/'gfx_vk_tsnc.c').read_text()

    def function(source, signature):
        start = source.index(signature)
        return source[start:source.index('\n}', start)+2] + '\n'

    (tmp/'cold_upload.inc').write_text(
        function(probe, 'static VkResult tsnc_alloc(') +
        function(tex, 'void vk_tex_prepare(') +
        tex[tex.index('static int pkg_defer_initialization('):
            tex.index('static int packaged_tex(', tex.index('enum { PKG_COPY_REGIONS'))] +
        function(tex, 'static void pkg_upload(vkimg_t *im,') +
        function(tex, 'static vkimg_t *bc_reload_array('))
    exe = tmp/'bc-cold'
    subprocess.run(['cc','-O2','-std=gnu11','-Wall','-Wextra','-Werror','-DBC_COLD_TEST',
                    '-I',str(tmp),'-I',str(SRC),str(ROOT/'tests/run_vk_tsnc.c'),
                    '-lvulkan','-o',str(exe)], check=True)
    return exe


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as tmp:
        builder = build_cold if sys.argv[1:] == ['--bc-cold'] else build
        subprocess.run([builder(Path(tmp))], timeout=30, check=True)
