"""Only empty-to-nonempty handoffs and registered completion waiters need notifications."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class CompletionNotifications(unittest.TestCase):
    def test_queue_and_watermark_notifications(self):
        s=(A/'gfx_vk_core.c').read_text()
        a=s.index('static cpend *g_ch, *g_ct;')
        q=s[a:s.index('uint64_t guest_ns(void);',a)]
        a=s.index('static void guest_completion_publish(')
        guest=s[a:s.index('\n}',a)+2]
        a=s.index('        pthread_mutex_lock(&g_done_mu);',s.index('completion_record_release(c);',s.index('static void *completion_retire_main(')))
        full=s[a:s.index('pthread_mutex_unlock(&g_done_mu);',a)+len('pthread_mutex_unlock(&g_done_mu);')]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <pthread.h>
#include <stddef.h>
typedef struct cpend {uint64_t fence;struct cpend *next;} cpend;
static pthread_mutex_t g_done_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_guest_done_cv=PTHREAD_COND_INITIALIZER,g_done_cv=PTHREAD_COND_INITIALIZER;
static uint64_t g_guest_done,g_done;
static unsigned g_guest_waiters,g_done_waiters;
static unsigned signals,broadcasts;
static int signal_count(pthread_cond_t *cv){(void)cv;signals++;return 0;}
static int broadcast_count(pthread_cond_t *cv){assert(cv==&g_guest_done_cv||cv==&g_done_cv);broadcasts++;return 0;}
#define pthread_cond_signal signal_count
#define pthread_cond_broadcast broadcast_count
'''+q+guest+'\nstatic void full_publish(uint64_t retired_fence){\n'+full+r'''
}
int main(void){unsigned cases=0,avoided=0;for(unsigned n=1;n<=64;n++)for(unsigned chunk=1;chunk<=n;chunk++){
 cpend rows[64]={0};signals=0;unsigned prev=0,next=1;
 for(unsigned i=0;i<n;i++){rows[i].fence=i+1;completion_enqueue(&rows[i]);}
 assert(signals==1);assert(g_ch==rows&&g_ct==&rows[n-1]);
 for(unsigned i=0;i<n;i++){
   completion_transfer(&rows[i]);if(i%chunk==0)prev++;
   assert(signals==1+prev);assert(g_rt==&rows[i]);
   if((i+1)%chunk==0||i+1==n){while(g_rh){assert(g_rh->fence==next++);g_rh=g_rh->next;}g_rt=NULL;}
 }
 assert(next==n+1&&!g_ch&&!g_ct&&!g_rh&&!g_rt);avoided+=2*n-signals;cases++;
 }
 for(unsigned before=0;before<32;before++)for(unsigned target=0;target<64;target++)for(unsigned waiters=0;waiters<8;waiters++){
  g_guest_done=g_done=before;g_guest_waiters=g_done_waiters=waiters;broadcasts=0;guest_completion_publish(target);
  assert(g_guest_done==(before>target?before:target));assert(broadcasts==(unsigned)(target>before&&waiters));
  broadcasts=0;full_publish(target);
  assert(g_done==(before>target?before:target));assert(broadcasts==(unsigned)(target>before&&waiters));cases++;
 }
 printf("%u queue and completion watermark combinations PASS; %u synthetic signals avoided\n",cases,avoided);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread','-O2','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
