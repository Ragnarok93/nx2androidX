"""Check pool-local deferred handles and descriptor memo invalidation."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class PoolHandle(unittest.TestCase):
    def test_pool_local_fields_and_generation(self):
        source = r'''
#include <assert.h>
#include <string.h>
#include "gfx_vk_pool_handle.h"
int main(void) {
    uint64_t original[3] = {0x100000000ull | (3ull<<20) | 7, 4ull<<20, 0};
    uint64_t copy[3];
    memcpy(copy, original, sizeof copy);
    vk_pool_resolve_deferred(copy, 3, 256, 4096);
    assert(copy[0] == ((4099ull<<20)|263));
    assert(copy[1] == (4100ull<<20) && copy[2]==0);
    assert(original[0] == (0x100000000ull | (3ull<<20) | 7));
    memcpy(copy, original, sizeof copy);
    vk_pool_resolve_deferred(copy, 3, 512, 8192);
    assert(copy[0] == ((8195ull<<20)|519));
    assert(vk_pool_local_handle(0, 123, 456)==0);
    assert(vk_host_tid(vk_pool_local_handle(0xfffff, 1, 0))==0x100000);
    assert(vk_pool_local_handle(1ull<<20, -1, 0)==0);
    assert(vk_pool_local_handle(1, 0, -1)==0);
    int base=0;
    uint64_t gen[6]={1,2,3,4,5,6};
    vk_pool_select(&base, 256, gen);
    assert(base==256);
    for (int i=0;i<6;i++) assert(gen[i]==(uint64_t)i+2);
    vk_pool_select(&base, 256, gen);
    for (int i=0;i<6;i++) assert(gen[i]==(uint64_t)i+2);
    vk_pool_select(&base, 0, gen);
    assert(base==0);
    for (int i=0;i<6;i++) assert(gen[i]==(uint64_t)i+3);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp)/'case.c', Path(tmp)/'case'
            c.write_text(source)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=undefined','-I',str(ROOT/'nxnative/dm/android'),
                            str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
