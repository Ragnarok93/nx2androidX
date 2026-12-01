"""Direct and inherited descriptor binds share a raw guest handle shadow."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class DirectPoolHandles(unittest.TestCase):
    def test_rebase_existing_bindings_and_lookahead_copy(self):
        source = r'''
#include <assert.h>
#include <string.h>
#include "gfx_vk_pool_handle.h"
int main(void) {
    uint32_t raw[4]={0}; uint64_t resolved[4]={0};
    assert(vk_pool_bind_slot(&raw[0],&resolved[0],0x100000000ull|(3ull<<20)|7,256,4096));
    assert(raw[0]==((3u<<20)|7) && resolved[0]==((4099ull<<20)|263));
    assert(!vk_pool_bind_slot(&raw[0],&resolved[0],(3ull<<20)|7,256,4096));
    assert(vk_pool_bind_slot(&raw[1],&resolved[1],4ull<<20,256,4096));
    assert(vk_pool_bind_slot(&raw[2],&resolved[2],9,256,4096));
    uint64_t look[4]; memcpy(look,resolved,sizeof look);
    vk_pool_rebase_slots(raw,look,4,512,8192);
    assert(look[0]==((8195ull<<20)|519));
    assert(look[1]==(8196ull<<20) && look[2]==521 && look[3]==0);
    assert(resolved[0]==((4099ull<<20)|263));
    vk_pool_rebase_slots(raw,resolved,4,512,8192);
    assert(memcmp(look,resolved,sizeof look)==0);
    vk_pool_rebase_slots(raw,resolved,4,0xfffff,8192);
    assert(vk_host_tid(resolved[0])==0x100006 && vk_host_sid(resolved[0])==8195 && raw[0]==((3u<<20)|7));
    vk_pool_rebase_slots(raw,resolved,4,INT32_MAX,8192);
    assert(resolved[0]==0 && raw[0]==((3u<<20)|7));
    vk_pool_rebase_slots(raw,resolved,4,0,0);
    assert(resolved[0]==raw[0] && resolved[1]==raw[1] && resolved[2]==raw[2]);
    assert(vk_pool_bind_slot(&raw[0],&resolved[0],0,0,0));
    assert(!raw[0] && !resolved[0]);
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
