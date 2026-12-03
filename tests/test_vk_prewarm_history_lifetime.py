"""Graphics prewarm history is a temporary input, not a resident cache."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class PrewarmHistoryLifetime(unittest.TestCase):
    def test_production_start_and_worker_ownership(self):
        s=(A/'gfx_vk_exec.c').read_text()
        body=s[s.index('static pkey *g_pw;'):s.index('// ---- what each thread is building')]
        code=r'''
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <sys/resource.h>
#define VKLOG(...) ((void)0)
#define PIPE_MAGIC 0x32455050u
#define SP_BILINEAR 1
#define VK_PIPE_BUILDING 2
#define VK_PIPE_FAILED 1
typedef void *VkPipeline,*VkDescriptorSetLayout,*VkPipelineLayout;
typedef struct {uint64_t key[3];unsigned nattr,nbind,ncol,alt,guest_filter,raster_discard;} pkey;
typedef struct {int set;VkDescriptorSetLayout dsl;} vkshader_t;
static struct {int has_independent_blend,dev;} V;
static int g_pipes,g_prewarm_admission;
static pthread_mutex_t g_pipe_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pipe_ready=PTHREAD_COND_INITIALIZER;
static FILE *g_prec;
static unsigned frees,creates,waits,releases,builds;
static int mode;
static void *owned;
static void *(*worker)(void *);
static int fake_create(pthread_t *t,const pthread_attr_t *a,void *(*f)(void *),void *arg) {
    (void)t;(void)a;assert(!arg);++creates;
    if(mode==2)return 11;
    worker=f;return 0;
}
static void tracked_free(void *p){if(p){assert(p==owned);owned=NULL;++frees;free(p);}}
static FILE *vk_graphics_history_open(const char *p,const char *l,uint32_t m,uint32_t n,void **out,size_t *count){
    assert(p&&l&&m==PIPE_MAGIC&&n==sizeof(pkey));
    *count=mode==3?0:4;*out=NULL;
    if(*count){
        pkey *k=calloc(*count,sizeof *k);assert(k);
        k[0].ncol=9; // invalid record
        k[1].key[0]=1; // already available
        k[2].key[0]=2; // demand wins reservation
        k[3].key[0]=3; // compile
        owned=*out=k;
    }
    return tmpfile();
}
static void vk_pkey_normalize(pkey *k,int x){(void)k;(void)x;}
static void *nvn_hm_get(int *h,const pkey *k){(void)h;return k->key[0]==1?(void*)3:NULL;}
static void prewarm_wait(void){++waits;}
static int vk_pipe_reserve_locked(int *h,const pkey *k,int a){(void)h;(void)a;return k->key[0]!=2;}
static void vk_prewarm_release(int *g){(void)g;++releases;}
static vkshader_t *vk_shader(uint64_t k,int s){static vkshader_t v;assert(k==3&&s==0);return &v;}
static VkPipelineLayout vk_pipeline_layout(VkDescriptorSetLayout *l,int n){assert(l&&n==1);return (void*)4;}
static VkPipeline build_pipeline(const pkey *k,VkPipelineLayout l,vkshader_t *const stg[3]){assert(k->key[0]==3&&l&&stg[0]);++builds;return (void*)5;}
static int vk_pipe_finish_locked(int *h,const pkey *k,pthread_cond_t *c,int a,VkPipeline p,int spec){
    (void)h;(void)c;assert(k->key[0]==3&&a==VK_PIPE_BUILDING&&p&&spec);return 1;
}
static void vkDestroyPipeline(int d,VkPipeline p,void *a){(void)d;(void)p;(void)a;abort();}
#define pthread_create fake_create
#define free tracked_free
'''+body+r'''
#undef pthread_create
#undef free
int main(int argc,char **argv){
    assert(argc==2);mode=atoi(argv[1]);
    assert(!setenv("DM_ROOT","/tmp",1));unsetenv("DM_VK_PCACHE_DIR");unsetenv("DM_VK_NOPREWARM");
    if(mode==1)assert(!setenv("DM_VK_NOPREWARM","1",1));
    prewarm_start();assert(g_prec);
    if(mode==0){
        assert(worker&&creates==1&&owned&&!frees);
        worker(NULL);
        assert(waits==2&&releases==2&&builds==1);
    } else {
        assert(!worker&&creates==(unsigned)(mode==2));
    }
    assert(!owned&&frees==(unsigned)(mode!=3)&&!g_pw);
    fclose(g_prec);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',str(p),'-o',str(exe)],check=True)
            for mode in range(4):
                with self.subTest(mode=mode):
                    subprocess.run([str(exe),str(mode)],check=True,timeout=10)
