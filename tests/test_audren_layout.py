"""Execute the production audio capture admission prefix and command walker."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which(os.environ.get('CC', 'cc')), 'C compiler required')
class AudioLayout(unittest.TestCase):
    def test_incomplete_and_ambiguous_lists_do_not_commit_layout(self):
        src = (ROOT / 'nxnative/dm/host/hle_audren.c').read_text()
        start = src.index('static int g_sink_id =')
        end = src.index('// A renderer at 32 kHz', start)
        cap = src.index('static int capture(')
        admit = src.index('    if (!hist_logged && ncmd > 4)', cap)
        fixture = r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#define LOG(...) ((void)0)
'''+src[start:end]+src[cap:admit]+r'''
    (void)dst; (void)samples; (void)rate; (void)mix; (void)logged; (void)hist_logged;
    return 1; // reached the production histogram/PCM stage
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"failed: %s\n", #x); return 1; } } while (0)
static void put16(uint8_t *p, uint16_t n) { memcpy(p, &n, 2); }
static void put32(uint8_t *p, uint32_t n) { memcpy(p, &n, 4); }
int main(int argc, char **argv) {
    (void)argc;
    _Alignas(8) uint8_t list[160] = {0};
    uint8_t *q = list + 32;
    (void)cmd_id; (void)cmd_on; (void)sink_body; (void)g_sink4;
    CHECK(capture(list, 31, NULL) == 0);
    CHECK(capture(list, 32, NULL) == 0); // empty startup list
    put32(list + 4, 1);
    CHECK(capture(list, 64, NULL) == 0); // invalid startup list
    CHECK(!g_hdr6 && !g_hdr21 && g_sink_id == 0x13);
    put32(q, 0xcafebabeu); put16(q+4, 32); put16(q+6, 32);
    CHECK(capture(list, 64, NULL) == 0); // plausible in two layouts
    CHECK(!g_hdr6 && !g_hdr21 && g_sink_id == 0x13);
    memset(q, 0, 128);
    if (!strcmp(argv[1], "6")) { put32(q, 0xcafebabeu); put16(q+4, 32); put16(q+6, 3); }
    else if (!strcmp(argv[1], "16")) { put32(q, 0xcafebabeu); q[4]=1; q[5]=3; put16(q+6, 32); }
    else { q[0]=1; q[1]=3; put16(q+2, 32); }
    CHECK(capture(list, 64, NULL) == 1);
    CHECK(g_hdr6 == !strcmp(argv[1], "6"));
    CHECK(g_hdr21 == !strcmp(argv[1], "21"));
    put32(list+4, 2);
    CHECK(capture(list, 96, NULL) == 0); // valid first command, malformed tail
    put32(list+4, 1);
    CHECK(capture(list, 64, NULL) == 1); // recover without changing layout
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source, exe = root / 'fixture.c', root / 'fixture'
            source.write_text(fixture)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all', source, '-o', exe], check=True)
            for sdk in ('6', '16', '21'):
                with self.subTest(sdk=sdk):
                    result = subprocess.run([exe, sdk], capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
