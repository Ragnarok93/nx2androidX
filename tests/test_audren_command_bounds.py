"""Compile the real audio command walker without the guest SDK or PCM backend."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'C compiler required')
class AudioCommandBounds(unittest.TestCase):
    def test_sdk_layouts_reject_truncated_and_oversized_commands(self):
        src = (ROOT / 'nxnative/dm/host/hle_audren.c').read_text()
        start = src.index('static int g_sink_id =')
        end = src.index('// A renderer at 32 kHz', start)
        fixture = r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
'''+src[start:end]+r'''
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"failed: %s (layout %d)\n", #x, layout); return 1; } } while (0)
static void put16(uint8_t *p, int16_t n) { memcpy(p, &n, 2); }
int main(void) {
    _Alignas(8) uint8_t storage[128];
    (void)g_sink_id; (void)g_sink4; (void)sink_body();
    for (int layout = 0; layout < 3; layout++) {
        g_hdr6 = layout == 1; g_hdr21 = layout == 2;
        size_t minimum = g_hdr21 ? 16 : g_hdr6 ? 17 : 8;
        size_t off = g_hdr21 ? 2 : g_hdr6 ? 4 : 6;
        uint8_t *list = storage;
        uint8_t *q = list + 32;
        memset(storage, 0, sizeof storage);
        if (!g_hdr21) { const uint32_t magic = 0xcafebabe; memcpy(q, &magic, 4); }
        put16(q + off, 32);
        CHECK(cmd_ok(q, q + 32));
        CHECK(cmd_walks(list, 1, q + 32));
        CHECK(!cmd_ok(q, q + 31));
        CHECK(!cmd_walks(list, 2, q + 32));
        for (size_t n = 0; n < minimum; n++) CHECK(!cmd_ok(q, q + n));
        put16(q + off, (int16_t)(minimum - 1));
        CHECK(!cmd_ok(q, q + 32));
        put16(q + off, -1);
        CHECK(!cmd_ok(q, q + 32));
        put16(q + off, 32);
        q[g_hdr21 ? 1 : g_hdr6 ? 6 : 5] = 3;
        q[g_hdr21 ? 0 : g_hdr6 ? 16 : 4] = 1;
        // A previous wrongly interpreted size can lead to an unaligned header.
        memmove(q + 1, q, 32); q++;
        CHECK(cmd_ok(q, q + 32));
        CHECK(cmd_id(q) == 3 && cmd_on(q));
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source, exe = root / 'fixture.c', root / 'fixture'
            source.write_text(fixture)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all', source, '-o', exe], check=True)
            result = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
