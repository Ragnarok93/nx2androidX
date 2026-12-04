"""Independent RCAS remains active on Auto downsampling and native grids."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
ANDROID = ROOT / 'nxnative/dm/android'


class AutoDownsampleRcas(unittest.TestCase):
    def test_non_enlarging_admission(self):
        source = r'''
#include <assert.h>
#include "gfx_vk_reconstruction_limits.h"
int main(void) {
    assert(dm_recon_non_enlarging_bypass(1,0,0));
    assert(!dm_recon_non_enlarging_bypass(1,0,0.5f));
    assert(dm_recon_non_enlarging_bypass(0,0,0));
    assert(!dm_recon_non_enlarging_bypass(0,0,0.5f));
    assert(!dm_recon_non_enlarging_bypass(0,1,0));
    assert(!dm_recon_non_enlarging_bypass(0,1,1));
    assert(dm_recon_non_enlarging_bypass(1,1,0));
    assert(dm_recon_non_enlarging_bypass(0,0,0.001f));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / 'case.c'
            exe = path.with_suffix('')
            path.write_text(source)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(ANDROID),str(path),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
        implementation = (ANDROID / 'gfx_vk_spatial.h').read_text()
        self.assertIn('dm_recon_non_enlarging_bypass(native_grid, g_spatial.explicit_target, sharpness)', implementation)
        self.assertLess(implementation.index('if ((native_grid || implicit_downsample) && !post)'),
                        implementation.index('int output_ready = spatial_image_matches(output'))
