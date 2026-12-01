"""Video PTS cadence, lifecycle and ambiguity guards."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('cc'),'host compiler required')
class MovieCadence(unittest.TestCase):
    def test_decoder_cadence(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe=Path(tmp)/'test'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-I',str(ROOT/'nxnative/dm/host'),
                            str(ROOT/'tests/movie_cadence.c'),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
