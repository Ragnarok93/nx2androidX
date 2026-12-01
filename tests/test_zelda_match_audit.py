import sys
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'nxnative/dm/tools'))
from zelda_match_audit import audit, branch_target


class Image:
    def __init__(self, offset, branch, data=b'\x01\x02\x03\x04'):
        self.image = bytearray(0x100)
        self.image[offset:offset+4] = data
        self.image[offset+4:offset+8] = branch.to_bytes(4, 'little')
        self.functions = {offset: offset+16}
        self.offset = offset
        self.callee = ('function', 4, 'callee')

    def fingerprint(self, start):
        return 'digest'

    def locate(self, size, digests):
        return self.offset

    def _callee(self, target):
        return self.callee


class Audit(unittest.TestCase):
    def test_relocation_and_readonly(self):
        ref = Image(0x10, 0x94000013)
        new = Image(0x30, 0x9400000b)
        sites = {0x10: '01020304', 0x14: '13000094'}
        before = bytes(new.image)
        rows = audit(ref, new, sites, {0x10: (16, 'digest')})
        self.assertEqual([r['candidate_offset'] for r in rows], ['0x30', '0x34'])
        self.assertEqual(rows[1]['candidate_branch_target'], '0x60')
        self.assertEqual(bytes(new.image), before)
        self.assertEqual(branch_target(0x17ffffff, 0x10), 0xc)

    def test_refuse_changed_sites_and_targets(self):
        ref = Image(0x10, 0x94000013)
        new = Image(0x30, 0x9400000b)
        sites = {0x10: '01020304', 0x14: '13000094'}
        for change in ('word', 'callee', 'opcode', 'fingerprint', 'missing'):
            with self.subTest(change=change):
                new = Image(0x30, 0x9400000b)
                known = {}
                if change == 'word': new.image[0x30] = 9
                if change == 'callee': new.callee = ('import', 'different')
                if change == 'opcode': new.image[0x37] = 0x14
                if change == 'fingerprint': known = {0x10: (16, 'wrong')}
                if change == 'missing': known = {0x80: (16, 'digest')}
                with self.assertRaises(ValueError): audit(ref, new, sites, known)

    def test_refuse_ambiguous_reference_and_internal_branch_change(self):
        ref = Image(0x10, 0x14000001)
        new = Image(0x30, 0x14000002)
        with self.assertRaisesRegex(ValueError, 'internal branch'):
            audit(ref, new, {0x14: '01000014'})
        ref.functions[0xc] = 0x20
        with self.assertRaisesRegex(ValueError, 'unique complete'):
            audit(ref, new, {0x14: '01000014'})

if __name__ == '__main__':
    unittest.main()
