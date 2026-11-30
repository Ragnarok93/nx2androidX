"""Run the export orchestration with a controlled external translator."""
import ast
import collections
import gc
import mmap
import concurrent.futures as cf
import contextlib
import errno
import shutil
import hashlib
import importlib
import io
import json
import os
import re
from pathlib import Path
import signal
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'nxnative/dm/android/tools'
sys.path.insert(0, str(TOOLS))
import dmsv
import spv_half, spv_precise, spv_texture_offsets
from resolution_meta import encode_resolution_meta


def reflection(key='0000000000000001', stage='cs'):
    return dict(key=key, stage=stage, cbufs=[], sbufs=[], textures=[], images=[])


def module(stage):
    model = 5 if stage == 'cs' else 0
    w = [0x07230203, 0x10300, 0, 6, 0,
         2 << 16 | 17, 1, 3 << 16 | 14, 0, 1,
         5 << 16 | 15, model, 4, 0x6e69616d, 0,
         6 << 16 | 16, 4, 17, 1, 1, 1,
         2 << 16 | 19, 1, 3 << 16 | 33, 2, 1,
         5 << 16 | 54, 1, 4, 0, 2, 2 << 16 | 248, 5,
         1 << 16 | 253, 1 << 16 | 56]
    return struct.pack(f'<{len(w)}I', *w)


class PackageRecordIndex(unittest.TestCase):
    def test_mmap_index_keeps_package_payloads_file_backed(self):
        source = TOOLS / 'shader_vk.py'
        tree = ast.parse(source.read_text())
        nodes = [n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name in ('records', 'record_at')]
        env = {'mmap': mmap}
        exec(compile(ast.Module(body=nodes, type_ignores=[]), str(source), 'exec'), env)
        with tempfile.TemporaryDirectory(prefix='nx2a_shader_mmap_') as tmp:
            path = Path(tmp) / 'shader.bin'
            first, second = b'BTCDBTCD' + b'A' * 128, b'BTCDBTCD' + b'B' * 256
            path.write_bytes(first + second)
            with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as mapped:
                offsets = env['records'](mapped)
                self.assertEqual(offsets, [0, len(first)])
                self.assertEqual(env['record_at'](mapped, offsets, 0), first)
                self.assertEqual(env['record_at'](mapped, offsets, 1), second)


