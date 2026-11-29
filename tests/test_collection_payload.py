import json
import shutil
import zipfile
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from porter import collection, collection_payload
from test_collection import APP, PID, VERSION, product, snapshot


class CollectionPayload(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.plan = collection.plan(snapshot(), APP, VERSION, [f'1={PID:016X}'])
        self.inputs = {}
        for pid, source in ((APP, 'patched'), (PID, 'base-only')):
            root = self.root / f'{pid:016X}'
            self.inputs[pid] = root
            meta = dict(product(pid, source), graphics='nvn', dlc=[1], sysdata=[])
            host = bytearray(64)
            host[:7] = b'\x7fELF\x02\x01\x01'
            struct.pack_into('<HH', host, 16, 3, 183)
            for name, data in {'nx2a-data.json': json.dumps(meta).encode(),
                               'host/libdmplay.so': host,
                               'mods/main.patched.bin': str(pid).encode(),
                               'mods/main.fixups.tsv': b'fixups',
                               'mods/build_src.sha256': b'fixture build',
                               'env.txt': b'DM_LANG=en-US\n',
                               'shaders.dmsv': b'fixture shaders',
                               'RomFS/Data/file': b'romfs',
                               'aoc/1/content': b'dlc'}.items():
                file = root / name
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_bytes(data)
        self.out = self.root / 'collection'

    def seal(self):
        for root in self.inputs.values():
            collection_payload.seal(root)

    def test_assembly_copies_sealed_products_and_publishes_manifest(self):
        self.assertTrue(callable(getattr(collection_payload, 'assemble', None)))
        self.seal()
        manifest = collection_payload.assemble(self.plan, self.inputs, 6, self.out)
        self.assertEqual(json.loads((self.out / 'nx2a-collection.json').read_text()), manifest)
        self.assertEqual(len(manifest['programs']), 2)
        for p in manifest['programs']:
            root = self.out / p['root']
            self.assertEqual((root / 'mods/main.patched.bin').read_bytes(), str(int(p['program_id'], 16)).encode())
            self.assertTrue((root / 'host/libdmplay.so').is_file())
            self.assertEqual(len(p['payload_key']), 64)
        (self.inputs[PID] / 'RomFS/Data/file').write_bytes(b'changed')
        self.assertEqual((self.out / f'programs/{PID:016X}/RomFS/Data/file').read_bytes(), b'romfs')
        with self.assertRaises(FileExistsError):
            collection_payload.assemble(self.plan, self.inputs, 6, self.out)

    def test_directory_assembly_rejects_insufficient_storage_before_copy(self):
        self.seal()
        with patch.object(shutil, 'disk_usage', return_value=shutil._ntuple_diskusage(100, 99, 1)):
            with patch.object(collection_payload, '_digest', wraps=collection_payload._digest) as digest:
                with self.assertRaisesRegex(OSError, 'insufficient'):
                    collection_payload.assemble(self.plan, self.inputs, 6, self.out)
                digest.assert_not_called()
        self.assertFalse(self.out.exists())
        self.assertFalse(list(self.root.glob('.collection.partial-*')))

    def test_direct_archive_matches_directory_without_staging_payloads(self):
        self.seal()
        archive = self.root / 'collection.zip'
        self.assertTrue(callable(getattr(collection_payload, 'write_archive', None)))
        manifest = collection_payload.write_archive(self.plan, self.inputs, 6, archive, 1 << 20)
        tree_manifest = collection_payload.assemble(self.plan, self.inputs, 6, self.out)
        self.assertEqual(manifest, tree_manifest)
        with zipfile.ZipFile(archive) as zf:
            self.assertEqual(set(zf.namelist()), {p.relative_to(self.out).as_posix()
                                                for p in self.out.rglob('*') if p.is_file()})
            for name in zf.namelist():
                self.assertEqual(zf.read(name), (self.out / name).read_bytes())
        self.assertFalse(list(self.root.glob('.collection.zip.partial-*')))
        with self.assertRaises(FileExistsError):
            collection_payload.write_archive(self.plan, self.inputs, 6, archive, 1 << 20)

    def test_archive_budget_and_corruption_never_publish(self):
        self.seal()
        archive = self.root / 'collection.zip'
        self.assertTrue(callable(getattr(collection_payload, 'write_archive', None)))
        with self.assertRaisesRegex(ValueError, 'budget'):
            collection_payload.write_archive(self.plan, self.inputs, 6, archive, 64)
        self.assertFalse(archive.exists())
        self.assertFalse(list(self.root.glob('.collection.zip.partial-*')))
        (self.inputs[PID] / 'RomFS/Data/file').write_bytes(b'xxxxx')
        with self.assertRaisesRegex(ValueError, 'payload'):
            collection_payload.write_archive(self.plan, self.inputs, 6, archive, 1 << 20)
        self.assertFalse(archive.exists())
        self.assertFalse(list(self.root.glob('.collection.zip.partial-*')))

    def test_modified_or_missing_payload_is_never_published(self):
        self.seal()
        file = self.inputs[PID] / 'RomFS/Data/file'
        file.write_bytes(b'xxxxx')  # same size, different bytes
        with self.assertRaisesRegex(ValueError, 'payload'):
            collection_payload.assemble(self.plan, self.inputs, 6, self.out)
        self.assertFalse(self.out.exists())
        self.assertFalse(list(self.root.glob('.collection.partial-*')))
        file.unlink()
        with self.assertRaises(ValueError):
            collection_payload.assemble(self.plan, self.inputs, 6, self.out)
        self.assertFalse(self.out.exists())

    def test_different_dlc_is_rejected_even_if_both_products_are_sealed(self):
        (self.inputs[PID] / 'aoc/1/content').write_bytes(b'other')
        self.seal()
        with self.assertRaisesRegex(ValueError, 'DLC'):
            collection_payload.assemble(self.plan, self.inputs, 6, self.out)
        self.assertFalse(self.out.exists())

    def test_missing_runtime_and_unlisted_files_are_rejected(self):
        (self.inputs[PID] / 'host/libdmplay.so').unlink()
        with self.assertRaisesRegex(ValueError, 'required'):
            collection_payload.seal(self.inputs[PID])
        (self.inputs[PID] / 'host/libdmplay.so').write_bytes(b'not ELF')
        with self.assertRaisesRegex(ValueError, 'ELF'):
            collection_payload.seal(self.inputs[PID])
        (self.inputs[PID] / 'host/libdmplay.so').write_bytes((self.inputs[APP] / 'host/libdmplay.so').read_bytes())
        self.seal()
        (self.inputs[PID] / 'unexpected').write_bytes(b'extra')
        with self.assertRaisesRegex(ValueError, 'payload'):
            collection_payload.assemble(self.plan, self.inputs, 6, self.out)
        self.assertFalse(self.out.exists())

    def test_file_symlinks_are_materialized_but_directory_symlinks_refused(self):
        root = self.inputs[PID]
        asset = root / 'RomFS/Data/file'
        target = self.root / 'asset'
        target.write_bytes(asset.read_bytes())
        asset.unlink()
        try:
            asset.symlink_to(target)
        except OSError:
            self.skipTest('file symlinks unavailable')
        self.seal()
        collection_payload.assemble(self.plan, self.inputs, 6, self.out)
        self.assertFalse((self.out / f'programs/{PID:016X}/RomFS/Data/file').is_symlink())
        (root / 'linked-directory').symlink_to(root / 'RomFS', target_is_directory=True)
        with self.assertRaisesRegex(ValueError, 'directory'):
            collection_payload.seal(root)


if __name__ == '__main__':
    unittest.main()
