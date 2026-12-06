"""Verify exact EASU tap reuse, including rounded output dimensions."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
SH=ROOT/"nxnative/dm/android/shaders"

class StagedEasuGrid(unittest.TestCase):
    def test_coordinate_proof(self):
        # The same canonical-grid implementation is used by the writer and
        # reader; compare the precise FMA input position, not UV proximity.
        core=(SH/"include/guest_fsr_core.h").read_text()
        self.assertIn("fma(uv, rcasSize, vec2(-0.5))",core)
        self.assertIn("fma(canonical, rcasSize, vec2(-0.5))",core)
        self.assertIn("return texelFetch(stagedTex, pos, 0);",core)
        self.assertIn("return vec4(roundEven(easu(uv, rcasSize)",core)
        for name in ("fsr_easu.frag","guest_staged.frag"):
            self.assertIn('#include "guest_easu_grid.h"',(SH/name).read_text())
        staged=(SH/"guest_staged.frag").read_text()
        self.assertIn("stagedReady = all(equal(vec2(stagedExtent), draw.targetSize));",staged)
        self.assertIn("color = vec4(fsr(uv, size), 0.0);",staged)
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
static float clip(float x,float a,float b){return fminf(fmaxf(x,a),b);}
static float canonical(int i,int w){float step=1.0f/w;return clip((i+0.5f)/w,step*0.5f,1.0f-step*0.5f);}
static int match(float uv,int w,int s){int i=(int)(uv*w);if(i<0)i=0;if(i>=w)i=w-1;return fmaf(uv,s,-0.5f)==fmaf(canonical(i,w),s,-0.5f);}
int main(void){const int widths[]={32,31,29,1920,1080,1728,972,2560,1440};unsigned long long checked=0,same=0,shifted=0;for(unsigned k=0;k<sizeof widths/sizeof widths[0];k++){int w=widths[k],s=(w*3)/4;unsigned m=0,t=0;for(int i=0;i<w;i++){float uv=canonical(i,w),step=1.f/w;assert(match(uv,w,s));for(int d=-1;d<=1;d++){float tap=clip(uv+d*step,step*.5f,1.f-step*.5f);int j=i+d;if(j<0)j=0;if(j>=w)j=w-1;int equal=fmaf(tap,s,-.5f)==fmaf(canonical(j,w),s,-.5f);assert(match(tap,w,s)==equal);m+=equal;t++;}if(i+1<w){float off=(i+.75f)/w;assert(!match(off,w,s));shifted++;}}printf("width %d: %u/%u taps exactly reusable\n",w,m,t);checked+=t;same+=m;}printf("%llu checks, %llu reusable, %llu shifted rejected\n",checked,same,shifted);assert(checked==29376&&shifted==9783&&same<checked);}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-lm","-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
