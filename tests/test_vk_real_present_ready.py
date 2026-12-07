"""Real-only presentation reuses known-ready slots and preserves WSI query cooldowns."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class RealPresentReady(unittest.TestCase):
    def run_case(self,code):
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_ready_masks_and_wrap(self):
        self.run_case(r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_present_slot.h"
int main(void){
 unsigned checks=0;
 for(unsigned m=0;m<256;m++)for(unsigned off=0;off<16;off++){
    uint32_t cursor=UINT32_MAX-7+off,expected=cursor;
    for(unsigned i=0;i<8;i++)if(m&(1u<<((cursor+i)%8))){expected=cursor+i;break;}
    assert(dm_present_ready_cursor(cursor,m)==expected);
    assert(dm_present_ready_cursor(cursor,m|0xffffff00u)==expected);
    checks++;
 }
 printf("%u ready-mask and cursor-wrap combinations PASS\n",checks);
}
''')
        s=(A/'gfx_vk_present.c').read_text()
        a=s.index('    // Generation has already committed')
        b=s.index('g_pace_source_recovery = !accepted_real;',a)
        batch=s[a:b]
        self.assertIn('if (!ng) g_pi=dm_present_ready_cursor(g_pi,g_present_fence_ready);',batch)
        self.assertLess(batch.index('for (unsigned g=0;g<(unsigned)ng;g++)'),batch.index('dm_present_ready_cursor('))
        self.assertLess(batch.index('dm_present_ready_cursor('),batch.index('present_one(source,source->img'))
    def test_swap_reset_preserves_driver_cooldown(self):
        s=(A/'gfx_vk_present.c').read_text()
        a=s.index('static void pace_reset(void) {')
        fn=s[a:s.index('\n}',a)+2]
        self.run_case(r'''
#include <stdint.h>
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#define VK_NULL_HANDLE 0
static uint64_t g_committed_last_present_ns=10;
static struct {uint64_t data[8];} g_native_fifo={{1}};
static uint64_t g_pace_target=1,g_pace_ideal=2,g_pace_anchor=3,g_refresh_ns=8333333;
static uint64_t g_refresh_fast_until=300,g_pace_poll_n=100;
static uint64_t g_refresh_query_at=900000000,g_feedback_query_at=1200000000,g_refresh_next_source=200;
static uint32_t g_pace_anchor_first,g_pace_id=55;
static int g_pace_last_fence=1,g_pace_source_recovery=1;
static _Atomic uint64_t g_refresh_published=8333333;
'''+fn+r'''
int main(void){
 pace_reset();
 assert(g_refresh_query_at==900000000&&g_feedback_query_at==1200000000);
 assert(!g_pace_poll_n&&g_refresh_fast_until==200&&!g_refresh_next_source);
 assert(!g_pace_target&&!g_pace_ideal&&!g_pace_anchor&&!g_refresh_ns&&!atomic_load(&g_refresh_published));
 assert(!g_committed_last_present_ns&&!g_native_fifo.data[0]&&g_pace_anchor_first==56&&!g_pace_last_fence&&!g_pace_source_recovery);
 pace_reset();assert(g_refresh_fast_until==200&&g_refresh_query_at==900000000&&g_feedback_query_at==1200000000);
 puts("swapchain grid reset preserves monotonic query cooldown PASS");
}
''')
