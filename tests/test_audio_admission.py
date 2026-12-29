"""Compile the real AudioOut admission function with mocked platform side effects."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'C compiler required')
class AudioAdmission(unittest.TestCase):
    def test_full_registry_and_failed_setup_do_not_publish_guest_handles(self):
        src = (ROOT / 'nxnative/dm/host/hle_audio.c').read_text()
        start = src.index('static Result au_open_at(')
        end = src.index('HLE_FORCE(', start)
        types = src[src.index('enum { FMT_PCM16'):src.index('// Registry of open outputs')]
        fixture = r'''
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <assert.h>
typedef int Result;
enum { AOMAX=8, RES_OK=0, RES_FAIL=1 };
typedef void *AudioUnit, *dispatch_semaphore_t;
'''+types+r'''
static aout *g_aos[AOMAX];
static pthread_mutex_t g_aos_lock=PTHREAD_MUTEX_INITIALIZER;
static _Atomic int publications, events, allocations, fail_alloc, fail_thread, fail_sem;
static void die(const char *fmt, ...) { va_list ap; va_start(ap,fmt); vfprintf(stderr,fmt,ap); va_end(ap); exit(2); }
static void *test_calloc(size_t n,size_t s) { atomic_fetch_add(&allocations,1); return atomic_load(&fail_alloc)?NULL:calloc(n,s); }
static void *dispatch_semaphore_create(int n) { (void)n; return atomic_load(&fail_sem)?NULL:malloc(1); }
static void dispatch_release(void *p) { free(p); }
static void *event_notify(void *p) { return p; }
static int fake_create(pthread_t *t,const pthread_attr_t *attr,void *(*fn)(void *),void *p) { (void)t;(void)attr;(void)fn;(void)p; return atomic_load(&fail_thread)?1:0; }
static void hle_bind_system_event(void *p,int n) { (void)p;(void)n; atomic_fetch_add(&events,1); }
static void objmap_put(void *p,aout *a) { (void)p;(void)a;atomic_fetch_add(&publications,1); }
static void dm_guest_write_prepare(void *p,int n) { (void)p;(void)n; }
static const char *site(void *p,char *s,size_t n) { (void)p;(void)s;(void)n;return "host"; }
static int enable_audio, watchdog_started;
static int real_audio(void) { return enable_audio; }
static void au_open(aout *a) {
    // Another stream's watchdog must never see a half-initialized unit.
    pthread_mutex_lock(&g_aos_lock);
    for (int i=0;i<AOMAX;i++) assert(g_aos[i]!=a);
    pthread_mutex_unlock(&g_aos_lock);
    assert(a->backend==BK_NONE && a->state==STATE_STOPPED);
    a->au=a;
}
static void au_watchdog_start(void) {
    assert(g_aos[0] && g_aos[0]->au==g_aos[0]);
    ++watchdog_started;
}
#define LOG(...) do { if (0) fprintf(stderr,__VA_ARGS__); } while(0)
#define calloc test_calloc
#define pthread_create fake_create
'''+src[start:end]+r'''
#undef pthread_create
#undef calloc
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"failed: %s\n",#x); return 1; } } while(0)
static int open_one(uint32_t *g) { _Alignas(8) uint8_t p[8]={0}; return au_open_at(g,g,"test",p,NULL); }
static void clear_slot(int i) { aout *a=g_aos[i]; g_aos[i]=NULL; if(a) { dispatch_release(a->notify_sem); pthread_mutex_destroy(&a->m); free(a); } }
static uint32_t guests[32];
static void *try_open(void *p) { return (void *)(intptr_t)open_one(p); }
int main(void) {
    for(int i=0;i<AOMAX;i++) CHECK(open_one(&guests[i])==RES_OK && guests[i]==1);
    CHECK(open_one(&guests[8])==RES_FAIL);
    CHECK(!guests[8] && publications==8 && events==8 && allocations==8);
    clear_slot(3);
    atomic_store(&fail_alloc,1); CHECK(open_one(&guests[8])==RES_FAIL); atomic_store(&fail_alloc,0);
    atomic_store(&fail_sem,1); CHECK(open_one(&guests[8])==RES_FAIL); atomic_store(&fail_sem,0);
    atomic_store(&fail_thread,1); CHECK(open_one(&guests[8])==RES_FAIL); atomic_store(&fail_thread,0);
    CHECK(!guests[8] && publications==8 && events==8);
    pthread_t ts[16]; int wins=0;
    for(int i=0;i<16;i++) CHECK(!pthread_create(&ts[i],NULL,try_open,&guests[8+i]));
    for(int i=0;i<16;i++) { void *r; CHECK(!pthread_join(ts[i],&r)); wins += (intptr_t)r==RES_OK; }
    CHECK(wins==1 && publications==9 && events==9);
    for(int i=0;i<AOMAX;i++) clear_slot(i);
    CHECK(!watchdog_started);
    enable_audio=1;
    CHECK(open_one(&guests[24])==RES_OK && guests[24]==1);
    CHECK(open_one(&guests[25])==RES_OK && guests[25]==1);
    CHECK(watchdog_started==1 && g_aos[1]->au==g_aos[1]);
    for(int i=0;i<AOMAX;i++) clear_slot(i);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source, exe = root / 'fixture.c', root / 'fixture'
            source.write_text(fixture)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all', '-pthread', source, '-o', exe], check=True)
            result = subprocess.run([exe], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
