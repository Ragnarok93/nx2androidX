"""Compute history warmup yields to persistence under sustained pressure."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class ComputeWarmAdmission(unittest.TestCase):
    def test_production_admission(self):
        s=(A/'gfx_vk_exec.c').read_text()
        start=s.index('static int compute_warm_key(')
        body=s[start:s.index('static void compute_history(',start)]
        code=r'''
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <pthread.h>
#include <string.h>
#include <assert.h>
#include <time.h>
typedef void *VkPipeline;
typedef struct {int ignored;} vkshader_t;
static int g_cpipes,g_prewarm_admission,g_cpipe_demand,g_cpipe_warming;
static uint64_t g_cpipe_demand_key[4],g_cpipe_warm_key[4];
static pthread_mutex_t g_cpipe_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cpipe_ready=PTHREAD_COND_INITIALIZER;
static int cached,permit,checks,sleeps,releases,builds,fail,arrive;
static void *nvn_hm_get(int *map,const void *key){(void)map;(void)key;return cached?(void*)4:NULL;}
static void nvn_hm_put(int *map,const void *key,void *value){(void)map;(void)key;assert(value==(void*)4);cached=1;}
static uint64_t tnow(void){return 100;}
static uint64_t dm_front_lifecycle_epoch(void){return 0;}
static int vk_prewarm_try(int *g,uint64_t now,uint64_t epoch){(void)g;(void)now;(void)epoch;++checks;return permit;}
static void vk_prewarm_release(int *g){(void)g;++releases;}
static int fake_sleep(const struct timespec *t,struct timespec *r){
    (void)r;assert(t->tv_sec==0&&t->tv_nsec==20000000);
    ++sleeps;if(arrive)cached=1;return 0;
}
static vkshader_t *vk_shader(uint64_t key,int stage){static vkshader_t sh;assert(key==9&&stage==5);return &sh;}
static VkPipeline compute_build(vkshader_t *cs,uint64_t um,uint64_t im,uint64_t r32){
    assert(cs&&um==2&&im==4&&r32==8&&g_cpipe_warming);++builds;
    return fail?(void*)1:(void*)4;
}
#define nanosleep fake_sleep
'''+body+r'''
#undef nanosleep
int main(void){
    uint64_t ck[4]={9,2,4,8};
    cached=1;assert(!compute_warm_key(ck,1)&&!checks&&!sleeps);
    cached=0;g_cpipe_demand=1;memcpy(g_cpipe_demand_key,ck,sizeof ck);
    assert(!compute_warm_key(ck,1)&&!checks&&!sleeps);g_cpipe_demand=0;
    assert(compute_warm_key(ck,1)==-1&&checks==101&&sleeps==100);
    assert(!g_cpipe_warming&&!builds&&!releases);
    checks=sleeps=0;arrive=1;
    assert(!compute_warm_key(ck,0)&&checks==1&&sleeps==1);
    arrive=cached=0;permit=1;fail=1;
    assert(!compute_warm_key(ck,1)&&!cached&&!g_cpipe_warming&&releases==1&&builds==1);
    fail=0;assert(compute_warm_key(ck,1)==1&&cached&&!g_cpipe_warming&&releases==2&&builds==2);
    assert(!compute_warm_key(ck,1)&&releases==2&&builds==2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_history_preserves_uncompiled_records_and_enters_writer(self):
        s=(A/'gfx_vk_exec.c').read_text()
        body=s[s.index('static void compute_history('):s.index('static void *compute_warm(')]
        self.assertIn('if (result<0) {deferred=1;break;}',body)
        self.assertIn('i < n && !deferred',body)
        self.assertIn('if (result<0) break;',body)
        self.assertIn('vk_compute_history_observe(known, &n',body)
        self.assertIn('vk_compute_history_save(path, known, n)',body)
