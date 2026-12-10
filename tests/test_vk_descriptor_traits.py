"""Cache immutable shader reflection classifications without relaxing write tracking."""
import subprocess,tempfile,unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
class DescriptorTraits(unittest.TestCase):
    def test_classification_equivalence_and_cache(self):
        android=ROOT/'nxnative/dm/android'
        src=(android/'gfx_vk.h').read_text()
        reflection='\n'.join(x for x in src.splitlines() if x.startswith(('enum { RK_SUPPORT,','enum { RD_UBO,','enum { RS_NONE,','typedef struct __attribute__((packed)) { uint8_t kind, desc,')))
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
'''+reflection+r'''
#ifdef HAVE_TRAITS
#include "gfx_vk_descriptor_traits.h"
static unsigned reference(const dmsv_bind *b,int n){
    int dyn=0,unknown=0,memo=1,ncb=0,cpu=0,texel=0,alias=0;
    for(int i=0;i<n;i++){
        const int k=b[i].kind,d=b[i].desc;
        if(k==RK_TEXD||k==RK_SAMPD)dyn=1;
        alias|=k==RK_TEX||k==RK_TEX_C2A||k==RK_TEX_UBO||k==RK_TEXD||k==RK_IMG||k==RK_IMG_UBO||k>RK_SAMPD||d==RD_SAMPLED||d==RD_IMAGE||d==RD_STORAGE||d>RD_SAMPLER;
        if(k==RK_SBUF||k==RK_SBUF_UBO||k==RK_IMG||k==RK_IMG_UBO||k==RK_IMG_TBUF)unknown=1;
        if(d!=RD_UBO&&d!=RD_SAMPLED&&d!=RD_TBUF&&d!=RD_IMAGE&&d!=RD_SAMPLER)unknown=1;
        ncb+=k==RK_CBUF;
        cpu|=k==RK_TEX_UBO||k==RK_TBUF_UBO||k==RK_IMG_UBO||k==RK_SBUF_UBO||b[i].samp==RS_UBO;
        texel|=k==RK_TBUF||k==RK_TBUF_UBO;
        memo&=k!=RK_IMG_TBUF&&k!=RK_TEXD&&k!=RK_SAMPD&&k!=RK_SBUF_UBO&&k!=RK_UBO_PTR&&k!=RK_TEX_UBO&&k!=RK_IMG_UBO&&k!=RK_TBUF_UBO&&b[i].samp!=RS_UBO&&i<256;
    }
    return VK_DESC_VALID|(dyn?VK_DESC_DYNAMIC:0)|(unknown?VK_DESC_WRITE_UNKNOWN:0)|(memo&&ncb<=16?VK_DESC_MEMO:0)|(cpu?32:0)|(texel?64:0)|(alias?128:0);
}
#endif
int main(void){
#ifndef HAVE_TRAITS
    fprintf(stderr,"immutable shader classifications are not cached\n");return 1;
#else
    dmsv_bind b[300]={0};
    for(unsigned k=0;k<256;k++)for(unsigned d=0;d<9;d++)for(unsigned s=0;s<6;s++){
        b[0].kind=k;b[0].desc=d;b[0].samp=s;unsigned cache=0;
        unsigned expected=reference(b,1);
        assert(vk_descriptor_traits_get(&cache,b,1)==expected&&cache==expected);
        // Reflection is immutable after shader publication: the cached path
        // must not touch the table again, even for an all-negative classification.
        assert(vk_descriptor_traits_get(&cache,NULL,1)==expected);
        for(unsigned p=0;p<3;p++)for(unsigned a=0;a<4;a++)for(unsigned w=0;w<4;w++)
            assert(vk_desc_alias_memo_allowed(cache,p,a,w)==!(p&&(a&w)&&(expected&128)));
    }
    for(int i=0;i<300;i++)b[i]=(dmsv_bind){.kind=RK_CBUF,.desc=RD_UBO};
    for(int n=0;n<=300;n++){unsigned cache=0;assert(vk_descriptor_traits_get(&cache,b,n)==reference(b,n));}
    uint32_t rng=1;
    for(int trial=0;trial<10000;trial++){
        rng=rng*1664525u+1013904223u;int n=rng%96;
        for(int i=0;i<n;i++){rng=rng*1664525u+1013904223u;b[i]=(dmsv_bind){.kind=(rng>>8)%18,.desc=(rng>>16)%8,.samp=(rng>>24)%5};}
        unsigned cache=0;assert(vk_descriptor_traits_get(&cache,b,n)==reference(b,n));
    }
    for(int i=0;i<96;i++)b[i]=(dmsv_bind){.kind=RK_CBUF,.desc=RD_UBO};
    unsigned cache=0;assert(!(vk_descriptor_traits_get(&cache,b,96)&96));
    for(int i=0;i<10000;i++)assert(!(vk_descriptor_traits_get(&cache,NULL,96)&96));
#endif
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(android),str(p),'-o',str(exe)]
            if (android/'gfx_vk_descriptor_traits.h').exists():cmd.append('-DHAVE_TRAITS')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)

    def test_preflight_wiring(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        ready=source.split('static void shader_cpu_ready(',1)[1].split('\n}',1)[0]
        snapshot=source.split('static void texel_snapshots(',1)[1].split('\n}',1)[0]
        self.assertLess(ready.index('VK_DESC_CPU_READY'),ready.index('for (int i'))
        self.assertLess(snapshot.index('have_snapshot = 0'),snapshot.index('VK_DESC_TEXEL_SNAPSHOT'))
        self.assertLess(snapshot.index('VK_DESC_TEXEL_SNAPSHOT'),snapshot.index('for (int i'))
        self.assertIn('vk_tbuf_snapshot(t, &direct)',snapshot)
        self.assertIn('uniform_ready(stage, b->reg',ready)
