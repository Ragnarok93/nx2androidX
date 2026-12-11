"""Slot readiness must not wake full retirement waiters or regress the watermark."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class SlotReadyNotifications(unittest.TestCase):
    def test_isolated_watermark_notifications(self):
        s=(A/'gfx_vk_core.c').read_text()
        a=s.index('static void slot_publish_ready(')
        fn=s[a:s.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
static uint64_t g_slot_ready;
static unsigned g_slot_waiters;
static pthread_mutex_t g_done_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_done_cv=PTHREAD_COND_INITIALIZER,g_slot_ready_cv=PTHREAD_COND_INITIALIZER;
static unsigned slot_wakes,full_wakes;
static int record_broadcast(pthread_cond_t *cv) {
    assert(pthread_mutex_trylock(&g_done_mu)!=0);
    if(cv==&g_slot_ready_cv)slot_wakes++;
    else if(cv==&g_done_cv)full_wakes++;
    else assert(0);
    return 0;
}
#define pthread_cond_broadcast record_broadcast
'''+fn+r'''
int main(void){unsigned cases=0;
 for(unsigned initial=0;initial<16;initial++)for(unsigned fence=0;fence<32;fence++)for(unsigned n=0;n<8;n++){
    g_slot_ready=initial;g_slot_waiters=n;slot_wakes=full_wakes=0;
    slot_publish_ready(fence);
    assert(g_slot_ready==(fence>initial?fence:initial));
    assert(!full_wakes&&slot_wakes==(unsigned)(fence>initial&&n));cases++;
 }
 printf("%u isolated slot watermark notification cases PASS\n",cases);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_wait_channels(self):
        s=(A/'gfx_vk_core.c').read_text()
        def fn(signature):
            a=s.index(signature)
            return s[a:s.index('\n}',a)+2]
        self.assertIn('pthread_cond_timedwait(&g_slot_ready_cv',fn('static int slot_wait_ready('))
        self.assertIn('pthread_cond_wait(&g_slot_ready_cv',fn('static int df_wait_ready('))
        self.assertIn('pthread_cond_timedwait(&g_done_cv',fn('int mtl_wait(uint64_t fence, uint64_t timeout_ns) {'))
        self.assertIn('pthread_cond_timedwait(&g_guest_done_cv',fn('int mtl_wait_guest(uint64_t fence, uint64_t timeout_ns) {'))
        for channel in ('g_done_cv','g_guest_done_cv','g_slot_ready_cv'):
            self.assertIn('pthread_cond_broadcast(&'+channel+')',fn('static void replay_fail(const char *source, VkResult result) {'))
