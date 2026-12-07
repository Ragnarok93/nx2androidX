"""Ordered completion handoff can progress while backend retirement is blocked."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class CompletionHandoff(unittest.TestCase):
    def test_two_stage_ownership(self):
        s=(A/'gfx_vk_core.c').read_text()
        a=s.index('static cpend *g_ch, *g_ct;')
        q=s[a:s.index('uint64_t guest_ns(void);',a)]
        guest,retire=s.split('static void *completion_main(void *a) {',1)[1].split('static void *completion_retire_main(void *a) {',1)
        self.assertNotIn('budget_read_retired(',guest)
        self.assertLess(retire.index('budget_read_retired('),retire.index('completion_reset_commands(c)'))
        code=r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
typedef struct cpend {uint64_t fence;struct cpend *next;} cpend;
'''+q+r'''
static cpend records[3];
static pthread_mutex_t gate=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv=PTHREAD_COND_INITIALIZER;
static int entered,unblock;
static uint64_t full,guest;
static void *worker(void *unused){
    (void)unused;
    pthread_mutex_lock(&g_cmu);
    while(!g_rh)pthread_cond_wait(&g_rcv,&g_cmu);
    cpend *c=g_rh;
    pthread_mutex_unlock(&g_cmu);
    pthread_mutex_lock(&gate);
    entered=1;pthread_cond_signal(&cv);
    while(!unblock)pthread_cond_wait(&cv,&gate);
    pthread_mutex_unlock(&gate);
    for(unsigned i=0;i<3;i++){
        assert(c==&records[i]&&c->fence==i+1);
        pthread_mutex_lock(&g_cmu);
        g_rh=c->next;if(!g_rh)g_rt=NULL;
        full=c->fence;c=g_rh;
        pthread_mutex_unlock(&g_cmu);
    }
    return NULL;
}
int main(void){
    for(unsigned i=0;i<3;i++){records[i].fence=i+1;records[i].next=i<2?&records[i+1]:NULL;}
    g_ch=records;g_ct=&records[2];
    pthread_t t;assert(!pthread_create(&t,NULL,worker,NULL));
    guest=1;completion_transfer(&records[0]);
    pthread_mutex_lock(&gate);
    while(!entered)pthread_cond_wait(&cv,&gate);
    pthread_mutex_unlock(&gate);
    // The first retirement is deliberately blocked. Later GPU-complete
    // records can be handed off without waiting or reusing its storage.
    guest=2;completion_transfer(&records[1]);
    guest=3;completion_transfer(&records[2]);
    assert(!g_ch&&!g_ct&&g_rh==records&&g_rt==&records[2]);
    assert(guest==3&&!full);
    pthread_mutex_lock(&gate);unblock=1;pthread_cond_signal(&cv);pthread_mutex_unlock(&gate);
    assert(!pthread_join(t,NULL));
    assert(full==3&&!g_rh&&!g_rt);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-variable',
                            '-pthread','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
