"""Exercise the production window scaling code with a surfaceless EGL context."""
import ctypes.util
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


class GLResolution(unittest.TestCase):
    def test_window_resize(self):
        if not all(ctypes.util.find_library(lib) for lib in ('EGL', 'GLESv2')):
            self.skipTest('needs EGL and OpenGL ES')
        source = (DM / 'android/gl_android.c').read_text()
        types = source[source.index('typedef uint32_t GLenum'):source.index('// ---------- the device')]
        constants = source[source.index('enum { GL_TEXTURE_2D'):source.index('// BC formats')]
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, 'gl_types.inc').write_text(types + constants)
            exe = Path(tmp) / 'gl'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', tmp,
                            '-I', DM / 'android', '-I', DM / 'gfx/nvn',
                            Path(__file__).with_name('resolution_gl.c'), '-l:libEGL.so.1',
                            '-l:libGLESv2.so.2', '-o', exe], check=True)
            result = subprocess.run([exe], env=dict(os.environ, EGL_PLATFORM='surfaceless',
                                                     LIBGL_ALWAYS_SOFTWARE='1'))
            if result.returncode == 77:
                self.skipTest('no surfaceless EGL driver')
            self.assertEqual(result.returncode, 0)
