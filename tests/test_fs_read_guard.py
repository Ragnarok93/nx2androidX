"""Host read range and bounded save-read diagnostics regression."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ReadGuard(unittest.TestCase):
    def test_read_arguments_and_sampling(self):
        source = r'''#include <assert.h>
#include "fs_read_guard.h"
int main(void) {
    assert(fs_read_args_valid(3,0,0,65536));
    assert(fs_read_args_valid(65535,INT64_MAX,0,65536));
    assert(fs_read_args_valid(3,INT64_MAX-1,1,65536));
    assert(!fs_read_args_valid(0,0,1,65536));
    assert(!fs_read_args_valid(65536,0,1,65536));
    assert(!fs_read_args_valid(UINT64_C(0x100000003),0,1,65536));
    assert(!fs_read_args_valid(3,-1,1,65536));
    assert(!fs_read_args_valid(3,INT64_MAX,1,65536));
    assert(!fs_read_args_valid(3,1,UINT64_MAX,65536));
    unsigned reports=0;
    for(uint64_t i=1;i<=1000000;i++) reports+=fs_save_read_report(i);
    assert(reports==31);
    assert(fs_save_read_report(16) && !fs_save_read_report(17));
    assert(fs_save_read_report(32) && !fs_save_read_report(33));
    assert(!fs_save_read_report(0));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(source)
            exe = p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/host'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
