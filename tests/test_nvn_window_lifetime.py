"""Exercise actual NVN present publication, snapshot and window finalization."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class WindowLifetime(unittest.TestCase):
    def test_scoped_retirement_and_guest_storage_reuse(self):
        source = (ROOT / 'nxnative/dm/gfx/nvn/hle_nvn.c').read_text()

        def extract(signature):
            start = source.index(signature)
            return source[start:source.index('\n}', start)+2]

        self.assertNotIn('    "nvnWindowFinalize",', source)
        self.assertIn('mtl_present(&j.tex,j.period,j.crop)', source)
        self.assertIn('window_present_job(q,o,idx,present_period(o)/1e9)', source)
        start = source.index('typedef struct { int kind, n; uint64_t *h; NVNqueue *q;')
        decl = source[start:source.index('} nvn_job;',start)+len('} nvn_job;')]
        harness = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define ASYNC_FENCE (UINT64_C(1)<<63)
enum {JOB_SUBMIT, JOB_PRESENT};
typedef struct {uint64_t serial;} tex_t;
typedef void NVNqueue;
typedef struct {uint32_t magic; tex_t *tex[4]; int crop[4]; uint64_t ticket[4];} win_t;
typedef win_t NVNwindow;
#define NVN(name, ret, ...) static ret h_##name(__VA_ARGS__)
#define CTX(t) ((const tex_t *)(t))
''' + decl + r'''
static nvn_job *g_jobs;
static size_t g_njob,g_capjob,g_job_head;
static _Atomic uint64_t g_job_enq;
static pthread_mutex_t g_job_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_job_cv=PTHREAD_COND_INITIALIZER;
static uint64_t now_ns(void) { return 2; }
static void die(const char *message) { (void)message; abort(); }
void replay_start(void) {}
''' + extract('static void job_present_complete(') + '\n' + extract('static uint64_t job_push(') + r'''
static uint64_t done, replay_waited, present_waited;
static int job_wait(uint64_t id,uint64_t timeout){
    assert(timeout==~0ull && id<=4);
    replay_waited=id;
    while(done<id){
        nvn_job *j=&g_jobs[done++];
        if(j->kind==JOB_PRESENT) job_present_complete(j,done,100+done);
    }
    return 1;
}
static void mtl_present_wait(uint64_t ticket){present_waited=ticket;}
''' + extract('static nvn_job window_present_job(') + '\n' + extract('static void window_present_retire(') + '\n' + extract('NVN(nvnWindowFinalize, void, NVNwindow *w)') + r'''
int main(void){
    tex_t a={11}, b={22};
    win_t w={.magic=1,.tex={&a,&b},.crop={1,2,3,4}}, unrelated={0};
    assert(job_push(window_present_job(NULL,&w,0,.01))==1);
    a.serial=77; // guest metadata reused after capture
    assert(g_jobs[0].tex.serial==11 && g_jobs[0].crop[0]==1);
    assert(job_push((nvn_job){.kind=JOB_SUBMIT})==2);
    assert(job_push(window_present_job(NULL,&w,0,.01))==3);
    assert(job_push(window_present_job(NULL,&w,1,.01))==4);
    assert(job_push((nvn_job){.kind=JOB_PRESENT,.ticket=&unrelated.ticket[0]})==5);
    // Old completion must not overwrite the later pending tag.
    job_present_complete(&g_jobs[0],1,101);
    assert(w.ticket[0]==(ASYNC_FENCE|3));
    h_nvnWindowFinalize(&w);
    assert(!w.magic);
    assert(replay_waited==4 && done==4 && present_waited==104);
    assert(w.ticket[0]==103 && w.ticket[1]==104);
    assert(unrelated.ticket[0]==(ASYNC_FENCE|5));
    // Replacement storage is now independent; no old job may touch it.
    memset(&w,0,sizeof w);
    w.ticket[0]=205;
    replay_waited=0;present_waited=0;
    window_present_retire(&w);
    assert(!replay_waited && present_waited==205);
    memset(&w,0,sizeof w);present_waited=0;
    window_present_retire(&w);
    assert(!replay_waited && !present_waited);
    free(g_jobs);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            case = Path(directory) / 'window_lifetime.c'
            case.write_text(harness)
            executable = case.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-pthread',
                            str(case),'-o',str(executable)],check=True)
            result = subprocess.run([str(executable)],capture_output=True,text=True,timeout=5)
            self.assertEqual(result.returncode,0,result.stderr)