class ExportChecks(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='nx2a_export_check_'); self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name); self.out = self.root / 'out.dmsv'; self.out.write_bytes(b'previous bundle')
        self.report = self.root / 'report.json'; self.stage = 'cs'; self.calls = 0
        self.behavior = 'ok'; self.reflect = True; self.second_shader = False; self.bad_resource = None
        self.jobs = 1; self.batch_size = 0; self.batch_lengths = []; self.bad_key = None; self.log = io.StringIO(); self.bindings = []; self.shader_count = None; self.wave_dirs = []; self.live_products = []; self.retry_keys = None; self.retry_batch_lengths = []
        self.profile_options = {}
        (self.root / 'pkg').mkdir()

    def translate(self, argv, **kwargs):
        self.calls += 1; jobs = json.loads(Path(argv[2]).read_text()); dest = Path(argv[3])
        self.batch_lengths.append(len(jobs))
        if any(job['attr'] for job in jobs):
            self.assertTrue(all(job['attr'] for job in jobs))
            self.retry_batch_lengths.append(len(jobs))
        if dest not in self.wave_dirs:
            self.assertTrue(all(not previous.exists() for previous in self.wave_dirs))
            self.wave_dirs.append(dest)
        if self.behavior == 'disk-full':
            return subprocess.CompletedProcess(argv, 1, 'translated: 0 ok, 1 failed\n', 'No space left on device')
        if self.behavior == 'always-killed' or (self.behavior == 'pressure' and len(jobs) > 1):
            key = jobs[0]['key']
            (dest / f'{key}.spv').write_bytes(b'interrupted write')
            return subprocess.CompletedProcess(argv, -signal.SIGKILL, '', '')
        affected = self.bad_key is None or any(job['key'] == self.bad_key for job in jobs)
        if affected and self.behavior == 'launch-failed': raise OSError('translator unavailable')
        bad = 0
        for job in jobs:
            broken = self.bad_key is None or job['key'] == self.bad_key
            if self.behavior == 'partial' and job['key'].endswith('2'): bad += 1; continue
            if broken and self.behavior in ('process-failed', 'crash-after-output'): bad += 1; continue
            if broken and self.behavior == 'second-missing' and job['attr']: bad += 1; continue
            key = job['key']
            data = module(self.stage)
            if self.retry_keys is not None:
                # The SPIR-V generator word distinguishes the mock shaders.
                data = data[:8] + struct.pack('<I', int(key, 16)) + data[12:]
            (dest / f'{key}.spv').write_bytes(b'bad module' if broken and self.behavior == 'bad-module' else data)
            if broken and self.behavior == 'failed-after-spv': bad += 1; continue
            if self.reflect or not broken: (dest / f'{key}.res.json').write_text(json.dumps(self.bad_resource if broken and self.bad_resource is not None else reflection(key, self.stage)))
        self.live_products.append(len(list(dest.glob('*.spv'))))
        summary = f'translated: {len(jobs)-bad} ok, {bad} failed\n'
        if affected and self.behavior in ('process-failed', 'crash-after-output'):
            return subprocess.CompletedProcess(argv, 17, '', 'injected translator failure')
        return subprocess.CompletedProcess(argv, 1 if bad else 0, summary, '')

    def run_export(self):
        table = self.root / 'shader_map.tsv'
        count = self.shader_count or (2 if self.second_shader else 1)
        table.write_text(''.join(f'{self.stage}_test.bin\t0\t0\t{k:016x}\t0\n' for k in range(1, count + 1)))
        (self.root / 'pkg' / f'{self.stage}_test.bin').write_bytes(b'fixture')
        game = SimpleNamespace(table=lambda name: self.root / name,
                               get=lambda key, default: self.profile_options.get(key, default))
        try: products = importlib.import_module('shader_products')
        except ModuleNotFoundError: products = None
        self.wave_dirs.clear(); self.live_products.clear(); self.retry_batch_lengths.clear()
        env = dict(collections=collections, cf=cf, gc=gc, os=os, json=json, mmap=mmap, struct=struct,
                   errno=errno, shutil=shutil, contextlib=contextlib,
                   tempfile=tempfile, subprocess=subprocess, dmsv=dmsv, Path=Path, re=re, signal=signal,
                   shader_products=products, spv_half=spv_half, spv_precise=spv_precise,
                   spv_texture_offsets=spv_texture_offsets,
                   encode_resolution_meta=encode_resolution_meta, GAME=game, MAP=str(table), XLATE_DLL='translator.dll',
                   a=SimpleNamespace(pkg=str(self.root/'pkg'), out=str(self.out), capture=None, keys='',
                                     jobs=self.jobs, batch_size=self.batch_size, dotnet='dotnet', zstd=0, report=str(self.report)),
                   STAGES={'vs': 0, 'cs': 5}, kinds_all=collections.Counter(),
                   captured=lambda _: {}, records=lambda _: [b'fixture'],
                   record_at=lambda mapped, offsets, idx: offsets[idx],
                   job_for=lambda key, stage, rec, w: ({'key': key, 'attr': {}}, b''),
                   int_inputs=lambda spv: {'0': 'uint'} if self.retry_keys is None or struct.unpack_from('<I', spv, 8)[0] in self.retry_keys else {},
                   spirv_bindings=lambda _: (self.bindings, [1, 1, 1], {1: [0, 0, 0], 3: [0, 0, 0]}),
                   refl_bin=lambda cl,c1,hdr: struct.pack('<5I', 0, 0, *hdr),
                   classify=lambda *args: None)
        source = TOOLS / 'shader_vk.py'; tree = ast.parse(source.read_text())
        nodes = [n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == 'main']
        exec(compile(ast.Module(body=nodes, type_ignores=[]), str(source), 'exec'), env)
        with mock.patch.dict(os.environ, {'WORK': str(self.root)}), mock.patch.object(subprocess, 'run', side_effect=self.translate), contextlib.redirect_stdout(self.log):
            with tempfile.TemporaryDirectory(dir=self.root) as work:
                env['main'](work)

    def test_legacy_fp_lowering_opt_out_preserves_texture_offset_pass(self):
        self.profile_options['android_legacy_fp_lowering'] = 'on'
        with mock.patch.object(spv_half, 'lower', wraps=spv_half.lower) as half, \
             mock.patch.object(spv_precise, 'lower', wraps=spv_precise.lower) as precise, \
             mock.patch.object(spv_texture_offsets, 'lower', wraps=spv_texture_offsets.lower) as offsets:
            self.run_export()
            half.assert_not_called()
            precise.assert_not_called()
            offsets.assert_called_once()
        self.assertEqual(json.loads(self.report.read_text())['failed'], [])

    def test_default_fp_lowering_keeps_both_correctness_passes(self):
        with mock.patch.object(spv_half, 'lower', wraps=spv_half.lower) as half, \
             mock.patch.object(spv_precise, 'lower', wraps=spv_precise.lower) as precise:
            self.run_export()
            half.assert_called_once()
            precise.assert_called_once()
        self.assertEqual(json.loads(self.report.read_text())['failed'], [])

    def test_many_waves_release_translated_products_before_next_wave(self):
        self.shader_count = 23
        self.batch_size = 2
        self.run_export()
        self.assertGreater(len(self.wave_dirs), 1)
        self.assertLessEqual(max(self.live_products), 5)
        self.assertTrue(all(not wave.exists() for wave in self.wave_dirs))
        with dmsv.Bundle(self.out) as bundle:
            self.assertEqual([e[0] for e in bundle.entries], list(range(1, 24)))
        self.assertEqual(json.loads(self.report.read_text())['failed'], [])

    def test_sparse_vertex_retries_are_coalesced_across_primary_waves(self):
        self.stage = 'vs'; self.shader_count = 80; self.batch_size = 8
        self.retry_keys = set(range(1, 81, 8))
        self.run_export()
        # Ten primary waves and only two retry invocations, rather than
        # starting another translator for each individual vertex shader.
        self.assertEqual(self.retry_batch_lengths, [8, 2])
        self.assertEqual(self.calls, 12)
        self.assertLessEqual(max(self.live_products), 8)
        self.assertTrue(all(not wave.exists() for wave in self.wave_dirs))
        with dmsv.Bundle(self.out) as bundle:
            self.assertEqual([e[0] for e in bundle.entries], list(range(1, 81)))
        self.assertEqual(json.loads(self.report.read_text())['failed'], [])

    def test_translator_disk_full_is_fatal_not_an_unsupported_shader(self):
        self.batch_size = 2; self.behavior = 'disk-full'
        with self.assertRaises(OSError) as cm:
            self.run_export()
        self.assertEqual(cm.exception.errno, errno.ENOSPC)
        self.assertEqual(self.out.read_bytes(), b'previous bundle')
        self.assertFalse(self.report.exists())
        self.assertTrue(all(not wave.exists() for wave in self.wave_dirs))

    def test_memory_kill_retries_with_smaller_batches(self):
        self.second_shader = True
        self.batch_size = 2
        self.behavior = 'pressure'
        self.run_export()
        self.assertEqual(self.batch_lengths, [2, 1, 1])
        self.assertEqual(json.loads(self.report.read_text())['failed'], [])
        with dmsv.Bundle(str(self.out)) as bundle:
            self.assertEqual([entry[0] for entry in bundle.entries], [1, 2])

    def test_parallel_finalization_matches_serial_bundle_and_report(self):
        self.second_shader = True
        self.jobs = 1
        self.run_export()
        serial, report = self.out.read_bytes(), self.report.read_bytes()
        self.jobs = 2
        self.run_export()
        self.assertEqual(self.out.read_bytes(), serial)
        self.assertEqual(self.report.read_bytes(), report)

    def test_persistent_memory_kill_preserves_previous_bundle(self):
        self.second_shader = True
        self.batch_size = 2
        self.behavior = 'always-killed'
        with self.assertRaisesRegex(RuntimeError, 'still ran out of memory or was killed'):
            self.run_export()
        self.assertEqual(self.out.read_bytes(), b'previous bundle')
        self.assertFalse(self.report.exists())

    def test_normal_per_shader_failure_keeps_best_effort_export(self):
        self.behavior = 'partial'; self.second_shader = True
        self.run_export()
        report = json.loads(self.report.read_text())
        self.assertEqual(report['expected'], [['0000000000000001',5], ['0000000000000002',5]])
        self.assertEqual(report['failed'], [['0000000000000002','no output']])
        with dmsv.Bundle(str(self.out)) as bundle:
            self.assertEqual([e[0] for e in bundle.entries], [1])

    def assert_failed(self, key, reason, emitted):
        report = json.loads(self.report.read_text())
        self.assertEqual([row[0] for row in report['failed']], [key])
        self.assertIn(reason, report['failed'][0][1])
        self.assertIn('[RED] ' + key, self.log.getvalue())
        with dmsv.Bundle(str(self.out)) as bundle:
            self.assertEqual([e[0] for e in bundle.entries], emitted)

    def test_failed_translator_batch_does_not_stop_other_batches(self):
        self.second_shader = True; self.jobs = 2; self.bad_key = '0000000000000002'
        for behavior in ('process-failed', 'launch-failed'):
            with self.subTest(behavior=behavior):
                self.behavior = behavior; self.run_export()
                self.assert_failed(self.bad_key, 'translator', [1])

    def test_crashed_batch_retains_valid_output_from_same_batch(self):
        self.second_shader = True
        self.bad_key = '0000000000000002'
        self.behavior = 'crash-after-output'
        self.run_export()
        self.assert_failed(self.bad_key, 'translator', [1])

    def test_completed_batch_retains_valid_shader_when_failed_shader_left_spirv(self):
        self.second_shader = True
        self.bad_key = '0000000000000002'
        self.behavior = 'failed-after-spv'
        self.run_export()
        self.assert_failed(self.bad_key, 'omitted reflection', [1])

    def test_all_failed_shaders_keep_best_effort_empty_export(self):
        self.behavior = 'process-failed'; self.run_export()
        self.assert_failed('0000000000000001', 'translator', [])

    def test_missing_reflection_omits_only_bad_shader(self):
        self.second_shader = True; self.bad_key = '0000000000000002'; self.reflect = False
        self.run_export(); self.assert_failed(self.bad_key, 'omitted reflection', [1])

    def test_wrong_or_incomplete_reflection_omits_only_bad_shader(self):
        self.second_shader = True; self.bad_key = '0000000000000002'
        for bad in ({}, {**reflection(), 'key': 'wrong'}, {**reflection(self.bad_key), 'stage': 'vs'},
                    {**reflection(self.bad_key), 'sbufs': [{}]}, {**reflection(self.bad_key), 'images': None}):
            with self.subTest(resource=bad):
                self.bad_resource = bad; self.run_export()
                self.assert_failed(self.bad_key, 'reflection', [1])

    def test_malformed_module_omits_only_bad_shader(self):
        self.second_shader = True; self.bad_key = '0000000000000002'; self.behavior = 'bad-module'
        for self.stage in ('cs', 'vs'):
            with self.subTest(stage=self.stage):
                self.run_export(); self.assert_failed(self.bad_key, 'SPIR-V', [1])

    def test_binding_validation_failure_is_reported(self):
        self.bindings = [dict(name='cp_s0', binding=3, type='ssbo')]
        self.run_export(); self.assert_failed('0000000000000001', 'reflection', [])

    def test_second_pass_cannot_reuse_first_pass_shader(self):
        self.stage = 'vs'; self.behavior = 'second-missing'
        self.second_shader = True; self.bad_key = '0000000000000002'
        self.run_export(); self.assert_failed(self.bad_key, 'no output', [1])

    def test_export_reports_exact_expected_inventory(self):
        self.run_export()
        self.assertTrue(self.report.is_file())
        report = json.loads(self.report.read_text())
        self.assertEqual(report['expected'], [['0000000000000001', 5]])
        self.assertEqual(report['failed'], [])
        with dmsv.Bundle(str(self.out)) as b:
            self.assertEqual([(x[0], x[1]) for x in b.entries], [(1, 5)])


