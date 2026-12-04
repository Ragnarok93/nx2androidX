"""Guest file reads must never publish stale byte counts on Android errors."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "nxnative/dm/host"
HARNESS = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <pthread.h>
#include "fs_read_guard.h"
#define __ANDROID__ 1
#define HLE_FORCE(symbol, description, ret, name, ...) ret name(__VA_ARGS__)
#define LOG(...) ((void)0)
#define RES_OK 0
#define RES_FAIL 1
typedef int Result;
static uint8_t g_fmode[65536];
static FILE *g_fslog;
static pthread_mutex_t g_fslog_lock = PTHREAD_MUTEX_INITIALIZER;
static char *g_fdpath[4096];
static uint64_t g_t0_ns;
static uint64_t now_ns(void) { return 0; }
static struct { int fs; } g_flag;
static int scenario, calls, observed_error;
static int zon(void) { return scenario == 4; }
#define ZF(h) (1)
static int zf_read(int z, int fd, uint64_t off, void *buf, size_t sz, size_t *got) { *got = 2; return -1; }
static void dm_guest_write_prepare(void *b, size_t sz) {}
static void fs_note_save_read(uint64_t h, int64_t off, size_t want, size_t got, int error) { observed_error = error; }
static Result err_res(const char *s, const char *p) { return RES_FAIL; }
static ssize_t pread(int fd, void *buf, size_t n, int64_t off) {
    ++calls;
    if (scenario == 0) return (ssize_t)n;
    if ((scenario == 2 || scenario == 3) && calls == 1) return 2;
    if (scenario == 3) return 0;
    errno = EIO; return -1;
}
typedef uintptr_t vm_address_t, vm_size_t;
typedef struct { int protection; } vm_region_basic_info_data_64_t;
typedef int mach_msg_type_number_t, mach_port_t, kern_return_t;
typedef void *vm_region_info_t;
#define VM_REGION_BASIC_INFO_COUNT_64 0
#define VM_REGION_BASIC_INFO_64 0
#define MACH_PORT_NULL 0
#define KERN_SUCCESS 0
static int mach_task_self(void) { return 0; }
static int vm_region_64(int t, vm_address_t *ra, vm_size_t *rs, int flavor, vm_region_info_t vi, mach_msg_type_number_t *cnt, mach_port_t *obj) { return -1; }
'''
MAIN = r'''
int main(void) {
    unsigned char buf[8];
    for (scenario = 0; scenario < 5; ++scenario) {
        calls = observed_error = 0;
        size_t out = 12345;
        Result result = h_fs_ReadFile(&out, 3, 0, buf, sizeof buf);
        if (scenario == 0) assert(result == RES_OK && out == 8);
        else if (scenario == 3) assert(result == RES_OK && out == 2);
        else assert(result != RES_OK && out == 0);
        if (scenario == 1 || scenario == 2) assert(observed_error == EIO);
    }
    return 0;
}
'''


class ReadOutcome(unittest.TestCase):
    def test_success_eof_and_read_errors_publish_deterministic_counts(self):
        source = (HOST / "hle_fs.c").read_text(encoding="utf-8")
        start = source.index('HLE_FORCE("_ZN2nn2fs8ReadFileEPm')
        end = source.index('HLE_FORCE("_ZN2nn2fs9WriteFile', start)
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(HARNESS + source[start:end] + MAIN, encoding="utf-8")
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-pthread', '-I', str(HOST), str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
