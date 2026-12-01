"""Registry diagnostics account for owned pages and hash storage, not ID gaps."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class RegistryAccounting(unittest.TestCase):
    def test_owned_storage(self):
        code = r'''
#include <assert.h>
#include <limits.h>
#include "gfx_vk_sparse_registry.h"
int main(void) {
    vk_sparse_registry r={.stride=24};
    assert(vk_sparse_registry_bytes(&r)==0);
    assert(!vk_sparse_slot(&r,INT_MAX,0));
    assert(vk_sparse_registry_bytes(&r)==0);
    assert(vk_sparse_slot(&r,1,1));
    uint64_t one=64*24+64*(sizeof(uint32_t)+sizeof(void*));
    assert(vk_sparse_registry_bytes(&r)==one);
    assert(vk_sparse_slot(&r,63,1));
    assert(vk_sparse_registry_bytes(&r)==one);
    assert(vk_sparse_slot(&r,INT_MAX,1));
    assert(vk_sparse_registry_bytes(&r)==one+64*24);
    for (int i=1;i<=48;i++) assert(vk_sparse_slot(&r,64*i,1));
    assert(r.pages.n==50 && r.pages.cap==128);
    assert(vk_sparse_registry_bytes(&r)==50*64*24+128*(sizeof(uint32_t)+sizeof(void*)));
    nvn_hm_clear(&r.pages,free);
    assert(vk_sparse_registry_bytes(&r)==128*(sizeof(uint32_t)+sizeof(void*)));
    free(r.pages.keys);free(r.pages.vals);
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
