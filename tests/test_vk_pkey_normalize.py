"""Normalize inactive Vulkan pipeline state without losing enabled state or old history."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / 'nxnative/dm/android'


class VkPkeyNormalize(unittest.TestCase):
    def test_actual_key_layout_and_normalization(self):
        src = (ANDROID / 'gfx_vk_exec.c').read_text()
        start = src.index('typedef struct {\n    uint64_t key[3];')
        stop = src.index('} pkey;', start) + len('} pkey;')
        code = '#include <stdint.h>\n#include <string.h>\n#include <assert.h>\n' + src[start:stop] + r'''
#include "gfx_vk_pkey_normalize.h"
typedef uintptr_t VkPipeline;
#include "gfx_vk_pkey_memo.h"
static VkPipeline vk_pkey_memo_get(vk_pkey_memo *memo,const pkey *key) {
    const vk_pkey_memo_entry *e=vk_pkey_memo_find(memo,key);
    return e ? e->pipeline : 0;
}
int main(void) {
    vk_pkey_memo memo = {0};
    pkey x = {0}, y = {0};
    x.key[0]=123; x.key[1]=456; x.ncol=1; x.cfmt[0]=37;
    y=x; y.bl[0].eq=7; // same short hash, unequal full key
    assert(!vk_pkey_memo_get(&memo, &x));
    vk_pkey_memo_put(&memo, &x, 42);
    assert(vk_pkey_memo_get(&memo, &x)==42);
    assert(!vk_pkey_memo_get(&memo, &y));
    vk_pkey_memo_put(&memo, &y, 43);
    assert(vk_pkey_memo_get(&memo, &y)==43);
    // Real state variants with identical short hashes alternate without
    // thrashing the replay-local memo or visiting the shared pipeline map.
    for (int i=0;i<512;i++) {
        assert(vk_pkey_memo_get(&memo,&x)==42);
        assert(vk_pkey_memo_get(&memo,&y)==43);
    }
    pkey z=x; z.bl[0].eq=8;
    assert(!vk_pkey_memo_get(&memo,&z));
    // x is least recently used; z must not evict the just-used y.
    vk_pkey_memo_put(&memo,&z,44);
    assert(!vk_pkey_memo_get(&memo,&x));
    assert(vk_pkey_memo_get(&memo,&y)==43);
    assert(vk_pkey_memo_get(&memo,&z)==44);
    vk_pkey_memo_put(&memo,&y,45);
    assert(vk_pkey_memo_get(&memo,&y)==45);
    assert(vk_pkey_memo_get(&memo,&z)==44);
    vk_pkey_memo_put(&memo, &x, 42);
    assert(vk_pkey_memo_get(&memo, &x)==42);
    assert(vk_pkey_memo_get(&memo, &z)==44);
    assert(!vk_pkey_memo_get(&memo,&y));
    y=x; y.key[1]=999;
    assert(!vk_pkey_memo_get(&memo, &y));
    assert(!vk_pkey_memo_get(&memo, &(pkey){0}));
    // Cycle through actual fixed-state variants of the same shader pair.
    // Three of these keys necessarily evicted one another under the old hash.
    vk_pkey_memo states = {0};
    pkey variants[8];
    for (unsigned i=0;i<8;i++) {
        variants[i]=x;
        variants[i].dt=1;
        variants[i].df=i;
        const vk_pkey_memo_entry *e=vk_pkey_memo_put(&states,&variants[i],100+i);
        assert(e==vk_pkey_memo_find(&states,&variants[i]) && e->pipeline==100+i);
    }
    for (unsigned repeat=0;repeat<100;repeat++)
        for (unsigned i=0;i<8;i++) assert(vk_pkey_memo_get(&states,&variants[i])==100+i);
    pkey a = {0};
    a.ncol = 3; a.cfmt[0] = 37; a.cfmt[2] = 37; a.dfmt = 129;
    a.wmask[0] = 15; a.wmask[2] = 3; a.blend_en = 4;
    a.bl[2].src = 2; a.bl[2].dst = 1; a.bl[2].eq = 1;
    pkey b = a;
    b.dw=1; b.df=3; b.sf[0]=4; b.sfail[1]=3; b.szfail[0]=2; b.szpass[1]=7;
    b.logic_op=3; b.wmask[1]=15; b.blend_en|=2; b.bl[1].src=4; b.bl[0].dst=2;
    vk_pkey_normalize(&a, 1); vk_pkey_normalize(&b, 1);
    assert(!memcmp(&a,&b,sizeof a));
    assert(a.dfmt==129 && a.cfmt[0]==37 && a.cfmt[2]==37 && a.wmask[0]==15 && a.wmask[2]==3 && a.blend_en==4 && a.bl[2].src==2);
    b=a; vk_pkey_normalize(&b, 1); assert(!memcmp(&a,&b,sizeof a));
    b=a; b.dt=1; b.dw=1; b.df=3; b.st=1; b.sf[0]=4; b.sfail[1]=3; b.logic_en=1; b.logic_op=3;
    pkey c=b; vk_pkey_normalize(&b, 1); assert(!memcmp(&b,&c,sizeof b));
    b=a; b.debug_mode=4; b.dw=1; b.bl[0].dst=2; c=b; vk_pkey_normalize(&b, 1); assert(!memcmp(&b,&c,sizeof b));
    b=a; b.dual=1; b.wmask[1]=15; b.blend_en|=2; b.bl[1].src=4; c=b; vk_pkey_normalize(&b, 1); assert(!memcmp(&b,&c,sizeof b));
    b=a; b.wmask[1]=15; b.blend_en|=2; b.bl[1].src=4; c=b; vk_pkey_normalize(&b, 0); assert(!memcmp(&b,&c,sizeof b));
    b=a; b.ncol=9; c=b; vk_pkey_normalize(&b, 1); assert(!memcmp(&b,&c,sizeof b));
    // Disabled attachments may retain old secondary factors in historical
    // keys and dual/debug keys (which deliberately skip normalization).
    b=a; b.bl[0].src=0x10; b.bl[0].dsta=0x13;
    assert(!vk_pkey_secondary_blend(&b,0));
    b.blend_en|=1;
    assert(vk_pkey_secondary_blend(&b,0));
    b.bl[0].src=2; b.bl[0].dsta=1;
    assert(!vk_pkey_secondary_blend(&b,0));
    b.bl[2].srca=0x12;assert(vk_pkey_secondary_blend(&b,2));
    b.blend_en&=~4u;assert(!vk_pkey_secondary_blend(&b,2));
    assert(!vk_pkey_secondary_blend(&b,8));
    b=a; b.key[0]=42; b.fdz=1; b.guest_filter=1; b.bias_en=1; b.depth_clamp=2; c=b; vk_pkey_normalize(&b, 1); assert(!memcmp(&b,&c,sizeof b));
    // The fragment stage is omitted from both live and prewarm layouts
    // under static rasterizer discard. Its inactive identity cannot split keys.
    pkey discard={0}; discard.key[0]=11; discard.key[2]=33;
    discard.ncol=1; discard.cfmt[0]=37; discard.samples=1;
    discard.raster_discard=1; discard.um[0]=3; discard.im[2]=4;
    discard.r32[0]=9; discard.dt=1; discard.dw=1; discard.df=5;
    discard.st=1; discard.sf[0]=discard.sf[1]=4;
    vk_pkey_normalize(&discard,1);
    for(unsigned i=1;i<=10000;i++) {
        b=discard; b.key[1]=i; b.um[1]=i*2; b.im[1]=i*3;
        b.r32[1]=i*4; b.fdz=i&1;
        vk_pkey_normalize(&b,1); assert(!memcmp(&discard,&b,sizeof b));
    }
    b=discard; b.raster_discard=0; b.key[1]=42; b.um[1]=9; b.fdz=1;
    c=b; vk_pkey_normalize(&b,1); assert(!memcmp(&b,&c,sizeof b));
    for(int i=0;i<3;i++) {
        b=discard; b.key[1]=42; b.um[1]=9; b.fdz=1;
        if(i==0)b.debug_mode=1;
        if(i==1)b.dual=1;
        if(i==2)b.guest_filter=1;
        c=b; vk_pkey_normalize(&b,1); assert(!memcmp(&b,&c,sizeof b));
    }
    b=discard;b.key[0]=42;vk_pkey_normalize(&b,1);assert(memcmp(&b,&discard,sizeof b));
    b=discard;b.key[2]=42;vk_pkey_normalize(&b,1);assert(memcmp(&b,&discard,sizeof b));
    b=discard;b.im[2]=42;vk_pkey_normalize(&b,1);assert(memcmp(&b,&discard,sizeof b));
    b=discard;b.cfmt[0]=44;vk_pkey_normalize(&b,1);assert(memcmp(&b,&discard,sizeof b));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(code)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-I', str(ANDROID),
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)

    def test_both_live_and_historical_paths_use_normalized_key(self):
        src = (ANDROID / 'gfx_vk_exec.c').read_text()
        prewarm = src.split('static void *prewarm_thread(void *arg) {', 1)[1]
        self.assertLess(prewarm.index('vk_pkey_normalize(k, V.has_independent_blend)'),
                        prewarm.index('nvn_hm_get(&g_pipes, k)'))
        live = src.split('vk_pkey_normalize(&k, V.has_independent_blend);', 1)[1]
        self.assertIn('graphics_pipeline(&k, guest_layout)', live)
        self.assertIn('graphics_pipeline(&k, layout)', live)
        core = (ANDROID / 'gfx_vk_core.c').read_text()
        self.assertIn('V.has_independent_blend = ff.features.independentBlend;', core)
