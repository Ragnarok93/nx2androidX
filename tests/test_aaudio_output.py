"""Run the Android output unit against a host-side AAudio device."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


class AAudioOutput(unittest.TestCase):
    def test_fifo_and_burst_detection(self):
        self.run_case('pacer.c')

    def test_output_routes(self):
        self.run_case('output.c')

    def run_case(self, name):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed')
        tests = Path(__file__).resolve().parent
        compat = tests.parent / 'nxnative/dm/android/compat'
        with tempfile.TemporaryDirectory() as tmp:
            # The fake declarations and driver live together in output.c.
            for path in ('android/log.h', 'aaudio/AAudio.h'):
                header = Path(tmp) / path
                header.parent.mkdir()
                header.touch()
            exe = Path(tmp) / 'output'
            subprocess.run([cc, '-std=c11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror',
                            '-pthread', '-I', tmp, '-I', str(compat), '-I', str(compat / 'include'),
                            str(tests / 'aaudio' / name), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=20)


if __name__ == '__main__':
    unittest.main()
