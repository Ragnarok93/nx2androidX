"""Word-aligned, equal-width stencil scaling copies exact packed source words."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class DepthscaleStencilWord(unittest.TestCase):
    def test_packed_loads_and_exact_mapping(self):
        source=(ROOT/"nxnative/dm/android/shaders/depthscale.comp").read_text()
        body=source[source.index('uint src_of('):].replace('void main()', 'static void shader_main(void)')
        body=re.sub(r'\bs\[([^\]]+)\]',r'load(\1)',body)
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
typedef uint32_t uint;
static struct {uint sw,sh,dw,dh,bytes,mirror;} p;
static struct {uint x,y;} gl_GlobalInvocationID,gl_NumWorkGroups;
static uint s[262144],d[262144],loads;
static uint min(uint a,uint b){return a<b?a:b;}
static uint load(uint i){assert(i<262144);++loads;return s[i];}
''' + body + r'''
static uint ref(uint t){uint x=t%p.dw,y=t/p.dw;return min((2*x+1)*p.sw/(2*p.dw),p.sw-1)+p.sw*min((2*y+1)*p.sh/(2*p.dh),p.sh-1);}
static uint run(uint sw,uint sh,uint dw,uint dh,uint bytes){p.sw=sw;p.sh=sh;p.dw=dw;p.dh=dh;p.bytes=bytes;uint n=dw*dh,words=bytes==4?n:(n+3)/4;assert(words+3<=262144);for(uint i=0;i<words+3;i++)d[i]=0xdeadbeef;loads=0;gl_NumWorkGroups.x=3;for(uint i=0;i<words+3;i++){gl_GlobalInvocationID.x=i%192;gl_GlobalInvocationID.y=i/192;shader_main();}for(uint i=0;i<words;i++){uint expected=0;if(bytes==4)expected=s[ref(i)];else for(uint k=0;k<4&&4*i+k<n;k++){uint st=ref(4*i+k);expected|=((s[st>>2]>>(8*(st&3)))&255)<<(8*k);}assert(d[i]==expected);}for(uint i=words;i<words+3;i++)assert(d[i]==0xdeadbeef);return loads;}
int main(void){uint rng=17;for(uint i=0;i<262144;i++){rng=rng*1664525u+1013904223u;s[i]=rng;}uint count=run(128,72,128,90,1);printf("aligned stencil source loads: %u (target 2880)\n",count);fflush(stdout);assert(count==2880);assert(run(32768,1,32768,2,1)==16384);assert(run(65536,1,65536,2,1)==131072);for(uint i=0;i<10000;i++){rng=rng*1664525u+1013904223u;uint sw=1+(rng&63),sh=1+((rng>>6)&63),dw=1+((rng>>12)&63),dh=1+((rng>>18)&63);run(sw,sh,dw,dh,1);run(sw,sh,dw,dh,4);uint width=4*(1+(rng&15));assert(run(width,sh,width,dh,1)==width*dh/4);run(width+1,sh,width+1,dh,1);}puts("40000 mixed depth/stencil cases, overflow boundary and tail guards PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-O2","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=15)
