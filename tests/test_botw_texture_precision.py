"""BOTW-only Maxwell texture-coordinate precision policy and transform contract."""
import math
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / 'nxnative/dm'
SHADER = DM / 'third_party/ryujinx/src/Ryujinx.Graphics.Shader'
class BotwTexturePrecision(unittest.TestCase):
    def test_quantization_boundary_reference(self):
        # Reference in texel units: opposite sides of an integer by less
        # than half a Maxwell subtexel must pick the same gather footprint.
        snap = lambda x: (math.floor(x * 256 + .5) + .25) / 256
        for center in (0, 1, 359, 720, -4):
            self.assertEqual(snap(center - .001), snap(center + .001))
            self.assertAlmostEqual(snap(center), center + 1/1024)
            self.assertLess(snap(center - .002), center)
        self.assertNotEqual(snap(1.002), snap(1.001))
    def test_profile_and_transform_wiring(self):
        profile = (DM / 'games/01007EF00011E000/game.tsv').read_text()
        self.assertIn('shader_maxwell_coord_snap\ton', profile)
        job = (DM / 'android/tools/shader_vk.py').read_text()
        self.assertIn("'maxwell_coord_snap': GAME.get('shader_maxwell_coord_snap', 'off') == 'on'", job)
        accessor = (DM / 'gfx/tools/dmsh_xlate/Program.cs').read_text()
        self.assertIn('QueryHostMaxwellCoordSnap()', accessor)
        source = (SHADER / 'Translation/Transforms/TexturePass.cs').read_text()
        self.assertIn('Instruction.FP32 | Instruction.Floor', source)
        self.assertIn('ConstF(0.25f)', source)
        self.assertIn('ConstF(256f)', source)
        self.assertIn('InsertVertexCoordSnap(node, context.ResourceManager, context.GpuAccessor, context.Stage)', source)
        self.assertIn('lod.AsFloat() != 0f', source)
        self.assertIn('texOp.Type != SamplerType.Texture2D', source)
        self.assertIn('ForcePrecise = true', source)

if __name__ == '__main__':
    unittest.main()
