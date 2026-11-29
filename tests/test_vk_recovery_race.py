"""Two live owners racing for one quality recovery admission."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class RecoveryRace(unittest.TestCase):
    def test_cross_owner_admission_never_loses_both_requests(self):
        code = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdatomic.h>
// Force the old two-CAS implementation's problematic interleaving on
// the first round. New implementations without those CAS sites exercise
// the same public API concurrently without this scheduling seam.
static _Thread_local int temporal_role;
static atomic_int force_first, fg_published, temporal_done, temporal_at_cas;
static inline void before_cas(void) {
    if(atomic_load(&force_first)&&temporal_role) {
        atomic_store(&temporal_at_cas,1);
        while(!atomic_load(&fg_published)){}
    } else if(atomic_load(&force_first)) {
        while(!atomic_load(&temporal_at_cas)){}
    }
}
static inline int after_cas(int won) {
    if(atomic_load(&force_first)&&!temporal_role&&won) {
        atomic_store(&fg_published,1);
        while(!atomic_load(&temporal_done)){}
    }
    return won;
}
#undef atomic_compare_exchange_strong_explicit
#define atomic_compare_exchange_strong_explicit(p,e,v,s,f) \
    (before_cas(),after_cas(__atomic_compare_exchange_n(p,e,v,0,s,f)))
#include "gfx_vk_quality_recovery.h"
#ifndef DM_QUALITY_RECOVERY_INIT
#define DM_QUALITY_RECOVERY_INIT {0}
#endif
static dm_quality_recovery gate=DM_QUALITY_RECOVERY_INIT;
static pthread_barrier_t start,finish;
static int fg,temporal;
static uint64_t now;
enum { ROUNDS=30000 };
static void *request(void *unused) {
    (void)unused; temporal_role=1;
    for(int i=0;i<ROUNDS;i++) {
        pthread_barrier_wait(&start);
        temporal=dm_quality_recovery_claim(&gate,now,1);
        atomic_store(&temporal_done,1);
        pthread_barrier_wait(&finish);
    }
    return NULL;
}
int main(void) {
    pthread_t peer;
    assert(!pthread_barrier_init(&start,NULL,2));
    assert(!pthread_barrier_init(&finish,NULL,2));
    assert(!pthread_create(&peer,NULL,request,NULL));
    for(int i=0;i<ROUNDS;i++) {
        now=(uint64_t)(i+1)*2000000;
        atomic_store(&force_first,i==0);
        dm_quality_recovery_fg_busy(&gate,0);
        pthread_barrier_wait(&start);
        fg=dm_quality_recovery_fg_begin(&gate,now);
        pthread_barrier_wait(&finish);
        if(fg+temporal!=1) {
            fprintf(stderr,"round %d: FG=%d temporal=%d; exactly one eligible request must win\n",i,fg,temporal);
            return 1;
        }
    }
    pthread_join(peer,NULL);
    pthread_barrier_destroy(&start);
    pthread_barrier_destroy(&finish);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'race.c'
            exe = src.with_suffix('')
            src.write_text(code)
            subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-I', str(ROOT / 'nxnative/dm/android'), str(src), '-o', str(exe)], check=True)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
