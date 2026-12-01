"""Opening a guest file with stdin closed must still produce a nonzero handle."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class OpenFd(unittest.TestCase):
    def test_descriptor_zero_is_not_published(self):
        src = (ROOT/'nxnative/dm/host/hle_fs.c').read_text()
        start = src.index('HLE_FORCE("_ZN2nn2fs8OpenFile')
        end = src.index('\n', src.index('g_fmode[fd] = (uint8_t)mode;',start))
        fixture = r'''#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <assert.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#define __ANDROID__ 1
#define HLE_FORCE(sym,desc,ret,name,...) ret name(__VA_ARGS__)
#define HP(path) const char *hp=path
#define RW() ((void)0)
#define die(...) abort()
typedef int Result;
#define RES_OK 0
#define RES_FAIL 1
#define RES_PATH_NOT_FOUND 2
#define MODE_READ 1
#define MODE_WRITE 2
#define MODE_APPEND 4
static uint8_t g_fmode[65536];
static Result err_res(const char *a,const char *b){(void)a;(void)b;return RES_FAIL;}
'''
        cases = r'''
    return RES_OK;
}
int main(void){
    close(0);
    uint64_t out=999;
    assert(h_fs_OpenFile(&out,"/dev/null",MODE_READ)==RES_OK);
    assert(out>0 && out<65536 && g_fmode[out]==MODE_READ);
    assert(fcntl((int)out,F_GETFD)>=0);
    assert(fcntl(0,F_GETFD)==-1);
    close((int)out);
    assert(h_fs_OpenFile(&out,"/tmp",MODE_READ)==RES_PATH_NOT_FOUND);
    assert(fcntl(0,F_GETFD)==-1);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
