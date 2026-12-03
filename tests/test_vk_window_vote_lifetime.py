"""Window vote lifetime and small-rate jitter must not perturb presentation."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
ANDROID=ROOT/'nxnative/dm/android'

class WindowVoteLifetime(unittest.TestCase):
    def run_c(self,code):
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(p),'-lm','-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_rate_hysteresis_ignores_jitter_but_not_distinct_rates(self):
        src=(ANDROID/'gfx_vk_present.c').read_text()
        start=src.index('static int window_rate_changed(')
        fn=src[start:src.index('\n}',start)+2]
        self.run_c(r'''
#include <stdint.h>
#include <assert.h>
#include <math.h>
'''+fn+r'''
int main(void) {
    double rate=0,want=0;uint64_t since=0;
    assert(window_rate_changed(60,&rate,&want,&since,1));
    for (uint64_t i=2;i<80;++i)
        assert(!window_rate_changed(60+(i%2?.02:-.02),&rate,&want,&since,i));
    assert(rate==60);
    assert(!window_rate_changed(40,&rate,&want,&since,80));
    for (uint64_t i=81;i<140;++i)
        assert(!window_rate_changed(40+(i%2?.02:-.02),&rate,&want,&since,i));
    assert(window_rate_changed(40,&rate,&want,&since,140));
    assert(window_rate_changed(59.94,&rate,&want,&since,141));
    assert(window_rate_changed(60,&rate,&want,&since,142));
    assert(!window_rate_changed(NAN,&rate,&want,&since,143));
    return 0;
}
''')

    def test_both_frontends_retain_only_for_new_window_or_changed_vote(self):
        for front in ('front_android.c','front_player.c'):
            src=(ANDROID/front).read_text()
            start=src.index('static uint64_t g_rate_window_generation=1;')
            fn=src[start:src.index('\n}',start)+2]
            self.run_c(r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
typedef struct {unsigned refs;} ANativeWindow;
static ANativeWindow a,b,*g_win=&a;
'''+('static ANativeWindow *g_external_win;\n' if front=='front_player.c' else '')+r'''
static int g_win_mu,locked;
static void pthread_mutex_lock(int *mu) {(void)mu;assert(!locked++);}
static void pthread_mutex_unlock(int *mu) {(void)mu;assert(locked--==1);}
static void ANativeWindow_acquire(ANativeWindow *w) {assert(locked==1);++w->refs;}
'''+fn+r'''
int main(void) {
    uint64_t seen=0;
    assert(dm_front_window_vote_ref(&seen,0)==&a && a.refs==1);
    assert(!dm_front_window_vote_ref(&seen,0)&&a.refs==1);
    assert(dm_front_window_vote_ref(&seen,1)==&a && a.refs==2);
    g_win=NULL;++g_rate_window_generation;
    assert(!dm_front_window_vote_ref(&seen,1));
    g_win=&b;++g_rate_window_generation;
    assert(dm_front_window_vote_ref(&seen,0)==&b && b.refs==1);
    ++g_rate_window_generation; // replacement may reuse the same address
    assert(dm_front_window_vote_ref(&seen,0)==&b && b.refs==2);
    assert(!locked);
    return 0;
}
''')
        present=(ANDROID/'gfx_vk_present.c').read_text()
        self.assertIn('dm_perf_window(rate_win, fps);\n        ANativeWindow_release(rate_win);',present)
        self.assertNotIn('dm_perf_window(g_win, fps)',present)
