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
                player_api_revision=6, host='host/libdmplay.so', package=f'org.nx2a.t{APP:016x}',
                profile_h='a' * 64, program_identity=dict(
                    application_id=f'{APP:016X}', program_id=f'{pid:016X}',
                    source=source, extraction_key=f'{pid:064x}', source_set_key='b' * 64))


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


    def test_collection_cannot_mix_same_version_products_from_different_sources(self):
        plan = collection.plan(snapshot(), APP, VERSION, [f'1={PID:016X}'])
        parent, child = product(APP, 'patched'), product(PID, 'base-only')
        mixed = dict(child, program_identity=dict(child['program_identity'], source_set_key='c' * 64))
        with self.assertRaisesRegex(ValueError, 'source set'):
            collection.manifest(plan, {APP: parent, PID: mixed}, 6)
        missing = dict(child, program_identity=dict(child['program_identity']))
        missing['program_identity'].pop('source_set_key')
        with self.assertRaisesRegex(ValueError, 'source set'):
            collection.manifest(plan, {APP: parent, PID: missing}, 6)
        with self.assertRaises(ValueError):
            collection.manifest(plan, {APP: parent, PID: dict(child, package=f'org.nx2a.t{PID:016x}')}, 6)
        self.assertEqual(collection.manifest(plan, {APP: parent, PID: child}, 6)['source_set_key'], 'b' * 64)


    def test_source_set_key_binds_exact_roles_bytes_and_version(self):
        base, update, extractor = 'a' * 64, 'b' * 64, 'c' * 64
        key = collection.source_set_key(APP, VERSION, base, update, extractor)
        self.assertEqual(len(key), 64)
        self.assertEqual(key, collection.source_set_key(APP, VERSION, base.upper(), update, extractor))
        variants = [collection.source_set_key(APP, VERSION, update, base, extractor),
                    collection.source_set_key(APP, VERSION, base, 'd' * 64, extractor),
                    collection.source_set_key(APP, VERSION, base, update, 'd' * 64),
                    collection.source_set_key(APP, 65536, base, update, extractor),
                    collection.source_set_key(APP, VERSION, base, None, extractor, merged=True)]
        self.assertEqual(len(set([key] + variants)), 6)
        for args, merged in (((APP, VERSION, base, None, extractor), False),
                             ((APP, VERSION, base, update, extractor), True),
                             ((APP, 0, base, update, extractor), False),
                             ((APP, VERSION, 'bad', update, extractor), False)):
            with self.subTest(args=args, merged=merged), self.assertRaises(ValueError):
                collection.source_set_key(*args, merged=merged)


if __name__ == '__main__':
    unittest.main()
