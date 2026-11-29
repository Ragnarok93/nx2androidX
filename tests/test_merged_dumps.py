"""Synthetic dump directories: embedded titles must not disappear without a warning."""
import contextlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from porter import dumps
from porter.upstream import nsp


class MergedDumps(unittest.TestCase):
    BASE = 0x0100000000AAA000

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='nx2a_merged_dump_')
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def dump(self, name, tids):
        # Tickets with different rights-ID suffixes can still name the same title.
        files = [(f'{tid:016x}{i:016x}.tik', bytes(16)) for i, tid in enumerate(tids)]
        def fs(entries):
            names = b''.join(n.encode() + b'\0' for n, _ in entries)
            table, offset, string = b'', 0, 0
            for n, data in entries:
                table += struct.pack('<QQII32sQ', offset, len(data), string, 0, bytes(32), 0)
                offset += len(data)
                string += len(n) + 1
            return (struct.pack('<4sIII', b'HFS0', len(entries), len(names), 0)
                    + table + names + b''.join(d for _, d in entries))
        if Path(name).suffix in ('.xci', '.xcz'):
            header = bytearray(0x200)
            header[0x100:0x104] = b'HEAD'
            struct.pack_into('<Q', header, 0x130, 0x200)
            data = header + fs([('secure', fs(files))])
        else:
            data = (dumps._pfs0_header([n for n, _ in files], [len(d) for _, d in files])
                    + b''.join(d for _, d in files))
        path = self.root / name
        path.write_bytes(data)
        return path

    def test_base_update_and_dlc_warn_in_any_dump_kind_or_order(self):
        tids = [self.BASE, self.BASE + 0x800, self.BASE + 0x1001]
        for ext in ('nsp', 'nsz', 'xci', 'xcz'):
            for order in (tids, tids[::-1]):
                with self.subTest(ext=ext, order=order):
                    path = self.dump('Merged.' + ext, order)
                    with patch.object(nsp, 'say') as say:
                        self.assertEqual(nsp.title_of(path), self.BASE)
                    say.assert_called_once()
                    msg = say.call_args.args[0]
                    self.assertTrue(msg.startswith('[RED] '))
                    self.assertIn(path.name, msg)
                    for tid in tids:
                        self.assertIn(f'{tid:016X}', msg)
                    self.assertIn('not selected as updates or DLC', msg)
                    self.assertIn('separate files', msg)

    def test_merged_content_versions_route_to_explicit_cnmt_selection(self):
        base = self.dump('Merged [v327680].nsp', [self.BASE, self.BASE + 0x800])
        fam = {'base': base, 'merged': True, 'updates': [], 'dlc': []}
        have = nsp.nsp_versions(fam, ['v0', 'v327680'])
        self.assertEqual(have, {'v0': base, 'v327680': base})
        for ver in have:
            b, u = nsp.pick_nsps(fam, have, [ver])[ver]
            self.assertEqual(nsp.extract_args('nx', 'keys', b, u, 'out', ver),
                             ['nx', 'keys', '--merged', base, 'out', '--version', ver[1:]])
        update = self.root / 'update.nsp'
        self.assertEqual(nsp.extract_args('nx', 'keys', base, update, 'out', 'v327680'),
                         ['nx', 'keys', base, update, 'out'])
        self.assertFalse(nsp.merged_selection_matches(self.root, 'v0', base, base))
        (self.root / '.merged-selection').write_text('v0\n')
        self.assertTrue(nsp.merged_selection_matches(self.root, 'v0', base, base))
        self.assertFalse(nsp.merged_selection_matches(self.root, 'v327680', base, base))

    def test_verified_metadata_supersedes_filename_and_profile_guess(self):
        base = self.dump('Merged [v327680].nsp', [self.BASE, self.BASE + 0x800])
        tid = f'{self.BASE:016X}'
        output = f'content meta {tid.lower()} type Application version 0\nmerged {tid} 0\nmerged {tid} 65536\nmerged {tid} 196608\n'
        versions = nsp.parse_merged_versions(output, self.BASE)
        self.assertEqual(versions, [0, 65536, 196608])
        fam = dict(base=base, merged=True, merged_versions=versions, updates=[], dlc=[])
        self.assertEqual(nsp.nsp_versions(fam, ['v0', 'v327680']),
                         {'v0': base, 'v65536': base, 'v196608': base})
        for bad in (f'merged {tid} 0', output + f'merged {tid} 65536\n',
                    output + f'merged {self.BASE+0x10000:016X} 1\n',
                    output + f'merged {tid} 4294967296\n', output + 'merged malformed\n'):
            with self.subTest(bad=bad), self.assertRaises(nsp.BuildError):
                nsp.parse_merged_versions(bad, self.BASE)

    def test_provisional_survey_uses_exact_embedded_version(self):
        base = self.dump('Merged [v999999].nsp', [self.BASE, self.BASE + 0x800])
        fam = dict(base=base, merged=True, merged_versions=[0, 65536, 196608],
                   updates=[], dlc=[])
        self.assertEqual(nsp.merged_survey_version(fam), 'v196608')
        self.assertEqual(nsp.merged_survey_version(fam, 'v0'), 'v0')
        self.assertEqual(nsp.merged_survey_version(fam, 'v65536'), 'v65536')
        with self.assertRaisesRegex(nsp.BuildError, 'embedded version'):
            nsp.merged_survey_version(fam, 'v999999')
        fam['updates'] = [(327680, self.root / 'external.nsp')]
        with self.assertRaisesRegex(nsp.BuildError, 'select an embedded version explicitly'):
            nsp.merged_survey_version(fam)
        self.assertEqual(nsp.merged_survey_version(fam, 'v65536'), 'v65536')
        sibling = self.root / 'same_version.nsp'
        fam['updates'].append((65536, sibling))
        self.assertEqual(nsp.nsp_versions(fam, [])['v65536'], sibling)
        self.assertEqual(nsp.nsp_versions(fam, [], embedded_only=True),
                         {'v0': base, 'v65536': base, 'v196608': base})

    def test_provisional_compressed_survey_and_extract_share_selected_content(self):
        from porter import pipeline

        tid = f'{self.BASE:016X}'
        base = self.root / f'Merged [{tid}][v999999].nsz'
        payload = b'synthetic program bytes' * 192
        head = bytes(0x4000)
        ncz = (head + struct.pack('<8sQ', b'NCZSECTN', 1)
               + struct.pack('<QQQQ16s16s', len(head), len(payload), 1, 0, bytes(16), bytes(16))
               + dumps.zstd_mod().compress(payload))
        names = ['fixture.ncz', f'{tid.lower()}0000000000000000.tik']
        base.write_bytes(dumps._pfs0_header(names, [len(ncz), 16]) + ncz + bytes(16))
        sibling = self.dump('External [v65536].nsp', [self.BASE + 0x800])
        keys = self.root / 'fixture.keys'
        work_root = self.root / 'private'
        work = work_root / f'{tid}_build'
        cached = work / 'profile' / tid / 'game.tsv'
        build_id = bytes(range(16))
        ver = 'v65536'

        def assert_unpacked(path):
            self.assertEqual(path.parent, work / 'tmp/dumps')
            self.assertEqual(path.suffix, '.nsp')
            [(name, offset, length)] = [entry for entry in dumps.entries(path) if entry[0].endswith('.nca')]
            self.assertEqual(name, 'fixture.nca')
            self.assertEqual(path.read_bytes()[offset:offset + length], head + payload)

        def run_extractor(args, log, **_):
            log.parent.mkdir(parents=True, exist_ok=True)
            if args[2] == '--merged-meta':
                self.assertEqual(args[3:], [base])
                self.assertFalse((work / 'tmp/dumps').exists())
                log.write_text(f'content meta {tid.lower()} type Application version 0\nmerged {tid} 0\nmerged {tid} 65536\n')
                return
            self.assertEqual(args[2], '--merged')
            self.assertEqual(args[5:], ['--version', ver[1:]])
            assert_unpacked(args[3])
            destination = args[4]
            (destination / 'ExeFS').mkdir(parents=True)
            (destination / 'ExeFS/main').write_bytes(b'NSO0' + bytes(0x3c) + build_id)
            (destination / 'RomFS').mkdir()
            (destination / 'RomFS/marker').touch()
            log.write_text('')

        def survey(_, app, fam, *args, work_root):
            self.assertEqual(app, self.BASE)
            self.assertEqual(work_root, work)
            self.assertEqual(fam['survey_version'], ver)
            self.assertEqual(fam['updates'], [])
            assert_unpacked(fam['base'])
            return {}

        def write_profile(destination, app, _):
            self.assertEqual(app, self.BASE)
            destination.mkdir(parents=True, exist_ok=True)
            (destination / 'game.tsv').write_text(f'title_id\t{tid}\nprogram_id\t{tid}\nname\tFixture\n'
                f'build\t{ver}\t1.0.1\tmain={build_id.hex()}\npackage\t{ver}\nshader_versions\t{ver}\nromfs_marker\tmarker\n')

        def port(version, updates):
            result = pipeline.Port(pipeline.Options(folder=self.root, keys=keys, experimental=True, app=True, version=version))
            result.o.game = base
            result.env = {}
            return result, dict(base=base, merged=True, updates=updates, dlc=[])

        with patch.dict(os.environ, {'NX2A_WORK': str(work_root)}), \
                patch.object(nsp, 'build_nx_extract', return_value='nx'), patch.object(nsp, 'run', side_effect=run_extractor), \
                patch.object(nsp, 'free_gb', return_value=4), patch.object(nsp, 'survey', side_effect=survey) as survey_call, \
                patch.object(nsp, 'write_profile', side_effect=write_profile), \
                patch.object(pipeline.Port, 'check_space'), patch.object(pipeline.Port, 'prepare_direct_romfs'):
            cached.parent.mkdir(parents=True)
            cached.write_text('package\tv0\n# local edits\n')
            stale, fam = port(ver, [(65536, sibling)])
            with patch.object(nsp, 'scan_nsps', return_value=(self.BASE, fam)):
                with self.assertRaisesRegex(nsp.BuildError, 'cached provisional profile does not match embedded v65536'):
                    stale.inputs()
            self.assertEqual(cached.read_text(), 'package\tv0\n# local edits\n')
            survey_call.assert_not_called()

            for version, updates in (('', []), (ver, [(65536, sibling)])):
                with self.subTest(version=version, updates=updates):
                    cached.unlink(missing_ok=True)
                    candidate, fam = port(version, updates)
                    with patch.object(nsp, 'scan_nsps', return_value=(self.BASE, fam)):
                        candidate.inputs()
                    self.assertTrue(candidate.provisional)
                    self.assertEqual(candidate.g.id, tid)
                    self.assertEqual(candidate.have[ver], base)
                    self.assertEqual(candidate.pkg_ver, ver)
                    candidate.extract()
                    self.assertEqual((candidate.game / '.merged-selection').read_text(), ver + '\n')
                    self.assertFalse((work / 'tmp/dumps').exists())
                    nsp.rmtree(work / 'extract')
            self.assertEqual(survey_call.call_count, 2)

    def test_scan_discovers_same_game_dlc_from_merged_and_subfolder_bundles(self):
        other = self.BASE + 0x10000
        base = self.dump('Merged [v327680].nsp', [self.BASE, self.BASE + 0x800,
                         self.BASE + 0x1001, self.BASE + 0x1002, other + 0x1001])
        folder = self.root / 'DLC'
        folder.mkdir()
        bundle = self.dump('DLC bundle.nsp', [self.BASE + 0x1003, self.BASE + 0x1004])
        dest = folder / bundle.name
        bundle.rename(dest)
        app, fam = nsp.scan_nsps(self.root, base=base)
        self.assertEqual(app, self.BASE)
        self.assertEqual(fam['base'], base)
        self.assertEqual(fam['dlc'], [(self.BASE + 0x1001, None, base),
                                      (self.BASE + 0x1002, None, base),
                                      (self.BASE + 0x1003, None, dest),
                                      (self.BASE + 0x1004, None, dest)])
        self.assertEqual(fam['updates'], [])

    def test_scan_ticketless_meta_is_not_hidden_by_another_ticket(self):
        base = self.dump('Merged.nsp', [self.BASE])
        with patch.object(nsp, 'header_key', return_value=bytes(32)), \
                patch.object(nsp, 'aes_ecb', return_value=True), \
                patch.object(nsp, 'dump_files', return_value=[
                    (f'{self.BASE:016x}{0:016x}.tik', 0), ('dlc.cnmt.nca', 0)]), \
                patch.object(nsp, 'meta_title', return_value=self.BASE + 0x1001):
            app, fam = nsp.scan_nsps(self.root, keys='unused')
        self.assertEqual(app, self.BASE)
        self.assertEqual(fam['dlc'], [(self.BASE + 0x1001, None, base)])

    def test_duplicate_tickets_are_one_title(self):
        path = self.dump('Duplicate.nsp', [self.BASE, self.BASE])
        with patch.object(nsp, 'say') as say:
            self.assertEqual(nsp.title_of(path), self.BASE)
        say.assert_not_called()

    def test_single_titles_and_filename_fallback_stay_quiet(self):
        for tid in (self.BASE, self.BASE + 0x800, self.BASE + 0x1001):
            with self.subTest(tid=tid), patch.object(nsp, 'say') as say:
                self.assertEqual(nsp.title_of(self.dump('Single.nsp', [tid])), tid)
                self.assertEqual(nsp.title_of(self.dump(f'Tag [{tid:016X}].nsp', [])), tid)
                say.assert_not_called()

    def test_scan_still_selects_a_separate_update(self):
        base = self.dump('Merged.nsp', [self.BASE + 0x800, self.BASE])
        update = self.dump('Update [v262144].nsp', [self.BASE + 0x800])
        with patch.object(nsp, 'say') as say:
            app, fam = nsp.scan_nsps(self.root)
        self.assertEqual(app, self.BASE)
        self.assertEqual(fam['base'], base)
        self.assertEqual(fam['updates'], [(262144, update)])
        self.assertEqual(nsp.nsp_versions(fam, []), {'v0': None, 'v262144': update})
        self.assertTrue(any('embedded update candidate' in c.args[0] for c in say.call_args_list))

    def test_meta_titles_on_cartridge_join_ticket_titles(self):
        # The existing encrypted-header tests cover meta_title; here the base is
        # ticketless while the cartridge carries an update ticket (#156).
        path = self.dump('Card.xci', [self.BASE + 0x800])
        entries = [(f'{self.BASE + 0x800:016x}{0:016x}.tik', 0), ('base.cnmt.nca', 0)]
        with patch.object(nsp, 'dump_files', return_value=entries), \
                patch.object(nsp, 'aes_ecb', return_value=True), \
                patch.object(nsp, 'meta_title', return_value=self.BASE), \
                patch.object(nsp, 'say') as say:
            self.assertEqual(nsp.title_of(path, bytes(32)), self.BASE)
        say.assert_called_once()
        self.assertIn(f'{self.BASE:016X}', say.call_args.args[0])
        self.assertIn(f'{self.BASE + 0x800:016X}', say.call_args.args[0])

    def test_inspect_json_remains_one_document_with_warning(self):
        from porter import cli, config
        base = 0x010043B013C5C000   # a supported profile, with no game data
        for tids, expected_status in (([base, base + 0x800], 0),
                                      ([base + 0x800, base + 0x1001], 2)):
            with self.subTest(tids=tids):
                self.dump('Merged.nsp', tids)
                out, err = io.StringIO(), io.StringIO()
                with patch.object(config, 'load', return_value={}), \
                        contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                    status = cli.main(['inspect', str(self.root), '--json'])
                self.assertEqual(status, expected_status)
                info = json.loads(out.getvalue())
                if status == 0:
                    self.assertTrue(info['supported'])
                    self.assertEqual(info['title_id'], f'{base:016X}')
                else:
                    self.assertIn('no base game', info['error'])
                if status == 0:
                    self.assertIn('[RED] Merged.nsp:', err.getvalue())


if __name__ == '__main__':
    unittest.main()
