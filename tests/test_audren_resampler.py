"""Exercise audio resampling state isolation and streaming continuity."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'C compiler required')
class AudioResampler(unittest.TestCase):
    def test_independent_streams_and_chunk_continuity(self):
        source = (ROOT / 'nxnative/dm/host/hle_audren.c').read_text()
        start = source.index('enum { RS_T = 16 };')
        end = source.index('static int capture(', start)
        fixture = r'''
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
enum { FRAME_MAX = 1024 };
'''+source[start:end]+r'''
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed: %s\n", #x); return 1; } } while (0)
int main(void) {
    static resampler_state a, b, whole;
    int32_t input[2 * 321], silence[2 * 161] = {0};
    int32_t expected[2 * 482], out[2 * 482], zeros[2 * 242];
    for (int i = 0; i < 642; i++) input[i] = ((i * 1237) % 50000) - 25000;
    uint32_t first = up_3_2(&a, input, 161, out);
    CHECK(first == 242);
    CHECK(up_3_2(&b, silence, 161, zeros) == 242);
    for (int i = 0; i < 484; i++) CHECK(zeros[i] == 0);
    uint32_t second = up_3_2(&a, input + 322, 160, out + 2 * first);
    CHECK(first + second == 482);
    CHECK(up_3_2(&whole, input, 321, expected) == 482);
    CHECK(!memcmp(expected, out, sizeof expected));
    memset(&a, 0, sizeof a);
    memcpy(out, input, sizeof input);
    CHECK(up_3_2(&a, out, 321, out) == 482);
    CHECK(!memcmp(expected, out, sizeof expected));
    (void)g_resampler;
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source, exe = root / 'fixture.c', root / 'fixture'
            source.write_text(fixture)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all', source, '-lm', '-o', exe], check=True)
            result = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
