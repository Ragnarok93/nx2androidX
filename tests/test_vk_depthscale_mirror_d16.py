"""Execute production depthscale GLSL scalar body for D16, D32 and stencil mirrors."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class DepthscaleMirrorD16(unittest.TestCase):
    def test_exact_words_and_tail(self):
        shader=(A/'shaders/depthscale.comp').read_text()
        body=shader[shader.index('uint src_of('):].replace('void main()', 'static void shader_main(void)')
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
typedef uint32_t uint;
static struct {uint sw,sh,dw,dh,bytes,mirror;} p;
static struct {uint x,y;} gl_GlobalInvocationID,gl_NumWorkGroups;
static uint s[1024],d[1024];
static uint min(uint a,uint b){return a<b?a:b;}
'''+body+r'''
static uint ref(uint t){
    uint x=t%p.dw,y=t/p.dw;
    if(p.mirror&4u)x=p.dw-1-x;
    if(p.mirror&8u)y=p.dh-1-y;
    return (uint)(((uint64_t)2*y+1)*p.sh/(2*p.dh)*p.sw+((uint64_t)2*x+1)*p.sw/(2*p.dw));
}
static void run(uint sw,uint sh,uint dw,uint dh,uint bytes,uint mirror){
    p.sw=sw;p.sh=sh;p.dw=dw;p.dh=dh;p.bytes=bytes;p.mirror=mirror;
    uint n=dw*dh,lanes=4/bytes,words=(n+lanes-1)/lanes;
    for(uint i=0;i<words+3;i++)d[i]=0xdeadbeef;
    gl_NumWorkGroups.x=1;
    for(uint i=0;i<words+3;i++){
        gl_GlobalInvocationID.x=i%64;gl_GlobalInvocationID.y=i/64;shader_main();
    }
    for(uint i=0;i<words;i++){
        uint expected=0;
        for(uint k=0;k<lanes&&i*lanes+k<n;k++){
            uint st=ref(i*lanes+k),pixel=s[st/lanes];
            if(bytes<4)pixel=(pixel>>(8*bytes*(st%lanes)))&((1u<<(8*bytes))-1);
            expected|=pixel<<(8*bytes*k);
        }
        assert(d[i]==expected);
    }
    for(uint i=words;i<words+3;i++)assert(d[i]==0xdeadbeef);
}
int main(void){
    uint r=17;for(uint i=0;i<1024;i++){r=r*1664525u+1013904223u;s[i]=r;}
    run(7,5,9,3,2,0);run(7,5,9,3,4,4);run(7,5,9,3,1,12);
    for(uint i=0;i<2000;i++){
        r=r*1664525u+1013904223u;
        for(uint bytes=1;bytes<=4;bytes*=2)for(uint m=0;m<=12;m+=4)
            run(1+(r&15),1+((r>>4)&15),1+((r>>8)&15),1+((r>>12)&15),bytes,m);
    }
    puts("24000 depthscale format/mirror combinations PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
