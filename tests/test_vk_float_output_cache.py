"""Immutable SPIR-V output classification caches successful results, not allocation failures."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class FloatOutputCache(unittest.TestCase):
    def test_cached_mask_and_retry(self):
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
static unsigned allocs,fail_at;
static void *test_calloc(size_t a,size_t b){++allocs;return allocs==fail_at?NULL:calloc(a,b);}
#define calloc test_calloc
#include "gfx_vk_spv_fout.h"
#undef calloc
#define OP(n,o) (((n)<<16)|(o))
int main(void){
 (void)nx_spv_fout_retype;
 uint32_t w[]={0x07230203,0x10000,0,32,0,OP(4,OpDecorate),10,DecLocation,31,OP(3,OpTypeFloat),1,32,OP(4,OpTypeVector),2,1,4,OP(4,OpTypePointer),3,SCOutput,2,OP(4,OpVariable),3,10,SCOutput,OP(5,OpFunction),20,21,0,22};
 uint64_t cache=0;uint32_t out=0;
 assert(nx_spv_float_outputs(w,sizeof w/4)==0x80000000u);allocs=0;
 for(int i=0;i<10000;i++){assert(nx_spv_float_outputs_cached(&cache,w,sizeof w/4,&out)&&out==0x80000000u);}
 printf("10000 requests: %u allocations\n",allocs);assert(allocs==2);
 uint64_t empty=0;uint32_t z[]={0x07230203,0x10000,0,1,0};
 assert(nx_spv_float_outputs_cached(&empty,z,5,&out)&&!out);unsigned before=allocs;
 assert(nx_spv_float_outputs_cached(&empty,NULL,0,&out)&&!out&&allocs==before);
 uint64_t retry=0;fail_at=allocs+2;assert(!nx_spv_float_outputs_cached(&retry,w,sizeof w/4,&out)&&!retry);
 assert(nx_spv_float_outputs_cached(&retry,w,sizeof w/4,&out)&&out==0x80000000u);
 uint64_t bad=0;uint32_t malformed[]={0x07230203,0x10000,0,1,0,0};assert(!nx_spv_float_outputs_cached(&bad,malformed,6,&out)&&!bad);
 assert(!nx_spv_float_outputs_cached(&bad,NULL,0,&out)&&!bad);
 puts("high-bit mask, cached zero, failed allocation retry, malformed input PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all","-I",str(A),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_variant_fails_closed_before_lookup(self):
        s=(A/"gfx_vk_shader.c").read_text().split("static VkShaderModule vk_shader_module_(",1)[1]
        guard="if (!nx_spv_float_outputs_cached(&s->float_outputs_cache,s->spv,s->nspv,&fm)) return VK_NULL_HANDLE;"
        self.assertLess(s.index(guard),s.index("shader_variant_find("))
