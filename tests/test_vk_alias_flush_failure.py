"""Deferred aliases must reject stale consumers and allow independent retries."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class AliasFlushFailure(unittest.TestCase):
    def test_deferred_flush_and_retry(self):
        s=(A/'gfx_vk_tex.c').read_text()
        a=s.index('int vk_tex_bc_alias_flush(VkCommandBuffer cb) {')
        flush=s[a:s.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>
#include <assert.h>
#include <stdio.h>
typedef int VkCommandBuffer;
typedef struct vkimg {int novl,plain_alias_pending,fail,stale,copies;unsigned wseq;struct vkimg *ovl[2];} vkimg_t;
static vkimg_t imgs[4],*vals[8];
static struct {unsigned cap;vkimg_t **vals;} g_by_key={8,vals};
static struct {unsigned full,n,slots[8];} g_alias_slots;
static int g_bc_alias_pending,visits;
static pthread_mutex_t g_img_mu=PTHREAD_MUTEX_INITIALIZER;
static void alias_slots_prepare(void){++visits;}
static int bc_alias_stale(vkimg_t *p,vkimg_t *d){(void)p;(void)d;return 0;}
static void bc_alias_copy_locked(int cb,vkimg_t *s,vkimg_t *d){(void)cb;(void)s;(void)d;assert(0);}
static vkimg_t *plain_alias_find_locked(vkimg_t *d){return d->stale?d->ovl[0]:NULL;}
static int plain_alias_copy_locked(int cb,vkimg_t *s,vkimg_t *d){assert(cb==1);if(!s)return 1;if(d->fail)return 0;d->stale=0;d->copies++;return 1;}
'''+flush+r'''
int main(void){unsigned checks=0;for(unsigned full=0;full<2;full++)for(unsigned req=0;req<16;req++)for(unsigned stale=0;stale<16;stale++)for(unsigned fail=0;fail<16;fail++){
 g_alias_slots.full=full;g_alias_slots.n=4;for(unsigned i=0;i<4;i++){imgs[i]=(vkimg_t){.novl=1,.plain_alias_pending=!!(req&(1u<<i)),.stale=!!(stale&(1u<<i)),.fail=!!(fail&(1u<<i)),.ovl={&imgs[(i+1)%4]}};vals[2*i]=&imgs[i];g_alias_slots.slots[i]=2*i;}
 g_bc_alias_pending=!!req;visits=0;
 assert(vk_tex_bc_alias_flush(1)==!(req&stale&fail));assert(!g_bc_alias_pending&&visits==!!req);
 for(unsigned i=0;i<4;i++){assert(!imgs[i].plain_alias_pending);assert(imgs[i].copies==!!(req&stale&~fail&(1u<<i)));}
 unsigned retry=req&stale&fail;
 for(unsigned i=0;i<4;i++){imgs[i].plain_alias_pending=!!(retry&(1u<<i));imgs[i].fail=0;}
 g_bc_alias_pending=!!retry;assert(vk_tex_bc_alias_flush(1));
 for(unsigned i=0;i<4;i++)assert(imgs[i].copies==!!(req&stale&(1u<<i)));
 checks++;
 }printf("%u deferred flush, failure and retry combinations PASS\n",checks);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_consumers_gate_gpu_recording(self):
        s=(A/'gfx_vk_exec.c').read_text()
        a=s.index('if (!vk_tex_bc_alias_flush(vk_cmd()))')
        b=s.index('if (!begin_draw_pass())',a)
        self.assertIn('g_smemo[i].s=NULL',s[a:b])
        self.assertIn('return 0;',s[a:b])
        a=s.index('static void dispatch(const p_dispatch *d) {')
        b=s.index('VkPipeline p = compute_pipeline_lookup(cs);',a)
        self.assertIn('if (!vk_tex_bc_alias_flush(cb)) { g_compute_failed++; return; }',s[a:b])
