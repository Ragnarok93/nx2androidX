"""Live spin policy refresh does not require a shared atomic RMW per SVC."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class SvcSpinConfig(unittest.TestCase):
    def test_thread_local_refresh_and_atomic_policy(self):
        source = (ROOT/'nxnative/dm/host/hle_thread.c').read_text()
        fixed = 'static _Atomic uint64_t g_spin_config' in source
        start = source.index('// Publish both live settings together;' if fixed else 'static int g_spin_on = 1;')
        end = source.index('static inline void cpu_relax', start)
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdio.h>
static _Atomic unsigned shared_rmws, queries;
static const char *enabled, *duration;
static char *mock_getenv(const char *key) { ++queries; return (char *)(strcmp(key,"DM_SVC_SPIN") ? duration : enabled); }
#undef atomic_fetch_add
static inline unsigned counted_fetch_add(_Atomic unsigned *p, unsigned v) { __atomic_fetch_add(&shared_rmws,1,__ATOMIC_RELAXED); return __atomic_fetch_add(p,v,__ATOMIC_SEQ_CST); }
#define atomic_fetch_add(p,v) counted_fetch_add(p,v)
#define getenv mock_getenv
''' + source[start:end] + r'''
#undef getenv
static unsigned on(void) {
#ifdef FIXED
 return (unsigned)(atomic_load_explicit(&g_spin_config,memory_order_relaxed)>>32);
#else
 return g_spin_on;
#endif
}
static unsigned us(void) {
#ifdef FIXED
 return (unsigned)atomic_load_explicit(&g_spin_config,memory_order_relaxed);
#else
 return g_spin_us;
#endif
}
static void *worker(void *arg) { (void)arg; for(int i=0;i<8192;i++)spin_cfg(); return NULL; }
int main(void) {
 (void)g_spin_ok;(void)g_spin_parked;
 spin_cfg(); assert(on()==1&&us()==30&&queries==2);
 enabled="0"; duration="80";
 for(int i=0;i<4095;i++)spin_cfg();
 assert(on()==1&&us()==30&&queries==2);
 spin_cfg();assert(!on()&&us()==80&&queries==4);
 assert(!shared_rmws);
 enabled="1";duration="-10";
 pthread_t t[4];unsigned prior=queries;
 for(int i=0;i<4;i++)assert(!pthread_create(&t[i],NULL,worker,NULL));
 for(int i=0;i<4;i++)assert(!pthread_join(t[i],NULL));
 assert(on()==1&&us()==30);
 printf("32768 threaded SVC calls: config reads=%u; shared RMWs=%u\n",queries-prior,shared_rmws);fflush(stdout);
 assert(queries-prior==16&&!shared_rmws);return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            flags=['-DFIXED'] if fixed else []
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-pthread',*flags,str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        self.assertIn('unsigned spin_us = (uint32_t)spin_config;',source)
        self.assertIn('lim = (uint64_t)spin_us * 1000',source)
