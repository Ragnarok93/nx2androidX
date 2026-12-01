"""Check the exact recording-size and fallback segment sizing helpers."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

NVN = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/nvn'


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class RecordBounds(unittest.TestCase):
    def test_checked_sizes_and_large_segments(self):
        code = r'''
#include <assert.h>
#include "nvn_record_bounds.h"
int main(void) {
    uint32_t aligned, need;
    assert(nvn_record_size(41,16,&aligned,&need) && aligned==48 && need==64);
    assert(nvn_record_size(8,0,&aligned,&need) && aligned==8 && need==8);
    assert(!nvn_record_size(0,16,&aligned,&need));
    assert(!nvn_record_size(UINT32_MAX,16,&aligned,&need));
    assert(!nvn_record_size(NVN_RECORD_CAP,16,&aligned,&need));
    assert(nvn_record_size(NVN_RECORD_CAP-16,16,&aligned,&need) && need==NVN_RECORD_CAP);
    assert(nvn_record_segment(4096,64)==4096);
    assert(nvn_record_segment(4096,5000)==8192);
    assert(nvn_record_segment(262144,262144)==262144);
    assert(nvn_record_segment(262144,262145)==266240);
    assert(nvn_record_segment(4096,262160)==266240);
    assert(nvn_record_segment(262144,NVN_RECORD_CAP)==NVN_RECORD_CAP);
    assert(!nvn_record_segment(262144,NVN_RECORD_CAP+1));
    assert(!nvn_record_segment(0,64));
    unsigned char buf[64];
    assert(nvn_record_fits(buf,buf+64,64));
    assert(!nvn_record_fits(buf+1,buf+64,64));
    assert(!nvn_record_fits(buf+64,buf,8));
    assert(!nvn_record_fits(0,buf+64,8));
    assert(!nvn_record_fits(buf,0,8));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            source, exe = Path(tmp)/'case.c', Path(tmp)/'case'
            source.write_text(code)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=undefined','-I',str(NVN),str(source),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
