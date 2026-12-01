"""Integer clear recording retains all 32 bits on Android."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
NVN = ROOT/'nxnative/dm/gfx/nvn'


class ClearPrecision(unittest.TestCase):
    def test_recorded_integer_values(self):
        src = (NVN/'hle_nvn.c').read_text()
        obj = (NVN/'nvn_obj.h').read_text()
        start = src.index('NVN(nvnCommandBufferClearColor,')
        end = src.index('\n}', src.index('NVN(nvnCommandBufferClearColorui,'))+2
        # Run against both the old inline payload and the new shared header.
        decl = next(line for line in obj.splitlines() if '} p_clear_color;' in line or line == '#include "nvn_clear_color.h"')
        fixture = r'''#include <stdint.h>
#include <string.h>
#include <assert.h>
#define __ANDROID__ 1
''' + decl + r'''
typedef p_clear_color NVNcommandBuffer;
#define NVN(name, ret, ...) ret name(__VA_ARGS__)
#define REC(c,op,type) (c)
'''
        cases = r'''
int main(void) {
    p_clear_color c;
    const uint32_t u[]={UINT32_MAX,16777217u,2147483649u,0};
    nvnCommandBufferClearColorui(&c,3,u,8);
    assert(c.index==3 && c.mask==8);
    for(int i=0;i<4;i++) assert((double)c.rgba[i]==(double)u[i]);
    const int s[]={INT32_MIN,INT32_MAX,-16777217,0};
    nvnCommandBufferClearColori(&c,0,s,15);
    for(int i=0;i<4;i++) assert((double)c.rgba[i]==(double)s[i]);
    const float f[]={.25f,-.5f,1.f,0.f};
    nvnCommandBufferClearColor(&c,0,f,15);
    for(int i=0;i<4;i++) assert(c.rgba[i]==f[i]);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(NVN),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
