"""Restoration of guest pools must skip unreadable pages without losing live bytes."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class PoolUnmapped(unittest.TestCase):
    def test_unmapped_copyback(self):
        header = ROOT/'nxnative/dm/android/gfx_vk_pool_restore.h'
        src = r'''#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <sys/mman.h>
#include <string.h>
#include "gfx_vk_pool_restore.h"
static uint64_t hole;
static unsigned queries;
static int64_t unmapped(uint64_t a,size_t n){++queries;return n && a<hole+4096 && hole<a+n;}
int main(void){
    uint8_t *p=mmap(NULL,12288,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(p!=MAP_FAILED);memset(p,0x5a,12288);hole=(uintptr_t)p+4096;
    assert(!mprotect(p+4096,4096,PROT_NONE));
    uint8_t dst[12288];memset(dst,0xc3,sizeof dst);
    vk_pool_copy_guest(dst,p,12288,unmapped);
    assert(dst[0]==0x5a&&dst[4095]==0x5a&&dst[4096]==0xc3&&dst[8191]==0xc3&&dst[8192]==0x5a);
    // A non-page-aligned range must not touch either side of a hole.
    vk_pool_copy_guest(dst,p+4095,4098,unmapped);
    assert(dst[0]==0x5a&&dst[4097]==0x5a);
    assert(!vk_pool_restore_anon_checked(p,12288,unmapped));
    assert(p[0]==0x5a&&p[4095]==0x5a&&p[4096]==0&&p[8191]==0&&p[8192]==0x5a);
    hole=0;queries=0;vk_pool_copy_guest(dst,p,12288,unmapped);assert(queries==1);
    assert(!munmap(p,12288));return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(src);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(header.parent),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
