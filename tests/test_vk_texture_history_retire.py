"""Idle texture history retirement without rewriting registrations."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class TextureHistoryRetire(unittest.TestCase):
    def test_bounded_idle_retirement(self):
        source = r'''#include <assert.h>
#include <stdint.h>
typedef struct { int value; } tex_t;
typedef struct { int value; } view_t;
#include "gfx_vk_texture_history.h"
int main(void) {
    treg_t entries[5]={0}, *tail=NULL;
    uint64_t bytes=0; tex_t t={1};
    for(int i=0;i<5;i++) {
        t.value=1;
        assert(treg_replace(&entries[i],&t,NULL,0,0,&bytes));
        t.value=2;
        assert(treg_replace(&entries[i],&t,NULL,i+1,0,&bytes));
        treg_track(&tail,&entries[i]); treg_track(&tail,&entries[i]);
    }
    uint64_t before=bytes;
    assert(before && treg_resolve(&entries[0],1)->t.value==1);
    treg_sweep(&tail,0,100,&bytes);
    assert(bytes==before && tail);
    treg_sweep(&tail,3,2,&bytes);
    assert(!entries[0].cap && !entries[1].cap && entries[2].cap);
    assert(treg_resolve(&entries[3],4)->t.value==1);
    assert(treg_resolve(&entries[0],4)->t.value==2);
    treg_sweep(&tail,5,100,&bytes);
    assert(!tail && !bytes);
    for(int i=0;i<5;i++) assert(!entries[i].cap && !entries[i].next && treg_resolve(&entries[i],6)->t.value==2);
    t.value=3;
    assert(treg_replace(&entries[0],&t,NULL,7,5,&bytes));
    treg_track(&tail,&entries[0]);
    treg_sweep(&tail,6,2,&bytes);
    assert(tail && treg_resolve(&entries[0],7)->t.value==2);
    treg_sweep(&tail,7,2,&bytes);
    assert(!tail && !bytes && treg_resolve(&entries[0],8)->t.value==3);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(source)
            exe = p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
