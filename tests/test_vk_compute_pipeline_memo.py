"""Permanent compute variants avoid repeated registry locking, preserving prewarm ownership."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class ComputePipelineMemo(unittest.TestCase):
    def test_variant_identity_and_prewarm_handoff(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        a=source.index("static VkPipeline compute_pipeline_lookup(vkshader_t *cs) {")
        function=source[a:source.index("\n}",a)+2]
        code=r'''
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sched.h>
#include "nvn_hmap.h"
typedef void *VkPipeline;
typedef struct {uint64_t key;} vkshader_t;
static nvn_hmap g_cpipes={.klen=32};
static pthread_mutex_t g_cpipe_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cpipe_ready=PTHREAD_COND_INITIALIZER;
static uint64_t g_cpipe_warm_key[4],g_cpipe_demand_key[4];
static int g_cpipe_warming,g_cpipe_demand,g_prewarm_admission,g_prof_on=1;
static uint64_t g_compute_wait_ns,g_compute_compile_ns,g_prof_ns[8],g_tex_frame,g_num_um,g_num_im,g_num_r32;
static unsigned builds,records,starts,ends,demands;
static atomic_uint locks,waits;
static uint64_t tick(void){static uint64_t t;return ++t;}
static double tnow(void){return 1.0;}
static void vk_prewarm_demand_begin(int *a){(void)a;starts++;}
static void vk_prewarm_demand_end(int *a,double t){(void)a;(void)t;ends++;}
static void record_demand_pipeline(uint64_t elapsed){assert(elapsed);demands++;}
static void compute_record(const uint64_t ck[4],int slow){assert(ck[0]&&!slow);records++;}
static VkPipeline compute_build(vkshader_t *cs,uint64_t um,uint64_t im,uint64_t r32){assert(g_cpipe_demand&&g_cpipe_demand_key[0]==cs->key&&g_cpipe_demand_key[1]==um&&g_cpipe_demand_key[2]==im&&g_cpipe_demand_key[3]==r32);++builds;return cs->key==99?(void*)1:(void*)(uintptr_t)(10000+builds);}
#define VKLOG(...) do{if(g_tex_frame==UINT64_MAX)printf(__VA_ARGS__);}while(0)
static int count_lock(pthread_mutex_t *m){++locks;return pthread_mutex_lock(m);}
static int count_wait(pthread_cond_t *cv,pthread_mutex_t *m){++waits;return pthread_cond_wait(cv,m);}
#define pthread_mutex_lock count_lock
#define pthread_cond_wait count_wait
'''+function+r'''
#undef pthread_mutex_lock
#undef pthread_cond_wait
static void *publish(void *arg){(void)arg;while(!atomic_load(&waits))sched_yield();pthread_mutex_lock(&g_cpipe_mu);nvn_hm_put(&g_cpipes,g_cpipe_warm_key,(void*)888);g_cpipe_warming=0;pthread_cond_broadcast(&g_cpipe_ready);pthread_mutex_unlock(&g_cpipe_mu);return NULL;}
int main(void){
 vkshader_t cs={42};VkPipeline p=compute_pipeline_lookup(&cs);assert(p&&builds==1&&records==1&&starts==ends&&demands==1);
 unsigned start=locks;for(unsigned i=0;i<10000;i++)assert(compute_pipeline_lookup(&cs)==p);
 printf("repeated compute pipeline lookups=10000 global locks=%u\n",locks-start);fflush(stdout);if(locks!=start)return 6;
 g_num_um=1;VkPipeline p1=compute_pipeline_lookup(&cs);assert(p1!=p);g_num_im=2;VkPipeline p2=compute_pipeline_lookup(&cs);assert(p2!=p1);g_num_r32=4;VkPipeline p3=compute_pipeline_lookup(&cs);assert(p3!=p2);g_num_um=g_num_im=g_num_r32=0;assert(compute_pipeline_lookup(&cs)==p);
 vkshader_t fail={99};assert(compute_pipeline_lookup(&fail)==(void*)1);unsigned built=builds;assert(compute_pipeline_lookup(&fail)==(void*)1&&builds==built);
 uint64_t warmed[4]={73,0,0,0};nvn_hm_put(&g_cpipes,warmed,(void*)777);vkshader_t warm={73};assert(compute_pipeline_lookup(&warm)==(void*)777&&builds==built);
 vkshader_t inflight={74};g_cpipe_warming=1;g_cpipe_warm_key[0]=74;pthread_t worker;assert(!pthread_create(&worker,NULL,publish,NULL));assert(compute_pipeline_lookup(&inflight)==(void*)888);assert(!pthread_join(worker,NULL));assert(waits&&builds==built&&starts==ends&&g_compute_wait_ns);
 VkPipeline variants[256];for(unsigned i=0;i<256;i++){g_num_r32=i+100;variants[i]=compute_pipeline_lookup(&cs);}built=builds;for(unsigned i=0;i<256;i++){g_num_r32=i+100;assert(compute_pipeline_lookup(&cs)==variants[i]);}assert(builds==built&&starts==ends);
 puts("compute pipeline memo exact variants, collision, failed build and prewarm handoff PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c=Path(tmp)/"case.c";c.write_text(code);exe=c.with_suffix("")
            subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Werror","-pthread",
                            "-I",str(ROOT/"nxnative/dm/gfx/nvn"),str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
