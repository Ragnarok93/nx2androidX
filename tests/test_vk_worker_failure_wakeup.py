"""Fatal replay must wake empty queue workers without retiring pending work."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class WorkerFailureWakeup(unittest.TestCase):
    def test_worker_failure_and_retention(self):
        s=(A/'gfx_vk_core.c').read_text()
        a=s.index('static _Atomic int g_replay_failure;')
        latch=s[a:s.index('static int wait_fence(uint64_t f) {',a)]
        a=s.index('static void replay_wake_workers(void) {')
        wake=s[a:s.index('\n}',a)+2]
        workers=[]
        for i,(head,mu) in enumerate((('g_ch','g_cmu'),('g_rh','g_cmu'),('g_df.head','g_df_mu'))):
            a=s.index('        while (!'+head+' && !vk_replay_failure())')
            b=s.index('break; }',a)+len('break; }')
            wait=s[a:b]
            workers.append('static void *worker'+str(i)+'(void *arg){(void)arg;for(;;){pthread_mutex_lock(&'+mu+');entered['+str(i)+']=1;\n'+wait+'\nprocessed['+str(i)+']++;pthread_mutex_unlock(&'+mu+');break;}return NULL;}\n')
        code=r'''
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#define VK_SUCCESS 0
#define VK_TIMEOUT 2
#define VK_ERROR_DEVICE_LOST -4
typedef int VkResult;
static pthread_mutex_t g_done_mu=PTHREAD_MUTEX_INITIALIZER,g_cmu=PTHREAD_MUTEX_INITIALIZER,g_df_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_done_cv=PTHREAD_COND_INITIALIZER,g_guest_done_cv=PTHREAD_COND_INITIALIZER,g_slot_ready_cv=PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_ccv=PTHREAD_COND_INITIALIZER,g_rcv=PTHREAD_COND_INITIALIZER,g_df_cv=PTHREAD_COND_INITIALIZER;
static unsigned logs;
#define VKLOG(fmt,source,result) ((void)(fmt),(void)(source),(void)(result),(void)++logs)
'''+latch+wake+r'''
static unsigned entered[3],processed[3],g_ch,g_rh;
static struct {unsigned head;} g_df;
'''+''.join(workers)+r'''
int main(void){unsigned cases=0;void *(*fn[3])(void *)={worker0,worker1,worker2};
 for(unsigned mask=0;mask<8;mask++)for(unsigned early=0;early<2;early++)for(unsigned iter=0;iter<16;iter++){
  pthread_t t[3];atomic_store(&g_replay_failure,0);logs=0;
  for(unsigned i=0;i<3;i++)entered[i]=processed[i]=0;
  g_ch=!!(mask&1);g_rh=!!(mask&2);g_df.head=!!(mask&4);
  if(early||mask)replay_fail("first",VK_TIMEOUT);
  for(unsigned i=0;i<3;i++)assert(!pthread_create(&t[i],NULL,fn[i],NULL));
  if(!early&&!mask){
   for(;;){pthread_mutex_lock(&g_cmu);unsigned a=entered[0]&&entered[1];pthread_mutex_unlock(&g_cmu);pthread_mutex_lock(&g_df_mu);unsigned b=entered[2];pthread_mutex_unlock(&g_df_mu);if(a&&b)break;}
   replay_fail("first",VK_TIMEOUT);
  }
  for(unsigned i=0;i<3;i++){assert(!pthread_join(t[i],NULL));assert(!processed[i]);}
  assert(g_ch==!!(mask&1)&&g_rh==!!(mask&2)&&g_df.head==!!(mask&4));
  replay_fail("second",VK_ERROR_DEVICE_LOST);assert(vk_replay_failure()==VK_TIMEOUT&&logs==1);cases++;
 }printf("%u fatal wakeup and queue retention cases PASS\n",cases);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
