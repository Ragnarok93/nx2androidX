"""Program identity must remain distinct from the application family."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from porter import programs

APP = 0x010099801C4FA000


def row(version, program, source, app=APP):
    return f'program {app:016X} {version} {program:016X} {source}\n'


class ProgramInventory(unittest.TestCase):
    def test_collection_preserves_base_only_and_update_only_programs(self):
        output = ('content meta fixture\n' + row(0, APP, 'base') +
                  row(0, APP + 1, 'base') + row(131072, APP, 'patched') +
                  row(131072, APP + 1, 'base-only') +
                  row(131072, APP + 2, 'update-only'))
        inventory = programs.parse_inventory(output, APP)
        selected = programs.select_program(inventory, 131072, APP + 1)
        self.assertEqual((selected.application, selected.program, selected.version,
                          selected.source), (APP, APP + 1, 131072, 'base-only'))
        self.assertEqual(selected.index, 1)
        self.assertEqual(programs.select_program(inventory, 0, APP).index, 0)
        self.assertEqual(inventory[131072][APP + 2].source, 'update-only')
        self.assertEqual(programs.select_program(inventory, 131072, APP + 2).source, 'update-only')
        with self.assertRaisesRegex(ValueError, 'not present'):
            programs.select_program(inventory, 0, APP + 2)
        with self.assertRaisesRegex(ValueError, 'version'):
            programs.select_program(inventory, 65536, APP)

    def test_single_program_and_exact_version(self):
        output = row(0, APP, 'base') + row(65536, APP, 'patched')
        inventory = programs.parse_inventory(output, APP)
        self.assertEqual(programs.select_program(inventory, 65536, APP).source, 'patched')
        self.assertEqual(set(inventory), {0, 65536})
        self.assertEqual(set(programs.parse_inventory(row(0, APP, 'base'), APP)), {0})

    def test_invalid_records_are_rejected(self):
        base = row(0, APP, 'base')
        patch = row(65536, APP, 'patched')
        for bad in ('', base + base, base + row(0, APP + 0x100, 'base'),
                    base + row(0, APP + 1, 'base', APP + 0x1000),
                    base + row(4294967296, APP, 'patched'),
                    base + row(0, APP + 1, 'patched'),
                    base + patch + row(65536, APP + 1, 'base-only'),
                    base + patch + row(65536, APP + 1, 'patched'),
                    base + row(65536, APP, 'update-only'),
                    base + row(65536, APP + 1, 'update-only'),
                    base + row(0, APP + 1, 'base') + patch,
                    base + patch + row(65536, APP, 'base-only'),
                    base + row(65536, APP, 'base'),
                    base + 'program malformed\n', base + '[RED] missing program\n'):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                programs.parse_inventory(bad, APP)


class ProgramExtraction(unittest.TestCase):
    def setUp(self):
        self.selection = programs.select_program(programs.parse_inventory(
            row(0, APP, 'base') + row(0, APP + 1, 'base') +
            row(131072, APP, 'patched') + row(131072, APP + 1, 'base-only'), APP),
            131072, APP + 1)
        self.launcher = programs.ProgramSelection(APP, APP, 131072, 'patched')

    def test_commands_preserve_explicit_program_and_source_roles(self):
        self.assertTrue(callable(getattr(programs, 'extraction_args', None)))
        self.assertEqual(programs.inventory_args('nx', 'keys', 'base', 'update'),
                         ['nx', 'keys', '--program-meta', 'base', 'update'])
        self.assertEqual(programs.inventory_args('nx', 'keys', 'merged', merged=True),
                         ['nx', 'keys', '--program-meta', 'merged'])
        self.assertEqual(programs.inventory_args('nx', 'keys', 'base'),
                         ['nx', 'keys', '--program-meta', 'base', '-'])
        tail = ['--version', '131072', '--program', f'{APP+1:016X}']
        self.assertEqual(programs.extraction_args('nx', 'keys', 'base', 'update', 'out', self.selection),
                         ['nx', 'keys', '--program-extract', 'base', 'update', 'out'] + tail)
        self.assertEqual(programs.extraction_args('nx', 'keys', 'merged', None, 'out', self.selection,
                                                  merged=True, cmp_dir='compare'),
                         ['nx', 'keys', '--merged', 'merged', 'out', 'compare'] + tail)
        for selection, base, update, merged in (
            (self.selection, 'base', None, False),
            (self.selection, 'base', 'base', False),
            (self.selection, 'base', 'update', True),
            (programs.ProgramSelection(APP, APP+2, 131072, 'update-only'), 'base', None, False),
            (programs.ProgramSelection(APP, APP+256, 131072, 'base-only'), 'base', 'update', False),
        ):
            with self.subTest(selection=selection, update=update, merged=merged), self.assertRaises(ValueError):
                programs.extraction_args('nx', 'keys', base, update, 'out', selection, merged=merged)

    def test_cache_identity_distinguishes_program_version_and_inputs(self):
        self.assertTrue(callable(getattr(programs, 'cache_identity', None)))
        base, update, extractor = 'a'*64, 'b'*64, 'c'*64
        key = programs.cache_identity(self.selection, base, update, extractor)
        self.assertEqual(len(key), 64)
        self.assertEqual(key, programs.cache_identity(self.selection, base.upper(), update, extractor))
        variants = [
            programs.cache_identity(self.launcher, base, update, extractor),
            programs.cache_identity(programs.ProgramSelection(APP, APP+1, 196608, 'base-only'), base, update, extractor),
            programs.cache_identity(self.selection, update, base, extractor),
            programs.cache_identity(self.selection, base, 'd'*64, extractor),
            programs.cache_identity(self.selection, base, update, 'd'*64),
            programs.cache_identity(self.selection, base, None, extractor, merged=True),
        ]
        self.assertEqual(len(set([key] + variants)), 7)
        self.assertNotEqual(programs.cache_dir(Path('work'), self.selection),
                            programs.cache_dir(Path('work'), self.launcher))
        self.assertEqual(programs.cache_dir(Path('work'), self.selection),
                         Path('work/programs') / f'{APP:016X}' / f'{APP+1:016X}' / 'v131072')
        for invalid in ('', 'a'*63, 'z'*64, None):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                programs.cache_identity(self.selection, invalid, update, extractor)

    def test_receipt_rejects_wrong_or_ambiguous_extraction(self):
        self.assertTrue(callable(getattr(programs, 'verify_receipt', None)))
        receipt = f'selected program {APP+1:016X} content version v131072\ntitle {APP+1:016x}\n'
        programs.verify_receipt(receipt, self.selection)
        launcher_receipt = f'selected program {APP:016X} content version v131072\ntitle {APP:016x}, update {APP:016x}\n'
        programs.verify_receipt(launcher_receipt, self.launcher)
        for bad in ('', receipt + receipt, receipt.replace('131072', '65536'),
                    receipt.replace(f'title {APP+1:016x}', f'title {APP:016x}'),
                    receipt.replace(f'title {APP+1:016x}', f'title {APP+1:016x}, update {APP:016x}'),
                    launcher_receipt, receipt + '[RED] invalid content\n'):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                programs.verify_receipt(bad, self.selection)
        with self.assertRaises(ValueError):
            programs.verify_receipt(launcher_receipt.split(', update')[0], self.launcher)

    def test_update_only_receipt_requires_native_self_containment_proof(self):
        pid = APP + 2
        selected = programs.ProgramSelection(APP, pid, 131072, 'update-only')
        cmd = programs.extraction_args('nx', 'keys', 'base', 'update', 'out', selected)
        self.assertEqual(cmd[-4:], ['--version', '131072', '--program', f'{pid:016X}'])
        receipt = f'selected program {pid:016X} content version v131072\ntitle {pid:016x}, update {pid:016x}\n'
        proof = f'self-contained update program {pid:016X}\n'
        programs.verify_receipt(proof + receipt, selected)
        for bad in (receipt, proof + proof + receipt,
                    proof.replace(f'{pid:016X}', f'{APP:016X}') + receipt,
                    proof + receipt.replace(f', update {pid:016x}', ''),
                    proof + receipt + '[RED] integrity error\n'):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                programs.verify_receipt(bad, selected)

    def test_source_digest_streams_exact_bytes(self):
        self.assertTrue(callable(getattr(programs, 'source_digest', None)))
        import hashlib
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'source.nsp'
            data = b'fixture' * (2**18)
            path.write_bytes(data)
            self.assertEqual(programs.source_digest(path), hashlib.sha256(data).hexdigest())
            with path.open('r+b') as stream:
                stream.seek(2**20)
                stream.write(b'changed')
            self.assertNotEqual(programs.source_digest(path), hashlib.sha256(data).hexdigest())


if __name__ == '__main__':
    unittest.main()
