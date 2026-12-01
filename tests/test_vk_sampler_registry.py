"""Exercise sparse sampler registration and historical snapshots."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'),'host compiler required')
class SamplerRegistry(unittest.TestCase):
    def test_sparse_sampler_history(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe=Path(tmp)/'test'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/android'),'-I',str(ROOT/'nxnative/dm/gfx/nvn'),
                            str(ROOT/'tests/vk_sampler_registry.c'),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
