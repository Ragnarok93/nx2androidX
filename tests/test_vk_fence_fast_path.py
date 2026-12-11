"""Exercise the production fence wait with deterministic completion and call counts."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class FenceFastPath(unittest.TestCase):
    def test_completed_and_nonblocking_waits_skip_clock_and_mutex(self):
        core = (ROOT / "nxnative/dm/android/gfx_vk_core.c").read_text()
        start = core.index("int mtl_wait(uint64_t fence, uint64_t timeout_ns) {")
        fn = core[start:core.index("\nvoid mtl_finish", start)]
        fixture = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
static uint64_t g_done;static int g_done_mu,g_done_cv,locks,clocks,waits,fail,advance;
static unsigned g_done_waiters;
static int vk_replay_failure(void){return fail;}
static int lock(int *m){(void)m;locks++;return 0;}
static int unlock(int *m){(void)m;return 0;}
static int clock_read(clockid_t id,struct timespec *t){assert(id==CLOCK_MONOTONIC);clocks++;*t=(struct timespec){0};return 0;}
static int timedwait(int *c,int *m,const struct timespec *t){(void)c;(void)m;(void)t;assert(g_done_waiters==1);waits++;if(advance){g_done=3;return 0;}return 1;}
#define pthread_mutex_lock lock
#define pthread_mutex_unlock unlock
#define pthread_cond_timedwait timedwait
#define clock_gettime clock_read
''' + fn + r'''
int main(void){g_done=1;
    for(int i=0;i<10000;i++)assert(mtl_wait(1,1000000));
    assert(!mtl_wait(2,0));assert(locks==0&&clocks==0&&waits==0&&!g_done_waiters);
    assert(!mtl_wait(2,1000));assert(locks==1&&clocks==1&&waits==1&&!g_done_waiters);
    advance=1;assert(mtl_wait(3,1000));assert(g_done==3&&waits==2&&!g_done_waiters);
    fail=1;assert(!mtl_wait(4,UINT64_MAX));assert(mtl_wait(3,0));assert(waits==2&&!g_done_waiters);
    puts("fence fast path and pending wait regression PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "wait.c"
            src.write_text(fixture)
            exe = src.with_suffix("")
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=undefined", str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)
