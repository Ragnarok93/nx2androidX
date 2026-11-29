import sys
import unittest
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from porter import collection

APP = 0x010099801C4FA000
PID = APP + 1
VERSION = 131072


def snapshot():
    return {VERSION: {pid: SimpleNamespace(application=APP, program=pid,
                    version=VERSION, source=source) for pid, source in
                    ((APP, 'patched'), (PID, 'base-only'))}}


def product(pid, source):
    return dict(title_id=f'{pid:016X}', version=f'v{VERSION}',
                player_api_revision=6, host='host/libdmplay.so',
                profile_h='a' * 64, program_identity=dict(
                    application_id=f'{APP:016X}', program_id=f'{pid:016X}',
                    source=source, extraction_key=f'{pid:064x}'))


class CollectionContract(unittest.TestCase):
    def test_complete_roster_has_fixed_program_roots_and_shared_save_root(self):
        self.assertTrue(callable(getattr(collection, 'plan', None)), 'collection planner is missing')
        plan = collection.plan(snapshot(), APP, VERSION, [f'1={PID:016X}'])
        self.assertEqual([(p.index, p.program, p.root) for p in plan.programs],
                         [(0, APP, f'programs/{APP:016X}'), (1, PID, f'programs/{PID:016X}')])
        manifest = collection.manifest(plan, {APP: product(APP, 'patched'), PID: product(PID, 'base-only')}, 6)
        self.assertEqual(manifest['application_id'], f'{APP:016X}')
        self.assertEqual(manifest['version'], 'v131072')
        self.assertEqual(manifest['entry_program'], 0)
        self.assertEqual(manifest['save_root'], 'save')
        self.assertEqual(manifest['programs'][1]['host'], f'programs/{PID:016X}/host/libdmplay.so')
        self.assertEqual(manifest['programs'][1]['data_manifest'], f'programs/{PID:016X}/nx2a-data.json')
        self.assertEqual(manifest, collection.manifest(plan, {PID: product(PID, 'base-only'), APP: product(APP, 'patched')}, 6))

    def test_roster_rejects_missing_extra_duplicate_or_unrelated_programs(self):
        for rows in ([], [f'1={PID:016X}', f'1={PID:016X}'], [f'2={PID:016X}'],
                     [f'1={PID+1:016X}'], [f'0={APP:016X}'], ['1=../game'],
                     [f'1={PID:016X}', f'2={PID+1:016X}']):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                collection.plan(snapshot(), APP, VERSION, rows)
        with self.assertRaises(ValueError):
            collection.plan(snapshot(), APP, 0, [f'1={PID:016X}'])

    def test_products_must_be_complete_and_match_program_runtime_and_provenance(self):
        plan = collection.plan(snapshot(), APP, VERSION, [f'1={PID:016X}'])
        parent, child = product(APP, 'patched'), product(PID, 'base-only')
        for products in ({APP: parent}, {APP: parent, PID: child, PID+1: child},
                         {APP: parent, PID: parent}):
            with self.subTest(products=products), self.assertRaises(ValueError):
                collection.manifest(plan, products, 6)
        for field, bad in (('host', '../libdmplay.so'), ('host', 'host/libdmhost.so'),
                           ('player_api_revision', 5), ('version', 'v0'),
                           ('romfs_at', '/external/romfs'), ('profile_h', 'bad')):
            with self.subTest(field=field), self.assertRaises(ValueError):
                collection.manifest(plan, {APP: parent, PID: dict(child, **{field: bad})}, 6)
        for field, bad in (('application_id', '0100000000000000'), ('program_id', f'{APP:016X}'),
                           ('source', 'patched'), ('extraction_key', 'bad')):
            with self.subTest(field=field), self.assertRaises(ValueError):
                wrong = dict(child, program_identity=dict(child['program_identity'], **{field: bad}))
                collection.manifest(plan, {APP: parent, PID: wrong}, 6)


if __name__ == '__main__':
    unittest.main()
