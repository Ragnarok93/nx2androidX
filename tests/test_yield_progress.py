"""A changing yield signature is not equivalent to a stalled poll."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class YieldProgress(unittest.TestCase):
    def test_signature_progress_counter_preserves_scheduling(self):
        src = (ROOT / 'nxnative/dm/host/hle_thread.c').read_text()
        start = src.index('static void thr_yield(')
        end = src.index('\n}', start) + 2
        fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <sched.h>
#define __ANDROID__ 1
typedef struct { uint64_t yrun_svc,nsvc,yrun_sig,yrun_t0,nyield,nyield_moved; unsigned handle; } thr_t;
static uint64_t tick, g_main_yield_ns, g_main_yield_n;
static unsigned host_yields, watched;
static uint64_t now_ns(void) { return ++tick; }
static void yield_for(thr_t *t,uint64_t ns) { (void)t; (void)ns; host_yields++; }
static void yield_watch(thr_t *t,uint64_t now,uint64_t fp,uint64_t site) { (void)t; (void)now; (void)fp; (void)site; watched++; }
'''
        cases = r'''
int main(void) {
    thr_t t={0}; uint64_t regs[31]={0};
    t.nsvc=2; thr_yield(&t,regs);
    assert(t.nyield==1 && t.nyield_moved==0 && host_yields==1);
    t.nsvc++; regs[19]++; thr_yield(&t,regs);
    assert(t.nyield==2 && t.nyield_moved==1 && host_yields==1);
    t.nsvc++; thr_yield(&t,regs);
    assert(t.nyield==3 && t.nyield_moved==1 && host_yields==2);
    t.nsvc+=2; regs[19]++; thr_yield(&t,regs);
    assert(t.nyield==4 && t.nyield_moved==1 && host_yields==3 && watched==4);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(fixture + src[start:end] + cases)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
