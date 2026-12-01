"""Malformed 64-bit guest handles must never alias another host descriptor."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class FileHandleBounds(unittest.TestCase):
    def test_handle_operations_do_not_truncate(self):
        src = (ROOT/'nxnative/dm/host/hle_fs.c').read_text()
        start = src.index('HLE_FORCE("_ZN2nn2fs11GetFileSize')
        end = src.index('}', src.index('HLE_FORCE("_ZN2nn2fs15GetFileOpenMode',start))+1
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
typedef int Result;
#define RES_OK 0
#define RES_FAIL 1
static uint8_t g_fmode[65536],g_fsave[65536];
static struct {uint64_t raw;} *packed;
#define ZF(h) packed
static int zon(void){return 0;}
static void zf_close(int fd){(void)fd;}
static unsigned poisoned;
static void save_poison(int e){(void)e;poisoned++;}
static Result err_res(const char *a,const char *b){(void)a;(void)b;return RES_FAIL;}
'''
        if 'fs_handle_valid(' in src:
            fixture += '#include "fs_read_guard.h"\n'
        cases = r'''
int main(void){
    char path[]="/tmp/nx2a-fs-test-XXXXXX";
    int fd=mkstemp(path);assert(fd>0 && fd<65536);unlink(path);
    assert(write(fd,"abc",3)==3);g_fmode[fd]=3;g_fsave[fd]=1;
    uint64_t h=UINT64_C(0x100000000)+(unsigned)fd;
    int64_t size=-1;
    assert(h_fs_GetFileSize(&size,h)==RES_FAIL);
    assert(h_fs_SetFileSize(h,0)==RES_FAIL);
    assert(h_fs_GetFileOpenMode(h)==0);
    assert(h_fs_FlushFile(h)==RES_FAIL);
    h_fs_CloseFile(h);
    assert(fcntl(fd,F_GETFD)>=0 && g_fmode[fd]==3 && g_fsave[fd]==1 && !poisoned);
    assert(h_fs_GetFileSize(&size,fd)==RES_OK && size==3);
    assert(h_fs_SetFileSize(fd,2)==RES_OK);
    assert(h_fs_GetFileOpenMode(fd)==3 && h_fs_FlushFile(fd)==RES_OK);
    h_fs_CloseFile(fd);assert(fcntl(fd,F_GETFD)==-1 && !g_fmode[fd] && !g_fsave[fd]);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[start:end]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/host'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
