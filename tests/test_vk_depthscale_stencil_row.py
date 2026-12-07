"""Execute the integer depthscale GLSL body as C to verify packed stencil row reuse."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]

class DepthscaleStencilRow(unittest.TestCase):
    def test_exact_integer_mapping_and_tail_guards(self):
        source=(ROOT/"nxnative/dm/android/shaders/depthscale.comp").read_text()
        # This body uses only common unsigned scalar GLSL/C syntax.
        body=source[source.index("uint src_of("):].replace("uint src_of(uint t) {","uint src_of(uint t) { ++full_coords;").replace("void main()","static void shader_main(void)")
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t uint;
static struct {uint sw,sh,dw,dh,bytes,mirror;} p;
static struct {uint x,y;} gl_GlobalInvocationID,gl_NumWorkGroups;
static uint s[65536],d[65536],full_coords;
static uint min(uint a,uint b){return a<b?a:b;}
''' + body + r'''
static uint ref(uint t){uint x=t%p.dw,y=t/p.dw;return min((2*x+1)*p.sw/(2*p.dw),p.sw-1)+p.sw*min((2*y+1)*p.sh/(2*p.dh),p.sh-1);}
static void run(uint sw,uint sh,uint dw,uint dh,uint bytes){p.sw=sw;p.sh=sh;p.dw=dw;p.dh=dh;p.bytes=bytes;uint n=dw*dh,words=bytes==4?n:(n+3)/4;for(uint i=0;i<words+3;i++)d[i]=0xdeadbeef;gl_NumWorkGroups.x=3;for(uint i=0;i<words+3;i++){gl_GlobalInvocationID.x=i%192;gl_GlobalInvocationID.y=i/192;shader_main();}for(uint i=0;i<words;i++){uint expected=0;if(bytes==4)expected=s[ref(i)];else for(uint k=0;k<4&&4*i+k<n;k++){uint st=ref(4*i+k);expected|=((s[st>>2]>>(8*(st&3)))&255)<<(8*k);}assert(d[i]==expected);}for(uint i=words;i<words+3;i++)assert(d[i]==0xdeadbeef);}
int main(void){uint rng=17;for(uint i=0;i<65536;i++){rng=rng*1664525u+1013904223u;s[i]=rng;}run(128,72,160,90,1);printf("aligned stencil full-coordinate mappings: %u\n",full_coords);fflush(stdout);assert(full_coords==0);for(uint i=0;i<10000;i++){rng=rng*1664525u+1013904223u;uint sw=1+(rng&63),sh=1+((rng>>6)&63),dw=1+((rng>>12)&63),dh=1+((rng>>18)&63);run(sw,sh,dw,dh,1);run(sw,sh,dw,dh,4);}puts("20000 randomized depth/stencil cases and tail guards PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=15)
