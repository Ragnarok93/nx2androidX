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
