"""Graphics prewarm history is a temporary input, not a resident cache."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class PrewarmHistoryLifetime(unittest.TestCase):
    def test_production_start_and_worker_ownership(self):
        s=(A/'gfx_vk_exec.c').read_text()
        body=s[s.index('static int g_pw_fd=-1;'):s.index('// ---- what each thread is building')]
        code=r'''
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <sys/resource.h>
#include <unistd.h>
#include <fcntl.h>
#define VKLOG(...) ((void)0)
#define PIPE_MAGIC 0x32455050u
#define SP_BILINEAR 1
#define VK_PIPE_BUILDING 2
#define VK_PIPE_FAILED 1
typedef void *VkPipeline,*VkDescriptorSetLayout,*VkPipelineLayout;
typedef struct {uint64_t key[3];unsigned nattr,nbind,ncol,alt,guest_filter,raster_discard,samples;} pkey;
typedef struct {int set;VkDescriptorSetLayout dsl;} vkshader_t;
static struct {int has_independent_blend,dev;} V;
static int g_pipes,g_prewarm_admission;
static pthread_mutex_t g_pipe_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pipe_ready=PTHREAD_COND_INITIALIZER;
static FILE *g_prec;
static char g_prec_path[1024];
static unsigned closes,creates,waits,releases,builds;
static int reader=-1;
static int mode;
static void *(*worker)(void *);
static int fake_create(pthread_t *t,const pthread_attr_t *a,void *(*f)(void *),void *arg) {
    (void)t;(void)a;assert(!arg);++creates;
    if(mode==2)return 11;
    worker=f;return 0;
}
static int tracked_dup(int fd){if(mode==4)return -1;reader=dup(fd);return reader;}
static int tracked_close(int fd){assert(fd==reader);++closes;return close(fd);}
static FILE *vk_graphics_history_open(const char *p,const char *l,uint32_t m,uint32_t n,void **out,size_t *count){
    assert(p&&l&&m==PIPE_MAGIC&&n==sizeof(pkey)&&!out);
    *count=mode==3?0:8;
    return tmpfile();
}
static int vk_graphics_history_read(int fd,uint32_t stride,size_t count,size_t index,void *out){
    assert(fd==reader&&stride==sizeof(pkey)&&count==8&&index<count);
    pkey *k=out;*k=(pkey){0};
    if(mode==5&&index==2)return 0;
    k->samples=1;k->key[0]=index;
    if(!index)k->ncol=9;
    if(index==4)k->samples=0;
    if(index==5)k->samples=3;
    if(index==6)k->samples=128;
    if(index==7)k->key[0]=0;
    return 1;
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
#define dup tracked_dup
#define close tracked_close
'''+body+r'''
#undef pthread_create
#undef dup
#undef close
int main(int argc,char **argv){
    assert(argc==2);mode=atoi(argv[1]);
    assert(!setenv("DM_ROOT","/tmp",1));unsetenv("DM_VK_PCACHE_DIR");unsetenv("DM_VK_NOPREWARM");
    if(mode==1)assert(!setenv("DM_VK_NOPREWARM","1",1));
    prewarm_start();assert(g_prec);
    if(mode==0||mode==5){
        assert(worker&&creates==1&&reader>=0&&!closes);
        worker(NULL);
        if(mode==0)assert(waits==2&&releases==2&&builds==1);
        else assert(!waits&&!releases&&!builds);
    } else {
        assert(!worker&&creates==(unsigned)(mode==2));
    }
    assert(closes==(unsigned)(mode==0||mode==2||mode==5)&&g_pw_fd==-1&&!g_pw_n);
    if(reader>=0)assert(fcntl(reader,F_GETFD)==-1);
    fclose(g_prec);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',str(p),'-o',str(exe)],check=True)
            for mode in range(6):
                with self.subTest(mode=mode):
                    subprocess.run([str(exe),str(mode)],check=True,timeout=10)
