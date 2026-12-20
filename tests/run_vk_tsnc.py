"""Build and run the same Vulkan TSNC probe as the exported APK."""
from pathlib import Path
import struct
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


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run([build(Path(tmp))], timeout=30, check=True)
