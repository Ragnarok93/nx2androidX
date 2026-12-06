"""Guest FSR reuses exact clamped center samples and invariant EASU setup."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
SHADER=ROOT/"nxnative/dm/android/shaders/include/guest_fsr_core.h"

class GuestFsrEdgeReuse(unittest.TestCase):
    def test_exact_edge_callback(self):
        source=SHADER.read_text()
        body=source[source.index("vec2 rcasUV, rcasStep, rcasSize;"):source.index("void FsrRcasInputF(")]
        code=r'''
#include <cassert>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <cstdint>
struct ASU2 {int x,y; ASU2(int v):x(v),y(v){} ASU2(int x,int y):x(x),y(y){}};
struct vec2 {float x,y; vec2():x(0),y(0){} vec2(float x,float y):x(x),y(y){} vec2(ASU2 v):x(v.x),y(v.y){} };
static vec2 operator+(vec2 a,vec2 b){return {a.x+b.x,a.y+b.y};}
static vec2 operator*(vec2 a,vec2 b){return {a.x*b.x,a.y*b.y};}
static vec2 operator*(vec2 a,float b){return {a.x*b,a.y*b};}
static vec2 operator-(float a,vec2 b){return {a-b.x,a-b.y};}
static vec2 clamp(vec2 a,vec2 lo,vec2 hi){return {std::clamp(a.x,lo.x,hi.x),std::clamp(a.y,lo.y,hi.y)};}
struct bvec2 {bool x,y;};
static bvec2 equal(vec2 a,vec2 b){return {a.x==b.x,a.y==b.y};}
static bvec2 lessThanEqual(vec2 a,vec2 b){return {a.x<=b.x,a.y<=b.y};}
static bvec2 greaterThanEqual(vec2 a,vec2 b){return {a.x>=b.x,a.y>=b.y};}
static bool all(bvec2 a){return a.x&&a.y;}
static bool any(bvec2 a){return a.x||a.y;}
struct vec3 {float x,y,z;};
static vec3 operator*(vec3 a,float b){return {a.x*b,a.y*b,a.z*b};}
static vec3 operator/(vec3 a,float b){return {a.x/b,a.y/b,a.z/b};}
static vec3 roundEven(vec3 a){return {std::nearbyint(a.x),std::nearbyint(a.y),std::nearbyint(a.z)};}
struct vec4 {float x,y,z,w; vec4():x(0),y(0),z(0),w(0){} vec4(vec3 a,float b):x(a.x),y(a.y),z(a.z),w(b){} };
using AF4=vec4;
static unsigned loads;
static vec3 easu(vec2 uv,vec2 size){++loads;return {uv.x*0.87f,uv.y*0.71f,(uv.x+uv.y)*0.4f+size.x*0.00001f};}
''' + body + r'''
static const ASU2 offsets[]={{0,-1},{-1,0},{0,0},{1,0},{0,1}};
static void check(vec2 uv,vec2 step,unsigned target){rcasUV=uv;rcasStep=step;rcasSize=vec2(128,72);vec4 expected[5];for(unsigned k=0;k<5;k++){vec2 at=clamp(uv+vec2(offsets[k])*step,step*0.5,1.0-step*0.5);expected[k]=vec4(roundEven(easu(at,rcasSize)*255.0)/255.0,0.0);}loads=0;
    rcas_prepare_center();
    for(unsigned k=0;k<5;k++){vec4 got=FsrRcasLoadF(offsets[k]);assert(got.x==expected[k].x&&got.y==expected[k].y&&got.z==expected[k].z&&got.w==expected[k].w);}if(target){printf("%u EASU calls, expected %u\n",loads,target);fflush(stdout);assert(loads==target);}else assert(loads<=5);}
int main(){vec2 step(1.0f/128,1.0f/128);check(step*0.5,step,3);check(vec2(step.x*0.5,0.5),step,4);check(vec2(0.5,0.5),step,5);check(vec2(1.0f,1.0f),vec2(1,1),1);check(vec2(step.x*0.5+0.0000001f,0.5),step,5);uint32_t rng=23;for(unsigned i=0;i<100000;i++){rng=rng*1664525u+1013904223u;unsigned w=1+(rng&1023),h=1+((rng>>10)&1023);vec2 d(1.0f/w,1.0f/h);float x=(rng&1)?d.x*0.5f:1.0f-d.x*0.5f,y=(rng&2)?d.y*0.5f:1.0f-d.y*0.5f;if(i%3==0)x+=0.000001f;if(i%5==0)y-=0.000001f;check(vec2(x,y),d,0);}puts("100000 edge/epsilon cases, exact callback equivalence PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.cpp";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["c++","-std=c++17","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=15)

    def test_size_setup_and_zero_sharpening(self):
        source=SHADER.read_text()
        fsr=source.split("vec3 fsr(vec2 uv, vec2 size) {",1)[1].split("\n}",1)[0]
        self.assertEqual(source.count("FsrEasuCon("),1)
        self.assertLess(fsr.index("FsrEasuCon("),fsr.index("if (strength == 0.0) return easu"))
        self.assertLess(fsr.index("rcas_prepare_center();"),fsr.index("FsrRcasF("))
        self.assertIn("c0.zw = floatBitsToUint(fma(uv, size, vec2(-0.5)));",source)
        self.assertIn("AU4 c = uvec4(floatBitsToUint(max(strength, 1e-6)), 0u, 0u, 0u);",fsr)
