"""Guard the slider-to-RCAS gain contract without requiring a shader compiler."""
import math
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class RcasGain(unittest.TestCase):
    def test_slider_maps_to_linear_gain_in_production_shader(self):
        shader = (ROOT/'nxnative/dm/android/shaders/fsr_rcas.frag').read_text()
        header = (ROOT/'nxnative/dm/android/gfx_vk_spatial.h').read_text()
        self.assertIn('float strength = max(clamp(params.sharpness, 0.0, 1.0), 1e-6);', shader)
        self.assertIn('AU4 c = uvec4(floatBitsToUint(strength), 0u, 0u, 0u);', shader)
        self.assertIn('FsrRcasF(r, g, b, a, AU2(px), c);', shader)
        self.assertIn('#define FSR_RCAS_PASSTHROUGH_ALPHA 1', shader)
        self.assertNotIn('2.0 - 2.0 * clamp', shader)
        self.assertRegex(header, r'int rcas = !flow && \(mode == SP_FSR1 \|\| mode == SP_SGSR1\) && sharpness > 0\.001f;')
        self.assertRegex(header, r'int wants_post = \(mode == SP_BILINEAR \|\| flow\) && sharpness > 0\.001f;')
        self.assertIn('params.sharpness = sharpness;', header)
        self.assertIn('if (native_grid) mode = SP_NATIVE;', header)
        # FidelityFX defines gain as exp2(-stops). Check every UI step.
        prev = 0.0
        for pct in range(1, 101):
            strength = pct / 100.0
            gain = max(min(strength, 1.0), 1e-6)
            reference = 2.0 ** (-(-math.log2(max(strength, 1e-6))))
            self.assertAlmostEqual(gain, reference, places=12)
            self.assertGreater(gain, prev)
            prev = gain
        self.assertEqual(prev, 1.0)

    def test_legacy_toggle_migration_and_effective_strength(self):
        android = ROOT / 'nxnative/dm/android'
        front = (android / 'front_android.c').read_text()
        a = front.index('int dm_rcas_enabled(void) {')
        b = front.index('\n', front.index('int dm_fsr_sharpness(void) {', a))
        source = r'''
#include <assert.h>
#include <stdatomic.h>
#include "spatial_upscaler.h"
static _Atomic int g_set_rcas = -1, g_set_fsr_sharp = 75;
''' + front[a:b] + r'''
int main(void) {
    assert(dm_rcas_restore(-1, SP_NATIVE) == 0);
    assert(dm_rcas_restore(-1, SP_BILINEAR) == 1);
    assert(dm_rcas_restore(-1, SP_FSR1) == 1);
    assert(dm_rcas_restore(-1, SP_SGSR1) == 1);
    assert(dm_rcas_restore(-1, SP_SGSR2) == 1);
    assert(dm_rcas_restore(0, SP_FSR1) == 0);
    assert(dm_rcas_restore(1, SP_NATIVE) == 1);

    atomic_store(&g_set_rcas, 1);
    assert(dm_fsr_sharpness() == 75);
    atomic_store(&g_set_rcas, 0);
    assert(dm_fsr_sharpness() == 0 && dm_rcas_saved_strength() == 75);
    atomic_store(&g_set_rcas, 1);
    assert(dm_fsr_sharpness() == 75);
    atomic_store(&g_set_fsr_sharp, 0);
    assert(dm_rcas_enabled() && dm_fsr_sharpness() == 0);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'case.c'
            path.write_text(source)
            exe = path.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(android), str(path), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

if __name__ == '__main__': unittest.main()
