"""Wide host handles must not escape into the shader-visible C2 ABI."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class WidePoolHandles(unittest.TestCase):
    def test_independent_host_ids_and_legacy_c2_words(self):
        code = r'''
#include <assert.h>
#include "gfx_vk_pool_handle.h"
int main(void) {
    uint64_t small=vk_pool_local_handle((3u<<20)|7,256,4096);
    assert(small==((4099ull<<20)|263));
    assert(vk_host_tid(small)==263 && vk_host_sid(small)==4099);
    assert(vk_pool_c2_word(small,(3u<<20)|7)==small);
    uint64_t wide=vk_pool_local_handle((3u<<20)|7,0x100000,4096);
    assert(wide && wide!=small);
    assert(vk_host_tid(wide)==0x100007 && vk_host_sid(wide)==4099);
    assert(vk_pool_c2_word(wide,(3u<<20)|7)==((3u<<20)|7));
    assert(vk_host_tid(vk_pool_local_handle(1,INT32_MAX-1,0))==INT32_MAX);
    assert(vk_host_sid(vk_pool_local_handle((1u<<20)|1,INT32_MAX-1,INT32_MAX-1))==INT32_MAX);
    assert(!vk_pool_local_handle(2,INT32_MAX-1,0));
    assert(!vk_pool_local_handle(2u<<20,0,INT32_MAX-1));
    assert(!vk_pool_local_handle(0,INT32_MAX,INT32_MAX));
    assert(!vk_pool_c2_word(0,0xffffffffu));
    assert(vk_host_tid(0)==0 && vk_host_sid(0)==0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp)/'case.c', Path(tmp)/'case'
            c.write_text(code)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=undefined','-I',str(ROOT/'nxnative/dm/android'),
                            str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