class ProductValidation(unittest.TestCase):
    def test_module_header_framing_and_stage_rejected(self):
        import shader_products
        good = module('cs')
        cases = [good[:-1], b'NOPE'+good[4:], good[:4]+struct.pack('<I', 0x10400)+good[8:],
                 good[:16]+struct.pack('<I', 1)+good[20:], good+struct.pack('<I', 0),
                 good+struct.pack('<I', 5<<16|17)]
        for data in cases:
            with self.subTest(data=data[-8:]), self.assertRaises(ValueError): shader_products.validate_spirv(data, 5)
        with self.assertRaises(ValueError): shader_products.validate_spirv(good, 0)
        shader_products.validate_spirv(good, 5)

    def test_storage_binding_requires_matching_metadata(self):
        import shader_products
        binds = [dict(name='cp_s0', binding=3, type='ssbo')]
        res = reflection()
        with self.assertRaises(ValueError): shader_products.validate_bindings(binds, res)
        row = dict(binding=3, slot=0, cb_slot=0, cb_offset=132, flags=1)
        res['sbufs'] = [row]
        shader_products.validate_bindings(binds, res)
        res['sbufs'] = [{**row, 'binding': 4}]
        with self.assertRaises(ValueError): shader_products.validate_bindings(binds, res)

    def test_batch_exit_protocol_requires_complete_matching_summary(self):
        import shader_products
        for code, summary in [(1, ''), (1, 'translated: 0 ok, 2 failed'),
                              (0, 'translated: 0 ok, 1 failed'),
                              (1, 'translated: 1 ok, 0 failed'),
                              (1, 'translated: 0 ok, 1 failed\ncrashed')]:
            with self.subTest(code=code, summary=summary), self.assertRaises(RuntimeError):
                shader_products.check_batch(subprocess.CompletedProcess([], code, summary, ''), 1)
        shader_products.check_batch(subprocess.CompletedProcess([], 1, 'translated: 0 ok, 1 failed\n', ''), 1)

    def test_bundle_inventory_checked_without_reading_payloads_in_both_versions(self):
        import shader_products
        report = {'schema': 1, 'expected': [['0000000000000001', 5]], 'failed': []}
        with tempfile.TemporaryDirectory(prefix='nx2a_shader_products_') as tmp:
            path = Path(tmp) / 'out.dmsv'
            for level in ([0, 3] if dmsv.zstd_mod() else [0]):
                dmsv.write(str(path), [(1, 5, module('cs'), struct.pack('<5I', 0, 0, 1, 1, 1))], level=level)
                with mock.patch.object(dmsv.Bundle, 'spv', side_effect=AssertionError('duplicate module read')), \
                     mock.patch.object(dmsv.Bundle, 'refl', side_effect=AssertionError('duplicate reflection read')):
                    self.assertEqual(shader_products.check_bundle(path, report), (1, 1, True))
                for bad in ({'schema':1,'expected':[['0000000000000002',5]],'failed':[]},
                            {'schema':1,'expected':[['0000000000000001',5]]*2,'failed':[]},
                            {'schema':1,'expected':[['0000000000000001',5]],'failed':[['0000000000000001','missing']]}):
                    with self.assertRaises(ValueError): shader_products.check_bundle(path, bad)
                partial = dict(schema=1, expected=[['0000000000000001',5], ['0000000000000002',5]],
                               failed=[['0000000000000002', 'no output']])
                self.assertEqual(shader_products.check_bundle(path, partial), (1, 2, False))
                dmsv.write(str(path), [], level=level)
                empty = dict(schema=1, expected=[['0000000000000001',5]], failed=[['0000000000000001', 'no output']])
                self.assertEqual(shader_products.check_bundle(path, empty), (0, 1, False))


if __name__ == '__main__': unittest.main()
