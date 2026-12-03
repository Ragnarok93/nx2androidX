"""Export must account for final diagnostic losses even without another record."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AsyncTail(unittest.TestCase):
    def test_idle_drop_is_flushed_by_export(self):
        code = r'''
#define _POSIX_C_SOURCE 200809L
#include "gfx_vk_diag_async.h"
#include <assert.h>
static vk_diag_async q=VK_DIAG_ASYNC_INIT;
static unsigned notices,records;
static void sink(const char *s) {
    if(!strcmp(s,"ASYNC_DIAG dropped=2")) ++notices;
    else ++records;
}
static int drain(void) {
    for(unsigned i=0;i<100;i++) {
        if(vk_diag_async_drain(&q)) return 1;
        struct timespec delay={0,1000000L};nanosleep(&delay,NULL);
    }
    return 0;
}
int main(void) {
    assert(vk_diag_async_start(&q,sink));
    // The producer loses both records to contention. No later record arrives.
    pthread_mutex_lock(&q.mu);
    vk_diag_async_put(&q,"lost-a");vk_diag_async_put(&q,"lost-b");
    pthread_mutex_unlock(&q.mu);
    assert(drain());
    assert(notices==1&&records==0&&atomic_load(&q.dropped)==0);
    assert(drain()&&notices==1&&records==0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)/'case.c'; p.write_text(code); exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=undefined','-pthread','-I',
                            str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
