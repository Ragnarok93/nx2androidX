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


COMMIT = 'c' * 40


def host_fixture(pid, *, commit=COMMIT, profile='a' * 64, note=True, marker=True):
    """Small ELF64/AArch64 image with a mapped GNU note and compiled strings."""
    data = bytearray(512)
    data[:7] = b'\x7fELF\x02\x01\x01'
    struct.pack_into('<HHIQQQIHHHHHH', data, 16, 3, 183, 1, 0, 64, 0, 0, 64, 56, 2, 0, 0, 0)
    struct.pack_into('<IIQQQQQQ', data, 64, 1, 4, 0, 0, 0, len(data), len(data), 4096)
    struct.pack_into('<IIQQQQQQ', data, 120, 4, 4, 176, 176, 176, 24, 24, 4)
    if note:
        struct.pack_into('<III4s8s', data, 176, 4, 8, 3, b'GNU\0', pid.to_bytes(8, 'big'))
    if marker:
        strings = (f'[identity] runtime_git_commit={commit} runtime_elf_build_id=%s\0'
                   f'[identity] runtime_program_id={pid:016X} runtime_profile_sha256={profile}\0').encode()
        data[208:208+len(strings)] = strings
    return data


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
            host = host_fixture(pid)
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

    def test_collection_manifest_reports_actual_native_identity(self):
        self.seal()
        result = collection_payload.assemble(self.plan, self.inputs, 6, self.out)
        self.assertEqual(result.get('runtime_source_commit'), COMMIT)
        for item in result['programs']:
            self.assertEqual(item['runtime_identity'], dict(source_commit=COMMIT,
                elf_build_id=f"{int(item['program_id'], 16):016x}",
                program_id=item['program_id'], profile_h='a' * 64))

    def test_seal_rejects_wrong_program_profile_or_missing_native_identity(self):
        root = self.inputs[PID]
        host = root / 'host/libdmplay.so'
        for label, image in (('program', host_fixture(APP)),
                             ('profile', host_fixture(PID, profile='d' * 64)),
                             ('note', host_fixture(PID, note=False)),
                             ('marker', host_fixture(PID, marker=False)),
                             ('unknown source', host_fixture(PID, commit='unavailable'))):
            with self.subTest(label=label):
                host.write_bytes(image)
                with self.assertRaisesRegex(ValueError, 'runtime|build ID'):
                    collection_payload.seal(root)
                self.assertFalse((root / collection_payload.RECEIPT).exists())

    def test_mixed_runtime_commits_reject_both_exports(self):
        (self.inputs[PID] / 'host/libdmplay.so').write_bytes(host_fixture(PID, commit='d' * 40))
        self.seal()
        archive = self.root / 'collection.zip'
        with self.assertRaisesRegex(ValueError, 'runtime source'):
            collection_payload.assemble(self.plan, self.inputs, 6, self.out)
        with self.assertRaisesRegex(ValueError, 'runtime source'):
            collection_payload.write_archive(self.plan, self.inputs, 6, archive, 1 << 20)
        self.assertFalse(self.out.exists())
        self.assertFalse(archive.exists())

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
        (self.inputs[PID] / 'host/libdmplay.so').write_bytes(host_fixture(PID))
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
