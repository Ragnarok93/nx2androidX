"""Program identity must remain distinct from the application family."""
import sys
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
        with self.assertRaisesRegex(ValueError, 'self-contained'):
            programs.select_program(inventory, 131072, APP + 2)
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


if __name__ == '__main__':
    unittest.main()
