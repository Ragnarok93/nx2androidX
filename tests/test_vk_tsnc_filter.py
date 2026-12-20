"""Independent sampler checks and an asymmetric, deterministic GPU fixture."""
from pathlib import Path
from struct import pack, pack_into
import subprocess
import sys
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


def filter_fixture():
    # Different pyramid sizes, dimensions and mip counts. Only BC1 endpoints
    # are used, so GPU interpolation rounding cannot hide coordinate errors.
    data = bytearray(b'TSNC\x02'+bytes(8))
    data += pack('<QI4Q', 57, 4, 0, 0, 0, 0)
    data += pack('<IBB', 3, 1, 0)
    for layer, (inputs, outputs) in enumerate(((12, 32), (32, 32), (32, 9))):
        data += pack('<4I', outputs, inputs, inputs*outputs, outputs)
        weights = [0.0]*(inputs*outputs)
        biases = [0.0]*outputs
        for i in range(9):
            weights[i*outputs+i] = 1
            if layer == 0:
                weights[(9+i%3)*outputs+i] = -0.5
                biases[i] = -0.125
            if layer == 2:
                biases[i] = (i+1)/64
        data += pack('<%de' % (len(weights)+outputs), *weights, *biases)
    for i, (w, h, count) in enumerate(((17, 9, 5), (17, 9, 5), (8, 4, 4), (3, 5, 3))):
        pack_into('<Q', data, 25+i*8, len(data))
        data += pack('<IIIIIBB', w, h, count, 0, 0, 0, 0)
        for k in range(count):
            for block in range(((w+3)//4)*((h+3)//4)):
                pattern = ((block+3)*(k+5)*(i+1)*0x73620d) & 0x55555555
                data += pack('<HHI', (0xf800, 0x07e0, 0x001f, 0xffff)[i], 0, pattern)
            w, h = max(w//2, 1), max(h//2, 1)
    return data


class Filter(unittest.TestCase):
    def test_reference(self):
        code = r"""
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_tsnc_filter.h"

static float red(const nx_tsnc_bundle *b,float u,float lod,unsigned flags) {
    float rgb[9];
    assert(nx_tsnc_filter(b,(nx_tsnc_query){u,0.5f,lod,flags},rgb));
    return rgb[0];
}
int main(int argc,char **argv) {
    assert(argc==2);
    FILE *fp=fopen(argv[1],"rb");
    assert(fp);
    unsigned char bytes[8192];
    size_t n=fread(bytes,1,sizeof bytes,fp);
    fclose(fp);
    nx_tsnc_bundle b;
    assert(nx_tsnc_read(bytes,n,&b));
    float rgb[9];
    assert(nx_tsnc_filter(&b,(nx_tsnc_query){-0.25f,1.5f,2.25f,103},rgb));
    for (int i=0;i<9;i++) assert(rgb[i]>=0 && rgb[i]<=1);
    assert(!nx_tsnc_filter(&b,(nx_tsnc_query){NAN,0,0,0},rgb));
    assert(!nx_tsnc_filter(&b,(nx_tsnc_query){0,0,INFINITY,0},rgb));
    assert(!nx_tsnc_filter(&b,(nx_tsnc_query){0,0,0,12},rgb));
    assert(!nx_tsnc_filter(&b,(nx_tsnc_query){0,0,0,48},rgb));
    assert(!nx_tsnc_filter(&b,(nx_tsnc_query){0,0,0,1.5f},rgb));
    nx_tsnc_request r={.q={0,0,9,NX_TSNC_MAG_LINEAR|2},
        .mode=NX_TSNC_GRAD,.min_lod=0,.max_lod=8};
    nx_tsnc_query q;
    // 17 x 9 output. Test zero, Y-dominant, rotated and biased footprints.
    assert(nx_tsnc_resolve(&b,&r,&q) && q.lod==0 && q.flags==3);
    r.dudx=1.f/17; r.dvdy=-4.f/9;
    assert(nx_tsnc_resolve(&b,&r,&q) && fabsf(q.lod-2)<1e-6f && q.flags==2);
    r.dudx=-3.f/17; r.dvdx=4.f/9; r.bias=-1;
    assert(nx_tsnc_resolve(&b,&r,&q) && fabsf(q.lod-log2f(2.5f))<1e-6f);
    r.mode=NX_TSNC_IMPLICIT; r.max_lod=0.25f;
    assert(nx_tsnc_resolve(&b,&r,&q) && q.lod==0.25f && q.flags==2);
    r.bias=-8; r.min_lod=0.125f;
    assert(nx_tsnc_resolve(&b,&r,&q) && q.lod==0.125f);
    r.dudy=NAN;
    assert(!nx_tsnc_resolve(&b,&r,&q));
    r.mode=NX_TSNC_LOD;
    assert(nx_tsnc_resolve(&b,&r,&q) && q.lod==0.25f);
    r.min_lod=1;
    assert(!nx_tsnc_resolve(&b,&r,&q));
    // A red/black pair and a black mip. Red passes a nonlinear threshold.
    // Decoding the interpolated latent instead would turn the midpoint black.
    uint8_t pair[8]={0,248,0,0,4,0,0,0},black[8]={0};
    memset(&b,0,sizeof b);
    for (int i=0;i<4;i++) {
        b.latent[i].count=2;
        b.latent[i].mip[0]=(nx_tsnc_mip){pair,2,1,8};
        b.latent[i].mip[1]=(nx_tsnc_mip){black,1,1,8};
    }
    b.model.w0[0][0][0]=1; b.model.b0[0]=-0.5f;
    b.model.w1[0][0][0]=1; b.model.w2[0][0]=1;
    float high=128.f/255.f;
    assert(red(&b,0.25f,-4,0)==high && red(&b,0.75f,0,0)==0);
    assert(red(&b,0.5f,0,1)==high/2);
    assert(red(&b,0,0,5)==high/2 && red(&b,1,0,5)==high/2);
    assert(red(&b,-0.25f,0,4)==0 && red(&b,-0.25f,0,8)==high);
    assert(red(&b,1.25f,0,8)==0 && red(&b,1.25f,0,4)==high);
    assert(red(&b,0.25f,0.5f,0)==high && red(&b,0.25f,0.51f,0)==0);
    assert(red(&b,0.25f,8,3)==0 && red(&b,0.25f,0.5f,2)==high/2);
    assert(red(&b,0.5f,0.5f,3)==high/4);
    assert(fabsf(red(&b,0.5f,0,65)-0.10793025f)<1e-6f);
    assert(red(&b,0.5f,0,129)==high/2);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'filter'
            fixture = Path(tmp)/'filter.tsnc'
            fixture.write_bytes(filter_fixture())
            subprocess.run(['cc', '-O2', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(SRC), '-x', 'c', '-', '-lm', '-o', str(exe)],
                           input=code, text=True, check=True)
            subprocess.run([exe, fixture], check=True)


if __name__ == '__main__':
    Path(sys.argv[1]).write_bytes(filter_fixture())
