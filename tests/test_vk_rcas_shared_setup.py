"""Keep guest and present FP32 RCAS on one linear-gain contract and hoist image queries."""
from pathlib import Path
import math
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
SH=ROOT/"nxnative/dm/android/shaders"

class RcasSharedSetup(unittest.TestCase):
    def test_production_gain_and_extent(self):
        # The FP32 reference consumes only con.x; do not apply this to FP16.
        header=(SH/"include/ffx_fsr1.h").read_text()
        body=header.split("void FsrRcasF(",1)[1].split("pixB=",1)[0]
        self.assertIn("AF1_AU1(con.x)",body)
        self.assertNotRegex(body,r"\bcon\.(?:y|z|w)\b|\bcon\s*\[")
        for name,sampler in (("guest_spatial.frag",None),("guest_temporal.frag","reconstructed"),("fsr_rcas.frag","tex")):
            source=(SH/name).read_text()
            if name=="guest_spatial.frag":
                source+=(SH/"include/guest_fsr_core.h").read_text()
            self.assertNotIn("FsrRcasCon(",source)
            self.assertIn("floatBitsToUint(",source)
            if name.startswith("guest_"):
                self.assertIn("if (strength == 0.0)",source)
                self.assertIn("floatBitsToUint(max(strength, 1e-6))",source)
            if sampler:
                callback=source.split("AF4 FsrRcasLoadF(",1)[1].split("void FsrRcasInputF(",1)[0]
                self.assertNotIn("textureSize(",callback)
                self.assertIn("rcasExtent",callback)
                self.assertEqual(source.count("textureSize("+sampler+", 0)"),1)
                self.assertLess(source.index("rcasExtent = textureSize("),source.index("FsrRcasF("))

    def test_float_gain_rounding(self):
        code=r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static uint32_t bits(float x){uint32_t v;memcpy(&v,&x,4);return v;}
static float old(float x){return exp2f(log2f(fmaxf(fminf(fmaxf(x,0.f),1.f),1e-6f)));}
static float gain(float x){return fmaxf(fminf(fmaxf(x,0.f),1.f),1e-6f);}
int main(void){unsigned maxui=0,maxall=0;float err=0;for(int i=0;i<=1000000;i++){float x=i/1000000.f,a=old(x),b=gain(x);unsigned u=bits(a)>bits(b)?bits(a)-bits(b):bits(b)-bits(a);if(u>maxall)maxall=u;if(i%10000==0&&u>maxui)maxui=u;if(fabsf(a-b)>err)err=fabsf(a-b);assert(fabsf(a-b)<2e-7f);}printf("1000001 gains: max UI ULP %u, max sweep ULP %u, max absolute %.9g\n",maxui,maxall,err);assert(gain(1)==1&&gain(-1)==1e-6f&&gain(2)==1);}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"gain.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-lm","-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
