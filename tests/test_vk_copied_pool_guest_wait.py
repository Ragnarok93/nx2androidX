"""Copied-pool refresh requires guest visibility, not unrelated retirement."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
CORE=ROOT/'nxnative/dm/android/gfx_vk_core.c'

class CopiedPoolGuestWait(unittest.TestCase):
    def test_pool_refresh_while_previous_slot_is_still_retiring(self):
        source=CORE.read_text()
        start=source.index('    if (shadow) {',source.index('    s->copied_pools = shadow;'))
        body=source[start:source.index('    if (g_tsq)',start)]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
static uint64_t g_fence=9;
static int g_cur=1,g_sub_lock,guest_ready,retired,guest_calls,retire_calls,syncs,unlocks,notes,failures;
#define VK_ERROR_UNKNOWN -13
#define VK_ERROR_OUT_OF_HOST_MEMORY -1
static void replay_fail(const char *where,int result){assert(where&&(result==VK_ERROR_UNKNOWN||result==-1));failures++;}
static int mem_diag_on(void){return 1;}
static uint64_t mem_diag_ns(void){return 10;}
static void mem_diag_note(int n,uint64_t t,int bytes){assert(!n&&t==10&&!bytes);notes++;}
static int mtl_wait(uint64_t f,uint64_t ns){assert(f==9&&ns==~0ull);retire_calls++;return retired;}
static int mtl_wait_guest(uint64_t f,uint64_t ns){assert(f==9&&ns==~0ull);guest_calls++;return guest_ready;}
static void pthread_mutex_unlock(int *m){assert(m==&g_sub_lock);unlocks++;}
static int vk_pools_sync(void *p){assert(!p&&guest_ready);return ++syncs==1;}
static void begin(int shadow) {
'''+body+r'''
}
int main(void){
    (void)mtl_wait;(void)mtl_wait_guest;
    begin(0);assert(!guest_calls&&!retire_calls&&!syncs);
    guest_ready=1;begin(1);
    if(syncs!=1||g_cur!=1||unlocks||retire_calls){fprintf(stderr,"copied pool sync blocked by unrelated retirement\n");return 1;}
    guest_ready=0;begin(1);
    assert(syncs==1&&notes==1&&g_cur==-1&&unlocks==1&&guest_calls==2&&failures==1);
    guest_ready=1;g_cur=1;begin(1);assert(syncs==2&&g_cur==-1&&unlocks==2&&failures==2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_full_slot_lifetime_is_preserved(self):
        s=CORE.read_text()
        begin=s.split('static void begin_segment(int continuing) {',1)[1].split('void mtl_sub_begin',1)[0]
        self.assertLess(begin.index('slot_recycle(s,'),begin.index('mtl_wait_guest(g_fence'))
        recycle=s.split('static int slot_recycle(vksub_t *s, uint64_t *wait_end) {',1)[1].split('static vksub_t *cur',1)[0]
        self.assertIn('slot_requires_retirement(s) ? slot_wait_ready',recycle)
        retire=s.split('static void *completion_retire_main(void *a) {',1)[1]
        self.assertLess(retire.index('completion_reset_commands(c)'),retire.index('slot_publish_ready(c->fence)'))
        self.assertLess(retire.index('completion_reset_descriptors(c)'),retire.index('slot_publish_ready(c->fence)'))
