"""Ordinary gameplay breadcrumbs use the existing bounded mapped crash ring."""
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "nxnative/dm/android"

class CrashTraceOrdinaryGameplay(unittest.TestCase):
    def test_unarmed_ring_survives_process_exit_and_rotates(self):
        code = r'''
#include <assert.h>
#include <unistd.h>
#include "crash_trace.h"
int main(int argc, char **argv) {
    assert(argc == 2);
    assert(!dm_crash_trace_available());
    dm_crash_trace_start(argv[1]);
    assert(dm_crash_trace_available());
    assert(!dm_crash_trace_armed());
    for (uint64_t i = 1; i <= 700; ++i)
        dm_crash_trace_record(DM_TRACE_REPLAY_SUBMIT, i, i, i+1, 2);
    dm_crash_trace_arm(1);
    assert(dm_crash_trace_armed());
    dm_crash_trace_arm(0);
    assert(!dm_crash_trace_armed());
    assert(dm_crash_trace_available());
    _exit(0);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "case.c"
            src.write_text(code)
            exe = root / "case"
            subprocess.run(["cc", "-D_POSIX_C_SOURCE=200809L", "-std=c11",
                            "-Wall", "-Wextra", "-Werror", "-pthread",
                            "-I", str(NATIVE), str(src),
                            str(NATIVE / "crash_trace.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe), tmp], check=True, timeout=5)
            trace = (root / "crash_trace.bin").read_bytes()
            magic, capacity, size, start = struct.unpack_from("<8sQQQ", trace)
            self.assertEqual((magic, capacity, size), (b"DMTAIL01", 512, 56))
            self.assertGreater(start, 0)
            self.assertEqual(len(trace), 32 + capacity * size)
            sequences = []
            for seq, event, ts, ticket, serial, detail, checksum in struct.iter_unpack("<7Q", trace[32:]):
                self.assertEqual(checksum, seq ^ event ^ ts ^ ticket ^ serial ^ detail)
                self.assertEqual((event, ts, ticket, serial, detail), (8, seq, seq, seq+1, 2))
                sequences.append(seq)
            self.assertEqual(sorted(sequences), list(range(189, 701)))
            subprocess.run([str(exe), tmp], check=True, timeout=5)
            self.assertEqual((root / "crash_trace.prev.bin").read_bytes(), trace)

    def test_replay_and_present_recording_not_capture_gated(self):
        core = (NATIVE / "gfx_vk_core.c").read_text()
        present = (NATIVE / "gfx_vk_present.c").read_text()
        for event in ("COMPLETE", "SUBMIT"):
            self.assertRegex(core, r"if \(dm_crash_trace_available\(\)\)\s+dm_crash_trace_record\(DM_TRACE_REPLAY_" + event)
        self.assertIn("if (source && dm_crash_trace_available())", present)
        self.assertIn("int trace_output = source_ticket && period >= 0 && dm_crash_trace_available();", present)
        self.assertRegex(present, r"trace\.has_image = im != NULL;\s*}\s*#ifdef __ANDROID__\s*crash_trace_present\(DM_TRACE_SOURCE,")
