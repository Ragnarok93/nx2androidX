"""Imported shader-map reconciliation must not accept changed shaders."""
import unittest
from porter.upstream import nsp

H = b'package\tindex\tstage\tdm_ctl_sha16\tsource\n'
A = b'vs_game.bin\t0\tvertex\t0000000000000001\told#UE\n'
B = b'ps_game.bin\t0\tpixel\t0000000000000002\told#UE\n'


class ShaderMapReconciliation(unittest.TestCase):
    def test_provenance_and_package_layout_change(self):
        new = H + B.replace(b'old#UE', b'new#UE') + A.replace(b'vs_game', b'vs_engine')
        self.assertEqual(nsp.verify_shader_map_identity(H + A + B, new), 2)

    def test_equal_count_different_key_is_rejected(self):
        with self.assertRaisesRegex(nsp.BuildError, '1 missing, 1 extra'):
            nsp.verify_shader_map_identity(H + A + B, H + A + B.replace(b'0000000000000002', b'0000000000000003'))

    def test_stage_change_is_rejected(self):
        with self.assertRaisesRegex(nsp.BuildError, '1 changed stages'):
            nsp.verify_shader_map_identity(H + A + B, H + A + B.replace(b'pixel', b'vertex'))

    def test_duplicate_and_invalid_position_are_rejected(self):
        for bad in (H + A + A, H + A.replace(b'\t0\t', b'\t1\t')):
            with self.assertRaises(nsp.BuildError):
                nsp.verify_shader_map_identity(H + A, bad)
