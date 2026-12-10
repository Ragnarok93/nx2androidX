"""Test actual masked-clear cache admission, reuse and retirement policy."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MaskClearCache(unittest.TestCase):
    def test_saturation_reuses_lru_without_destroying_pending_pipelines(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        start = src.index('typedef struct { uint32_t ncol, cfmt[8], dfmt, samples, mask, slot, layer_mode; } mckey;')
        body = src.index('static VkPipeline mc_pipeline_for(', start)
        cutoff = src.index('    if (!g_mc.pl)', body)
        tail = src.index('    vk_pipeline_cache_changed();', cutoff)
        end = src.index('\n}', src.index('static VkPipeline mc_pipeline(',tail))+2
        # Substitute only Vulkan pipeline construction, not cache decisions.
        production = src[start:cutoff] + '    VkPipeline p = fake_build();\n' + src[tail:end]
        fixture = r'''#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stddef.h>
typedef uintptr_t VkPipeline,VkPipelineLayout,VkShaderModule;
#define VK_NULL_HANDLE 0
static struct { int ncol; uint32_t cfmt[8],dfmt,samples; } S;
static int fragment_attachment_class(uint32_t f){(void)f;return 0;}
static int fmt_has_stencil(uint32_t f){return f==129;}
static unsigned builds,fail_next,retired;
static VkPipeline retire_ids[64];
static VkPipeline fake_build(void){builds++; if(fail_next){fail_next=0;return 0;} return builds;}
static void vk_defer_free_pipeline(VkPipeline p){assert(p);retire_ids[retired++]=p;}
static void vk_pipeline_cache_changed(void){}
'''
        cases = r'''
int main(void){
    S.ncol=1;
    for(unsigned i=1;i<=32;i++){S.cfmt[0]=i;assert(mc_pipeline(0,8,0)==i);}
    assert(builds==32 && !retired);
    S.cfmt[0]=1;assert(mc_pipeline(0,8,0)==1 && builds==32);
    S.cfmt[0]=33;assert(mc_pipeline(0,8,0)==33);
    assert(g_mc.n==32 && retired==1 && retire_ids[0]==2);
    S.cfmt[0]=1;assert(mc_pipeline(0,8,0)==1 && builds==33);
    S.cfmt[0]=2;assert(mc_pipeline(0,8,0)==34);
    assert(g_mc.n==32 && retired==2 && retire_ids[1]==3);
    S.cfmt[0]=34;fail_next=1;assert(!mc_pipeline(0,8,0));
    unsigned n=builds;assert(!mc_pipeline(0,8,0) && builds==n);
    assert(g_mc.n==32 && retired==3 && retire_ids[2]==4);
    S.cfmt[0]=1;assert(mc_pipeline(0,8,0)==1 && builds==n);
    /* The same attachment layout needs a separate layered pipeline. */
    assert(mc_pipeline(0,8,1)==n+1);
    assert(mc_pipeline(0,8,0)==1);
    assert(mc_pipeline(0,8,2)==n+2);
    assert(mc_pipeline(0,8,1)==n+1);
    assert(g_mc.n==32);
    VkPipeline standalone=mc_pipeline_for(0,8,0,1,1);
    assert(standalone && standalone!=mc_pipeline(0,8,0));
    assert(mc_pipeline_for(0,8,0,1,1)==standalone);
    S.dfmt=129;VkPipeline stencil=mc_pipeline(8,0,0);assert(stencil&&mc_pipeline(8,15,0)==stencil);
    assert(mc_pipeline(8,0,1)!=stencil);S.dfmt=0;assert(!mc_pipeline(8,0,0));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+production+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function',
                            '-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
