"""Dual-source lowering must never substitute an unindexed fragment module."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
A=ROOT/'nxnative/dm/android'

class DualSource(unittest.TestCase):
    def test_real_lowering_and_failures(self):
        s=(A/'gfx_vk_shader.c').read_text()
        code=r'''
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
static int fail;
static void *mock_calloc(size_t n,size_t sz){return fail==1?NULL:calloc(n,sz);}
static void *mock_malloc(size_t n){return fail==2?NULL:malloc(n);}
#define calloc mock_calloc
#define malloc mock_malloc
'''+s[s.index('static uint32_t *spv_dual('):s.index('// Shader objects live')]+r'''
#define OP(n,op) (((n)<<16)|(op))
int main(void){
    uint32_t w[]={0x07230203,0x10000,0,32,0,
        OP(4,71),7,30,0,OP(4,71),8,30,1,
        OP(4,59),3,7,3,OP(4,59),3,8,3,
        OP(5,54),1,10,0,2,OP(1,56)};
    const uint32_t n=sizeof w/sizeof w[0];uint32_t out=0;
    uint32_t *p=spv_dual(w,n,&out);
    assert(p&&out==n+4&&p[12]==0&&p[13]==OP(4,71)&&p[14]==8&&p[15]==32&&p[16]==1);
    assert(!memcmp(p+17,w+13,(n-13)*4));free(p);
    for(fail=1;fail<=2;fail++){out=9;assert(!spv_dual(w,n,&out)&&!out);}
    fail=0;assert(!spv_dual(w,4,&out));assert(!spv_dual(NULL,n,&out));
    w[12]=2;assert(!spv_dual(w,n,&out));w[12]=1;
    w[8]=1;assert(!spv_dual(w,n,&out));w[8]=0;
    w[n-1]=OP(2,56);assert(!spv_dual(w,n,&out));w[n-1]=OP(1,56);
    w[3]=8;assert(!spv_dual(w,n,&out));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-type-limits','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_production_admission(self):
        s=(A/'gfx_vk_shader.c').read_text()
        self.assertIn('VkShaderModule m = required ? VK_NULL_HANDLE : s->mod;',s)
        self.assertIn('m = required ? VK_NULL_HANDLE : s->mod',s)
        self.assertIn('if (!s->spv) return (typed || dual || fu || fi || position) ? VK_NULL_HANDLE : s->mod;',s)
        e=(A/'gfx_vk_exec.c').read_text().split('static VkPipeline build_pipeline(const pkey *k, VkPipelineLayout layout, vkshader_t *const stg_in[3]) {',1)[1]
        self.assertLess(e.index('!V.has_dual_src_blend'),e.index('vkCreateGraphicsPipelines'))
        self.assertIn('i!=0 || !k->dual',e)
        self.assertIn('if (vk_pkey_secondary_blend(k,i) &&',e)
        self.assertIn('int blend = ((k->blend_en >> i) & 1) && !(flat & 4);',e)
        self.assertIn('if (!blend) cba[i] = (VkPipelineColorBlendAttachmentState){VK_FALSE,',e)
        self.assertIn('else cba[i] = (VkPipelineColorBlendAttachmentState){VK_TRUE, bfac(k->bl[i].src)',e)
        self.assertIn('V.has_dual_src_blend = en.dualSrcBlend;', (A/'gfx_vk_core.c').read_text())
