"""SGPU telemetry uses read-only, identified devfreq nodes and rejects malformed samples."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class SgpuFreq(unittest.TestCase):
    def test_read_only_discovery(self):
        code=r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include "gfx_vk_sgpu_freq.h"
int main(int argc,char **argv){
    assert(argc==2);char path[1024];
    assert(vk_sgpu_freq_find(argv[1],path,sizeof path));
    assert(strstr(path,"18500000.gpu"));
    assert(vk_sgpu_freq_read(path,"cur_freq")==702000000);
    assert(vk_sgpu_freq_read(path,"min_freq")==252000000);
    assert(vk_sgpu_freq_read(path,"max_freq")==1095000000);
    assert(!vk_sgpu_freq_read(path,"missing"));
    assert(!vk_sgpu_freq_read(path,"invalid"));
    assert(!vk_sgpu_freq_read(path,"negative"));
    assert(!vk_sgpu_freq_read(path,"negative_wrap"));
    assert(!vk_sgpu_freq_read(path,"overflow"));
    assert(!vk_sgpu_freq_read(path,"plus"));
    assert(!vk_sgpu_freq_read(path,"zero"));
    assert(!vk_sgpu_freq_read(path,"over_limit"));
    assert(vk_sgpu_freq_read(path,"limit")==10000000000ull);
    assert(!vk_sgpu_freq_find(argv[1],path,2));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            for name in ('unrelated','18500000.gpu','invalid.sgpu'):
                (root/name).mkdir()
            (root/'unrelated/cur_freq').write_text('1000000000\n')
            (root/'invalid.sgpu/cur_freq').write_text('invalid\n')
            gpu=root/'18500000.gpu'
            (gpu/'device').mkdir()
            (gpu/'device/driver').symlink_to('/sys/bus/platform/drivers/sgpu')
            for name,value in {'cur_freq':'702000000','min_freq':'252000000',
                    'max_freq':'1095000000','invalid':'7 junk','negative':'-7',
                    'negative_wrap':'-18446744073709551615','overflow':'18446744073709551616',
                    'plus':'+702000000','zero':'0','over_limit':'10000000001',
                    'limit':' 10000000000 '}.items():
                (gpu/name).write_text(value+'\n')
            c=root/'case.c';c.write_text(code);exe=root/'case'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/android'),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe),str(root)],check=True,timeout=5)
