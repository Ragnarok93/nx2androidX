"""Test the production catch-up queue's slot ownership and wraparound."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'C compiler required')
class AudioQueue(unittest.TestCase):
    def test_slot_reuse_and_independent_queues(self):
        fixture = r'''
#include <stdio.h>
#include "audren_queue.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"failed: %s\n", #x); return 1; } } while (0)
int main(void) {
    static audren_queue a, b;
    int16_t output[1024 * 2]; int n;
    uint32_t ticket;
    // Exercise uint32_t rollover as well as physical slot reuse.
    atomic_store(&a.head, UINT32_MAX - 1);
    atomic_store(&a.tail, UINT32_MAX - 1);
    for (int i = 0; i < AUDREN_CQ; i++) {
        audren_frame *f = audren_queue_prepare(&a, &ticket);
        CHECK(f && f->n == 0);
        f->n = 1; f->pcm[0] = i + 10; f->pcm[1] = -i - 10;
        audren_queue_commit(&a, ticket);
    }
    CHECK(audren_queue_count(&a) == AUDREN_CQ);
    CHECK(!audren_queue_prepare(&a, &ticket));
    CHECK(!audren_queue_pop(&b, output, &n));
    for (int i = 0; i < AUDREN_CQ; i++) {
        CHECK(audren_queue_pop(&a, output, &n));
        CHECK(n == 1 && output[0] == i + 10 && output[1] == -i - 10);
    }
    CHECK(!audren_queue_pop(&a, output, &n));
    audren_frame *f = audren_queue_prepare(&a, &ticket);
    CHECK(f && f->n == 0); // a render that returns early must not replay stale PCM
    audren_queue_commit(&a, ticket);
    CHECK(audren_queue_pop(&a, output, &n) && n == 0);
    f = audren_queue_prepare(&b, &ticket);
    CHECK(f && f->n == 0); f->n = 1; f->pcm[0] = 99; f->pcm[1] = 98;
    audren_queue_commit(&b, ticket);
    CHECK(!audren_queue_pop(&a, output, &n));
    CHECK(audren_queue_pop(&b, output, &n) && n == 1 && output[0] == 99 && output[1] == 98);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src, exe = root / 'fixture.c', root / 'fixture'
            src.write_text(fixture)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all', '-I',
                            ROOT / 'nxnative/dm/host', src, '-o', exe], check=True)
            result = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
