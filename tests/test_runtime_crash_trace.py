"""Verify the retained ring after process death and reject torn snapshots."""
import io
import os
from pathlib import Path
import shutil
import signal
import subprocess
import tempfile
import unittest
import zipfile

from devtools import trace_runtime as trace


class CrashTailTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc') and os.name == 'posix', 'POSIX C compiler required')
    def test_wrapped_tail_survives_process_death_and_rotation(self):
        android = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            writer = root / 'writer.c'
            writer.write_text(r'''
#include "crash_trace.h"
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv) {
    (void)argc;
    dm_crash_trace_start(argv[1]);
    int count = atoi(argv[2]);
    for (int i = 1; i <= count; ++i)
        dm_crash_trace_record(DM_TRACE_OUTPUT_SUBMIT, 10000 + i, i, i + 1, 0);
    kill(getpid(), SIGKILL);
    return 1;
}
''')
            executable = root / 'writer'
            subprocess.run(['cc', '-D_GNU_SOURCE', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
                            '-I', str(android), str(writer), str(android / 'crash_trace.c'),
                            '-o', str(executable)], check=True)
            for count in (530, 2):
                result = subprocess.run([str(executable), str(root), str(count)])
                self.assertEqual(result.returncode, -signal.SIGKILL)

            previous = trace.crash_trace_report((root / 'crash_trace.prev.bin').read_bytes())
            current = trace.crash_trace_report((root / 'crash_trace.bin').read_bytes())
            self.assertEqual(previous['incomplete_slots'], 0)
            self.assertEqual([r['sequence'] for r in previous['events']], list(range(19, 531)))
            self.assertEqual([r['source'] for r in current['events']], [1, 2])

    def test_rejects_torn_wrong_slot_and_bad_checksum_records_in_archive(self):
        record = trace.CRASH_TRACE_RECORD
        header = trace.CRASH_TRACE_HEADER
        blob = bytearray(header.size + 512 * record.size)
        header.pack_into(blob, 0, b'DMTAIL01', 512, record.size, 10)
        record.pack_into(blob, header.size, 1, 5, 25, 42, 62, 0, 1 ^ 5 ^ 25 ^ 42 ^ 62)
        record.pack_into(blob, header.size + record.size, (1 << 63) | 2, 5, 25, 42, 62, 0, 0)
        record.pack_into(blob, header.size + 2 * record.size, 3, 5, 25, 42, 62, 0, 0)
        record.pack_into(blob, header.size + 3 * record.size, 5, 5, 25, 42, 62, 0, 25 ^ 42 ^ 62)
        data = io.BytesIO()
        with zipfile.ZipFile(data, 'w') as archive:
            archive.writestr('crash/crash_trace.bin', blob)
            archive.writestr('crash/crash_trace.prev.bin', b'truncated')
        with zipfile.ZipFile(data) as archive:
            current, previous = trace.archive_report(archive)
        self.assertEqual(current['incomplete_slots'], 3)
        self.assertEqual([row['event'] for row in current['events']], ['wsi_result'])
        self.assertEqual(previous['error'], 'incorrect crash trace size')

    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_fault_instruction_excerpt_stays_within_guest_text(self):
        source = (Path(__file__).resolve().parents[1] /
                  'nxnative/dm/host/crash.c').read_text()
        start = source.index('static void crash_guest_text(')
        end = source.index('\n#endif', start)
        stub = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef size_t vm_size_t;
typedef uintptr_t vm_address_t;
enum { KERN_SUCCESS = 0 };
static unsigned mach_task_self(void) { return 0; }
typedef struct {
    unsigned char *base;
    uint64_t size, text_end;
    char name[16], build_id[33];
} module_t;
static uint32_t image[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static module_t main_module = {(unsigned char *)image, sizeof image, 36,
                               "main", "00000000000000000000000000000001"};
static module_t *module_of(const void *p) {
    uintptr_t address = (uintptr_t)p, base = (uintptr_t)image;
    return address >= base && address - base < sizeof image ? &main_module : NULL;
}
static int vm_read_overwrite(unsigned task, vm_address_t address, vm_size_t size,
                             vm_address_t out, vm_size_t *actual) {
    (void)task;
    memcpy((void *)out, (void *)address, size);
    *actual = size;
    return KERN_SUCCESS;
}
'''
        driver = r'''
int main(void) {
    uintptr_t base = (uintptr_t)image;
    crash_guest_text("pc", base);
    crash_guest_text("lr_minus_4", base + 32);
    crash_guest_text("data", base + 36);
    crash_guest_text("unaligned", base + 1);
    crash_guest_text("unmapped", 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            unit = root / 'excerpt.c'
            unit.write_text(stub + source[start:end] + driver)
            executable = root / 'excerpt'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            str(unit), '-o', str(executable)], check=True)
            lines = subprocess.run([str(executable)], check=True, text=True,
                                   capture_output=True).stderr.splitlines()
        self.assertEqual(len(lines), 2)
        self.assertIn('offset=0 start=0 words=00000000,00000001', lines[0])
        self.assertTrue(lines[0].endswith('00000007'))
        self.assertIn('offset=0x20 start=0x14 words=00000005,00000006,00000007,00000008', lines[1])
