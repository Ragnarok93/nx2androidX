"""Exercise the production descriptor namespace allocator with UBSan."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'),'host compiler required')
class DescriptorNamespace(unittest.TestCase):
    def test_namespace_lifetime_and_capacity(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe=Path(tmp)/'test'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/gfx/nvn'),
                            str(ROOT/'tests/nvn_dpool_namespace.c'),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
