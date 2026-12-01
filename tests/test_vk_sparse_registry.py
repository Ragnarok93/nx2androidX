"""Sparse registry pages preserve slot identity without allocating ID gaps."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class SparseRegistry(unittest.TestCase):
    def test_sparse_pages_and_stable_history(self):
        code = r'''
#include <assert.h>
#include <limits.h>
#include "gfx_vk_sparse_registry.h"
typedef struct { uint64_t seq; int value; void *history; } slot;
int main(void) {
    vk_sparse_registry r = {.stride=sizeof(slot)};
    assert(!vk_sparse_slot(&r,0,0));
    assert(!vk_sparse_slot(&r,-1,1));
    assert(!vk_sparse_slot(&r,INT_MAX,0));
    assert(r.pages.n==0);
    slot *a=vk_sparse_slot(&r,1,1), *b=vk_sparse_slot(&r,63,1);
    assert(a && b && a!=b && r.pages.n==1);
    assert(!a->seq && !a->value && !a->history);
    a->seq=73; a->value=42; a->history=b;
    slot *high=vk_sparse_slot(&r,INT_MAX,1);
    assert(high && r.pages.n==2);
    high->value=18;
    assert(!vk_sparse_slot(&r,1<<25,0) && r.pages.n==2);
    assert(vk_sparse_slot(&r,INT_MAX-1,0));
    assert(!((slot*)vk_sparse_slot(&r,INT_MAX-1,0))->value);
    for(int i=1;i<=256;i++) {
        slot *s=vk_sparse_slot(&r,i*4096,1);
        assert(s && !s->value); s->value=i;
    }
    assert(r.pages.n==258);
    assert(vk_sparse_slot(&r,1,0)==a && a->seq==73 && a->value==42 && a->history==b);
    assert(vk_sparse_slot(&r,INT_MAX,0)==high && high->value==18);
    assert(vk_sparse_slot(&r,1,1)==a && r.pages.n==258);
    for(int i=1;i<=256;i++) assert(((slot*)vk_sparse_slot(&r,i*4096,0))->value==i);
    nvn_hm_clear(&r.pages,free); free(r.pages.keys); free(r.pages.vals);
    vk_sparse_registry invalid={.stride=SIZE_MAX};
    assert(!vk_sparse_slot(&invalid,1,1) && invalid.pages.n==0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp)/'case.c', Path(tmp)/'case'
            c.write_text(code)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=undefined','-I',str(ROOT/'nxnative/dm/android'),
                            '-I',str(ROOT/'nxnative/dm/gfx/nvn'),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
