"""Cross-check the BOTW clock against both offline instruction plans."""
import shutil
import struct
import subprocess
import runpy
import sys
import tempfile
import unittest
from pathlib import Path

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'
sys.path.insert(0, str(DM / 'tools'))
profile = runpy.run_path(str(DM / 'games/01007EF00011E000/patches.py'))
prepare, V190, V160 = profile['prepare'], profile['V190'], profile['V160']

STATE = 0x3000000
PATCH = STATE + 0x4000
CODE = PATCH + 0x100
SIZE = PATCH + 0x4000
TEXT = STATE - 0x4000


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class BotwFractionalClock(unittest.TestCase):
    def test_plan_verification_and_source_clock(self):
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "botw_fractional_clock.h"
#define STATE 0x3000000u
#define PATCH (STATE+0x4000u)
#define CODE (PATCH+0x100u)
#define SIZE (PATCH+0x4000u)
#define TEXT (mode == 190 ? 0x1da8000u : 0x2300000u)
static void near(float a, float b) { assert(fabsf(a-b) < 0.0001f); }
int main(int argc, char **argv) {
    assert(argc >= 4);
    unsigned char *image = malloc(SIZE);
    assert(image);
    FILE *f = fopen(argv[1], "rb");
    assert(f && fread(image, 1, SIZE, f) == SIZE);
    fclose(f);
    int mode = atoi(argv[3]);
    FILE *receipt = tmpfile();
    assert(receipt);
    fputs("# BUILD_ID\tlegacy\n0x10\t00000000\t01000000\tlegacy\n", receipt);
    rewind(receipt);
    assert(dm_botw_receipt(receipt, argv[2]) == 0);
    fseek(receipt, 0, SEEK_END);
    fputs("0x20\t00000000\t01000000\tBOTW verified fractional clock plan\n", receipt);
    rewind(receipt);
    assert(dm_botw_receipt(receipt, argv[2]) == -1);
    fseek(receipt, 0, SEEK_END);
    for (int i=1; i<(mode==190 ? 18 : 13); ++i)
        fputs("0x24\t00000000\t01000000\tBOTW verified fractional clock plan\n", receipt);
    rewind(receipt);
    assert(dm_botw_receipt(receipt, argv[2]) == mode);
    rewind(receipt);
    assert(dm_botw_receipt(receipt, "unknown") == 0);
    fseek(receipt, 0, SEEK_END);
    fputs("0x28\t00000000\t01000000\tBOTW verified fractional clock plan\n", receipt);
    rewind(receipt);
    assert(dm_botw_receipt(receipt, argv[2]) == -1);
    fclose(receipt);
    assert(dm_botw_verify(argv[2], image, SIZE, TEXT, PATCH, STATE) == mode);
    assert(!dm_botw_verify("unknown", image, SIZE, TEXT, PATCH, STATE));
    assert(!dm_botw_verify(argv[2], image, SIZE, TEXT, PATCH, STATE+4));
    assert(!dm_botw_verify(argv[2], image, SIZE, TEXT, PATCH, STATE+0x1000));
    assert(!dm_botw_verify(argv[2], image, SIZE, 4, PATCH, STATE));
    assert(!dm_botw_verify(argv[2], image, CODE+8, TEXT, PATCH, STATE));
    for (int i=4; i<argc; ++i) {
        unsigned off = strtoul(argv[i], NULL, 16);
        image[off] ^= 1;
        assert(!dm_botw_verify(argv[2], image, SIZE, TEXT, PATCH, STATE));
        image[off] ^= 1;
    }
    free(image);
    dm_botw_clock c = {0};
    dm_botw_sample s = dm_botw_clock_step(&c, 1000000000ull, 40, 0, mode);
    near(s.ratio, .75f); near(s.inverse, .75f);
    near(s.budget, mode==190 ? 133.333333f : .001333333f);
    s = dm_botw_clock_step(&c, 1025000000ull, 40, 0, mode);
    near(s.ratio, .75f);
    s = dm_botw_clock_step(&c, 1065000000ull, 40, 0, mode);
    near(s.ratio, 1.2f);
    s = dm_botw_clock_step(&c, 1081666667ull, 60, 0, mode);
    near(s.ratio, .5f);
    s = dm_botw_clock_step(&c, 1106666667ull, -1, 0, mode);
    near(s.ratio, .75f); near(s.inverse, .75f);
    s = dm_botw_clock_step(&c, 1115000000ull, -1, 0, mode);
    near(s.ratio, .25f);
    s = dm_botw_clock_step(&c, 1125000000ull, -1, 1, mode);
    near(s.ratio, 1.f); near(s.inverse, 1.f);
    s = dm_botw_clock_step(&c, 1141666667ull, 60, 0, mode);
    near(s.ratio, .5f);
    s = dm_botw_clock_step(&c, 1241666667ull, 60, 0, mode);
    near(s.ratio, 2.f);
    s = dm_botw_clock_step(&c, 3000000000ull, 60, 0, mode);
    near(s.ratio, .5f);
    s = dm_botw_clock_step(&c, 2999999999ull, 40, 0, mode);
    near(s.ratio, .75f);
    assert(dm_botw_effective_rate(-1, 1)==30);
    assert(dm_botw_effective_rate(-1,60)==60);
    assert(dm_botw_effective_rate(60, 1)==30);
    assert(dm_botw_effective_rate(-1, 0)==-1);
    assert(dm_botw_effective_rate(0, 0)==30);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            c = tmp / 'case.c'
            c.write_text(code, encoding='utf-8')
            exe = tmp / 'case'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-I', str(DM / 'host'),
                            str(c), '-lm', '-o', str(exe)], check=True)
            for build, mode in ((V190, 190), (V160, 160)):
                with self.subTest(build=build):
                    rows, helper = prepare(build, CODE, STATE, mode==190)
                    image = bytearray(SIZE)
                    for off, _, word in rows:
                        struct.pack_into('<I', image, off, word)
                    struct.pack_into('<3I', image, CODE, *helper)
                    binary = tmp / 'main.bin'
                    binary.write_bytes(image)
                    offsets = [off for off, _, _ in rows] + [CODE, CODE+4, CODE+8]
                    subprocess.run([str(exe), str(binary), build, str(mode),
                                    *[hex(off) for off in offsets]], check=True, timeout=10)
