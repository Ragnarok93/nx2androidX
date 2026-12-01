"""Check the live elapsed-time capability against the real TOTK rewriter stubs."""
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
import os

ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / 'nxnative/dm'
BUILD = '277178b7dba1b6d4949a84778d4abc58'
STATE = 0x3000000
PATCH = STATE + 0x4000
TEXT = STATE - 0x4000
SIZE = PATCH + 0x4000


class Context:
    def __init__(self):
        self.image = bytearray(SIZE)
        self.state = STATE
        self.next = PATCH
        self.render_scale = 0

    def here(self):
        return self.next

    def emit(self, word):
        struct.pack_into('<I', self.image, self.next, word)
        self.next += 4

    def site(self, offset, original):
        raw = bytes.fromhex(original)
        self.image[offset:offset + len(raw)] = raw

    def put(self, offset, words, reason):
        for i, word in enumerate(words):
            struct.pack_into('<I', self.image, offset + i * 4, word)


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class ZeldaElapsed(unittest.TestCase):
    def test_actual_rewriter_contract_and_live_policy(self):
        sys.path.insert(0, str(DM / 'tools'))
        try:
            frame_step = runpy.run_path(str(DM / 'games/0100F2C0115B6000/patches.py'))['FRAME_STEP'][BUILD]
        finally:
            sys.path.pop(0)
        images = []
        for target in ("apple","android"):
            ctx = Context()
            with patch.dict(os.environ, {"DM_TARGET":target}):
                frame_step(ctx)
            images.append(ctx.image)
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "zelda_elapsed_policy.h"
#define STATE 0x3000000u
#define PATCH (STATE + 0x4000u)
#define TEXT (STATE - 0x4000u)
#define SIZE (PATCH + 0x4000u)
#define BUILD "277178b7dba1b6d4949a84778d4abc58"
int main(int argc, char **argv) {
    assert(argc == 3);
    int variant=atoi(argv[2]);
    unsigned char *image = malloc(SIZE);
    assert(image);
    FILE *f = fopen(argv[1], "rb");
    assert(f && fread(image, 1, SIZE, f) == SIZE);
    fclose(f);
    assert(dm_zelda_elapsed_verify(BUILD, image, SIZE, TEXT, PATCH, STATE)==variant);
    assert(!dm_zelda_elapsed_verify("other", image, SIZE, TEXT, PATCH, STATE));
    assert(!dm_zelda_elapsed_verify(BUILD, image, SIZE, TEXT, PATCH, STATE+4));
    assert(!dm_zelda_elapsed_verify(BUILD, image, PATCH, TEXT, PATCH, STATE));
    assert(!dm_zelda_elapsed_verify(BUILD, image, SIZE, TEXT, -1, STATE));
    // Every word of the first clock stub, and the guest's timing readers
    // and movie hooks, must be verified, not just the module's build ID.
    for (unsigned i=0; i<4*(variant==2?58:55); i+=4) {
        image[PATCH+i] ^= 1;
        assert(!dm_zelda_elapsed_verify(BUILD, image, SIZE, TEXT, PATCH, STATE));
        image[PATCH+i] ^= 1;
    }
    const unsigned sites[] = {0x2db18c, 0x2daa54, 0x2daa6c, 0x3e562c,
                              0x3e5638, 0x1fbc80, 0x1fbc84, 0xbe14a8,
                              0x2b36100, 0x2b33918};
    for (unsigned i=0; i<sizeof sites/sizeof sites[0]; ++i) {
        image[sites[i]] ^= 1;
        assert(!dm_zelda_elapsed_verify(BUILD, image, SIZE, TEXT, PATCH, STATE));
        image[sites[i]] ^= 1;
    }
    assert(dm_zelda_elapsed_verify(BUILD, image, SIZE, TEXT, PATCH, STATE));
    free(image);
    assert(dm_zelda_elapsed_cap(30) == 30.0f);
    assert(dm_zelda_elapsed_cap(40) == 40.0f);
    assert(dm_zelda_elapsed_cap(60) == 60.0f);
    assert(dm_zelda_elapsed_cap(-1) == 19200000.0f);
    assert(dm_zelda_elapsed_cap(0) == 0.0f);
    assert(dm_zelda_elapsed_cap(123) == 0.0f);
    for (int rate=-1; rate<=60; ++rate) {
        if (rate!=-1 && rate!=0 && rate!=30 && rate!=40 && rate!=60) continue;
        assert(dm_zelda_elapsed_effective(rate, 0) == rate);
        assert(dm_zelda_elapsed_effective(rate, 1) == (rate ? 30 : 0));
        assert(dm_zelda_elapsed_effective(rate, 60) == (rate ? 60 : 0));
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            image = tmp / 'main.bin'
            c = tmp / 'case.c'
            c.write_text(code, encoding='utf-8')
            exe = tmp / 'case'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(DM / 'host'), str(c), '-o', str(exe)], check=True)
            for variant,data in enumerate(images,1):
                image.write_bytes(data)
                subprocess.run([str(exe),str(image),str(variant)],check=True,timeout=10)
