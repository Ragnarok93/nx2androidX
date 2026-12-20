"""TSNC fallback network, packing, synthetic BC1 upload and readback checks."""
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class TSNC(unittest.TestCase):
    def test_reference_and_probe_data(self):
        source = (SRC/'gfx_vk_tsnc.c').read_text()
        fixture = source[source.index('typedef struct {'):source.index('static VkResult tsnc_alloc')]
        code = r"""
#include <assert.h>
#include <math.h>
#include <string.h>
#include "gfx_vk_tsnc_model.h"
""" + fixture + r"""
int main(void) {
    tsnc_fixture f;
    tsnc_fill(&f);
    assert(isinf(tsnc_error(&f)));
    for (unsigned i=0;i<16;i++) {
        float input[12];
        for (unsigned k=0;k<4;k++) {
            unsigned index=(f.bc1[k][1]>>(2*i))&3;
            assert(index<2);
            unsigned c=(f.bc1[k][0]>>(16*index))&65535;
            input[k*3]=(c>>11)/31.f;
            input[k*3+1]=((c>>5)&63)/63.f;
            input[k*3+2]=(c&31)/31.f;
        }
        // Independent flat address calculation in units of shader vec4s.
        float vec[467][4];
        memcpy(vec,&f.model,sizeof vec);
        float a[32], b[32];
        for (int layer=0;layer<2;layer++) {
            int width=layer ? 32 : 12;
            float *in=layer ? a : input;
            for (int t=0;t<8;t++) for (int lane=0;lane<4;lane++) {
                float v=vec[(layer ? 360 : 96)+t][lane];
                for (int j=0;j<width;j++)
                    v+=in[j]*vec[(layer ? 104 : 0)+(t&~1)*width+2*j+(t&1)][lane];
                (layer ? b : a)[4*t+lane]=fmaxf(v,0.f);
            }
        }
        for (int k=0;k<12;k++) {
            float v=vec[464+k/4][k%4];
            for (int j=0;j<32;j++) v+=b[j]*vec[368+3*j+k/4][k%4];
            f.decoded[i][k]=k<9 ? v : 0;
        }
    }
    assert(tsnc_error(&f)<1e-6f);
    f.decoded[15][8]+=0.5f;
    assert(tsnc_error(&f)>0.49f);
    f.decoded[0][0]=NAN;
    assert(isinf(tsnc_error(&f)));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'probe'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2',
                            '-I', str(SRC), '-x', 'c', '-', '-o', str(exe), '-lm'],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True)

    @unittest.skipUnless(shutil.which('glslc'), 'glslc unavailable')
    def test_shader_layout(self):
        blob = subprocess.check_output(['glslc', '--target-env=vulkan1.1', '-O',
                                        str(SRC/'shaders/tsnc_decode.comp'), '-o', '-'])
        words = struct.unpack('<%dI' % (len(blob)//4), blob)
        self.assertEqual(words[0], 0x07230203)
        offsets = {}
        pos = 5
        while pos < len(words):
            length, op = divmod(words[pos], 65536)
            self.assertGreater(length, 0)
            if op == 72 and words[pos+3] == 35:  # OpMemberDecorate Offset
                offsets.setdefault(words[pos+1], {})[words[pos+2]] = words[pos+4]
            pos += length
        self.assertIn(dict(enumerate([0,1536,1664,5760,5888,7424,7472])), offsets.values())
