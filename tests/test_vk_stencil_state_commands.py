"""Stencil command elision preserves both face states and fresh-command-buffer initialization."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]

class StencilStateCommands(unittest.TestCase):
    def test_state_equivalence(self):
        source = (ROOT / "nxnative/dm/android/gfx_vk_exec.c").read_text()
        start=source.index("#define BC_STENCIL(")
        macro=source[start:source.index("} while (0)",start)+len("} while (0)")]
        start=source.index("    BC_STENCIL(vkCmdSetStencilCompareMask")
        calls=source[start:source.index("\n    if (depth_bounds",start)]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
enum {VK_STENCIL_FACE_FRONT_BIT=1,VK_STENCIL_FACE_BACK_BIT=2,VK_STENCIL_FACE_FRONT_AND_BACK=3};
static struct {int sm[2],sw[2],sr[2];} g_bc;
static struct {int smask[2],swmask[2],sref[2];} S;
static uint32_t gpu[3][2];static unsigned calls;
static void emit(int cb,unsigned faces,uint32_t value,int k){assert(cb==7&&faces&&faces<=3);++calls;for(unsigned i=0;i<2;i++)if(faces&(1u<<i))gpu[k][i]=value;}
#define vkCmdSetStencilCompareMask(cb,f,v) emit(cb,f,v,0)
#define vkCmdSetStencilWriteMask(cb,f,v) emit(cb,f,v,1)
#define vkCmdSetStencilReference(cb,f,v) emit(cb,f,v,2)
''' + macro + '\nstatic void apply(int fresh){int cb=7;\n' + calls + r'''
}
static void check(void){for(unsigned i=0;i<2;i++){assert(gpu[0][i]==(uint32_t)S.smask[i]);assert(gpu[1][i]==(uint32_t)S.swmask[i]);assert(gpu[2][i]==(uint32_t)S.sref[i]);}}
int main(void){S.smask[0]=S.smask[1]=255;S.swmask[0]=S.swmask[1]=255;apply(1);check();printf("initial symmetric calls=%u\n",calls);assert(calls==3);apply(0);assert(calls==3);S.smask[0]=3;apply(0);check();assert(calls==4);S.smask[0]=4;S.smask[1]=5;apply(0);check();assert(calls==6);S.smask[0]=S.smask[1]=7;apply(0);check();assert(calls==7);uint32_t rng=1;for(int i=0;i<10000;i++){rng=rng*1664525u+1013904223u;int *v=(rng%3==0?S.smask:rng%3==1?S.swmask:S.sref);v[(rng>>8)&1]=(rng>>16)&255;if(i%10==0)v[0]=v[1];int fresh=i%17==0;if(fresh)memset(gpu,0xde,sizeof gpu);apply(fresh);check();}puts("10000 state comparisons PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined",
                            "-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_noop_texture_copy_barrier_wiring(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        copy=source.split("static void copy_t2t(const p_copy_t2t *c) {",1)[1].split("static void clear_tex(",1)[0]
        pre="vk_tex_prepare(cb, s); vk_tex_prepare(cb, d); vk_img_barrier_all(cb);"
        self.assertLess(copy.index(pre),copy.index("texture copy outside its images"))
        self.assertIn("dw, dh, ds.mipLevel); return; }",copy)
        self.assertIn("if (k.sr.width <= 0 || k.sr.height <= 0 || k.dr.width <= 0 || k.dr.height <= 0) { return; }",copy)
        self.assertIn("return; }   // a copy of a region onto itself",copy)
        # depth_scale may record commands; its fallback keeps the barrier.
        self.assertIn("if (depth_scale(cb, s, d, ss, ds, &k)) return;",copy)
        self.assertIn("vk_img_barrier_all(cb); return; }",copy)
        # Publication must precede scratch reuse; host-only release records
        # may follow the barrier, but no further GPU commands may do so.
        tail = copy[copy.rindex("vk_img_barrier_all(cb);"):]
        self.assertIn("transfer_cache_release(release_src,fence);",tail)
        self.assertIn("transfer_cache_release(release_dst,fence);",tail)
        self.assertNotIn("vkCmd",tail)
        self.assertLess(copy.index("vk_tex_mark_written(d);"),copy.rindex("vk_img_barrier_all(cb);"))
