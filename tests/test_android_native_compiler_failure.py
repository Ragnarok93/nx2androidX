"""Exercise compiler failure reporting without requiring an Android NDK."""
import ast
from pathlib import Path
import signal
import subprocess
import unittest

SRC = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/build.py'

class NativeCompilerFailure(unittest.TestCase):
    def setUp(self):
        tree = ast.parse(SRC.read_text())
        selected = [n for n in tree.body if isinstance(n, ast.FunctionDef)
                    and n.name in ('compiler_output', 'compiler_preflight')]
        ns = dict(subprocess=subprocess, signal=signal, Path=Path)
        exec(compile(ast.Module(body=selected, type_ignores=[]), str(SRC), 'exec'), ns)
        self.report = ns['compiler_output']

    def test_stdout_only_error_is_not_lost(self):
        r = subprocess.CompletedProcess(['clang'], 1, 'loader error on stdout\n', '')
        self.assertIn('loader error on stdout', self.report(r))
        self.assertIn('exit 1', self.report(r))

    def test_signal_is_reported_even_with_no_output(self):
        r = subprocess.CompletedProcess(['clang'], -9, '', '')
        self.assertIn('SIGKILL', self.report(r))
        self.assertIn('no compiler output', self.report(r))

    def test_stderr_and_stdout_are_retained(self):
        r = subprocess.CompletedProcess(['clang'], 1, 'stdout', 'stderr')
        self.assertIn('stdout', self.report(r))
        self.assertIn('stderr', self.report(r))

    def test_success_output_not_labeled_failure(self):
        r = subprocess.CompletedProcess(['clang'], 0, '', 'warning')
        self.assertEqual(self.report(r), 'warning')

    def test_preflight_runs_before_source_build(self):
        s = SRC.read_text()
        self.assertLess(s.index('compiler_preflight(CC, CC_EXTRA, TARGET, out)'), s.index('common_objs, failed = build(common_files)'))
        self.assertIn('return s, o, r.returncode, compiler_output(r)', s)

if __name__ == '__main__':
    unittest.main()
