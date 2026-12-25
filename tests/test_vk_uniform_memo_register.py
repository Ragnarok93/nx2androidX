"""Revalidate only changed uniform bindings; keep full deferred-write and resource guards."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]

class UniformMemoRegister(unittest.TestCase):
    def test_selective_revalidation(self):
        source = (ROOT / "nxnative/dm/android/gfx_vk_exec.c").read_text()
        start = source.index("static int set_memo_get(")
        memo = next(line for line in source.splitlines() if line.endswith("} set_memo_t;"))
        fn = source[start:source.index("\n}", start)+2]
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "gfx_vk_ubd_changes.h"
#define MEMO_CB 16
typedef struct {int reg;} dmsv_bind;
typedef struct {int ndyn; dmsv_bind b[16];} vkshader_t;
typedef struct {uint64_t buffer,offset,range;} VkDescriptorBufferInfo;
typedef uint64_t VkDescriptorSet;
''' + memo + r'''
#include "../gfx/nvn/gfx_vk_resolution_raster.h"
static nx_rs_raster g_rs_raster;
static int rs_scene_active, g_rs_pass_scaled;
static set_memo_t g_smemo[3];
static uint64_t g_guest_clear_revision,g_set_epoch=1,g_bind_gen[6],g_tex_gen,g_samp_gen,g_ubo_gen[6],g_ubd_gen,g_ubo_reg_gen[6][16];
static uint64_t g_num_um,g_num_im,g_num_r32;
static uint32_t g_draw_binst,pool;
static unsigned calls;
typedef struct {uint64_t addr,size;} p_bind_buf;
static struct {p_bind_buf ubo[6][16];} S;
static vk_ubd_changes changes;
static int direct_result[16];
static int vk_ubd_range_unchanged(uint64_t prior,uint64_t a,uint64_t n){return vk_ubd_changes_disjoint(&changes,prior,g_ubd_gen,a,n);}
static VkDescriptorBufferInfo current[16];
static uint32_t vk_pool_gen(void){return pool;}
static int cbuf_desc(int st,const vkshader_t *s,const dmsv_bind *b,VkDescriptorBufferInfo *d){(void)st;(void)s;++calls;*d=current[b->reg];return direct_result[b->reg]?2:1;}
''' + fn + r'''
static void change(int r,uint64_t off){current[r].offset=off;++g_ubo_gen[0];++g_ubo_reg_gen[0][r];}
int main(void){
    vkshader_t s={.ndyn=8};set_memo_t *m=&g_smemo[0];m->s=&s;m->epoch=1;m->ncb=8;
    for(int i=0;i<8;i++){s.b[i].reg=i;m->ci[i]=m->cpos[i]=i;current[i]=(VkDescriptorBufferInfo){1,(uint64_t)i*256,128};m->cd[i]=current[i];m->dofs[i]=current[i].offset;}
    uint32_t dofs[96];assert(set_memo_get(0,&s,dofs)&&calls==0);
    change(2,4096);assert(set_memo_get(0,&s,dofs)&&dofs[2]==4096);assert(calls==1);
    change(10,8192);assert(set_memo_get(0,&s,dofs)&&calls==1);
    ++g_ubd_gen;assert(set_memo_get(0,&s,dofs)&&calls==9);
    change(3,2048);current[3].range=256;assert(!set_memo_get(0,&s,dofs));assert(calls==10);
    current[3].range=128;assert(set_memo_get(0,&s,dofs)&&dofs[3]==2048&&calls==11);
    m->cpos[4]=0xff;change(4,5120);assert(!set_memo_get(0,&s,dofs));assert(calls==12);
    current[4].offset=m->cd[4].offset;assert(set_memo_get(0,&s,dofs));assert(calls==13);
    g_ubd_gen=10;m->ubd=10;
    for(int i=0;i<8;i++){S.ubo[0][i]=(p_bind_buf){1000+(uint64_t)i*256,128};direct_result[i]=1;m->direct[i]=1;}
    m->direct[1]=direct_result[1]=0;
    vk_ubd_change_record(&changes,++g_ubd_gen,9000,16);
    assert(set_memo_get(0,&s,dofs)&&calls==14);
    vk_ubd_change_record(&changes,++g_ubd_gen,1000,16);
    assert(set_memo_get(0,&s,dofs)&&calls==16);
    ++g_ubd_gen;
    assert(set_memo_get(0,&s,dofs)&&calls==24);
    uint32_t saved=m->dofs[0];
    change(0,8192);change(7,16384);current[7].range=256;
    assert(!set_memo_get(0,&s,dofs)&&m->dofs[0]==saved);
    current[7].range=128;
    assert(set_memo_get(0,&s,dofs)&&dofs[0]==8192&&dofs[7]==16384);
    unsigned prior_calls=calls;
    m->clear_revision=g_guest_clear_revision=7;
    assert(set_memo_get(0,&s,dofs)&&calls==prior_calls);
    ++g_guest_clear_revision;
    assert(!set_memo_get(0,&s,dofs)&&calls==prior_calls);
    m->clear_revision=0;
    assert(set_memo_get(0,&s,dofs)&&calls==prior_calls);
    // Only the fragment support buffer depends on private raster scale.
    // A cache miss must not publish new state until the rebuild succeeds.
    set_memo_t *frag=&g_smemo[1];
    *frag=(set_memo_t){.s=&s,.epoch=g_set_epoch,.scene_scale=1.0f,.dofs={128}};
    assert(set_memo_get(1,&s,dofs) && dofs[0]==128);
    rs_scene_active=g_rs_pass_scaled=1;
    for(unsigned pct=75;pct<=200;pct+=5) {
        g_rs_raster.scale=pct/100.0f;
        assert(!set_memo_get(1,&s,dofs));
        assert(set_memo_get(0,&s,dofs) && dofs[0]==8192 && calls==prior_calls);
        frag->scene_scale=g_rs_raster.scale;
        assert(set_memo_get(1,&s,dofs) && dofs[0]==128);
    }
    g_rs_pass_scaled=0; // native feedback isolation, still private
    assert(!set_memo_get(1,&s,dofs));
    frag->scene_scale=1.0f;
    assert(set_memo_get(1,&s,dofs) && calls==prior_calls);
    rs_scene_active=0;
    assert(set_memo_get(1,&s,dofs));
    ++pool;assert(!set_memo_get(0,&s,dofs)&&calls==prior_calls);
    (void)g_ubo_reg_gen;puts("selective uniform binding validation PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror",
                            "-fsanitize=undefined","-fno-sanitize-recover=all","-I",str(ROOT/"nxnative/dm/android"),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_bind_and_publication_wiring(self):
        source = (ROOT / "nxnative/dm/android/gfx_vk_exec.c").read_text()
        self.assertIn("S.ubo[b->stage][b->index] = *b; g_ubo_gen[b->stage]++; g_ubo_reg_gen[b->stage][b->index]++;",source)
        build = source.split("if (memo) { set_memo_t *m = &g_smemo[st];",1)[1].split("return set;",1)[0]
        self.assertIn("unsigned reg = (unsigned)s->b[mci[c]].reg;",build)
        self.assertIn("m->crev[c] = reg < 16 ? g_ubo_reg_gen[st][reg] : 0;",build)
