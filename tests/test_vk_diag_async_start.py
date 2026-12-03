"""The process-lifetime diagnostic queue may only have one sink and worker."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AsyncStart(unittest.TestCase):
    def test_start_is_idempotent_and_sink_is_immutable(self):
        code = r'''
#define _POSIX_C_SOURCE 200809L
#include "gfx_vk_diag_async.h"
#include <assert.h>
static vk_diag_async q=VK_DIAG_ASYNC_INIT;
static void sink(const char *s) {(void)s;}
static void other(const char *s) {(void)s;}
int main(void) {
    assert(vk_diag_async_start(&q,sink));
    assert(vk_diag_async_start(&q,sink));
    assert(!vk_diag_async_start(&q,other));
    assert(!vk_diag_async_start(&q,NULL));
    assert(q.sink==sink&&atomic_load(&q.ready));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)/'case.c'; p.write_text(code); exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=undefined','-pthread','-I',
                            str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
