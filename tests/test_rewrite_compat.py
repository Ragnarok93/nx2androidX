import unittest
from porter.rewrite_compat import compatible_ffr_legacy, FFR_OLD, FFR_CURRENT, FFR_MODULES

class FfrRewriteCompatibility(unittest.TestCase):
    def setUp(self):
        self.record = ''.join(f'{h}  {p}\n' for p, h in FFR_OLD.items())
        self.modules = [{'build_id': bid} for bid in FFR_MODULES]
        self.stale = ['patch_nso.py', 'nso_asm.py']

    def check(self, **kwargs):
        inputs = dict(title_id='0100606026F12000', record=self.record,
                      stale=self.stale, modules=self.modules, current=FFR_CURRENT)
        inputs.update(kwargs)
        return compatible_ffr_legacy(**inputs)

    def test_audited_transition(self):
        self.assertTrue(self.check())

    def test_unknown_source_hash(self):
        self.assertFalse(self.check(record=self.record.replace(FFR_OLD['patch_nso.py'], '0' * 64)))
        self.assertFalse(self.check(current=dict(FFR_CURRENT, **{'patch_nso.py': '0' * 64})))

    def test_other_title_or_module(self):
        self.assertFalse(self.check(title_id='010035F022078000'))
        self.assertFalse(self.check(modules=self.modules[:-1]))
        self.assertFalse(self.check(modules=self.modules + self.modules[:1]))

    def test_unrelated_change_or_duplicate(self):
        self.assertFalse(self.check(stale=self.stale + ['patches.py']))
        self.assertFalse(self.check(record=self.record + self.record))


class FfrRuntimeUpgrade(unittest.TestCase):
    """Exercise the updater against the shipped sources and FFR 1.0.1 patch tables."""

    patch_versions = (
        '6c3d18497cc1a31fc3ed560162e973b326daa640eb2bb013e9adfe30d8e5e82d',
        '4d8e49d8ba2f6275b341413ae1823c422f2a743b4f331fec74625bf0ed7408a5',
        'bc5fe47c5d163ded449aeeb30d38f818a58dcc1d7ee2c07e07553c1591924a3c',
    )

    def setUp(self):
        from porter import host
        from porter.file_hash import file_hexdigest
        self.host = host
        self.title = '0100606026F12000'
        self.profile = host.DM / 'games' / self.title
        tools = host.DM / 'tools'
        self.sources = {p: file_hexdigest(tools / p, 'sha256') for p in (
            'patch_nso.py', 'nso_asm.py', 'nso_code.py', 'ue_malloc.py', 'loader_census.py',
            'ue_fixed_rate.py', 'fps_target.py', 'ue_region.py', 'nso_syms.py', 'ue_cvar.py',
            'sdk_patches.py', f'../games/{self.title}/patches.py')}
        self.modules = []
        patches = [host._tables(p) for p in (tools / 'sdk_patches.py', self.profile / 'patches.py')]
        for bid in sorted(FFR_MODULES):
            header = f'# BUILD_ID\t{bid}\n'
            rows = ''.join(f'{off:#x}\t{old}\t{new}\t{why}\n' for table in patches
                           for off, old, new, why in table['CUTS'].get(bid, []))
            self.modules.append(host.module_tables(header + rows, header))

    def stale(self, digest, **changes):
        sources = {**self.sources, 'patch_nso.py': digest, **changes}
        record = ''.join(f'{h}  {name}\n' for name, h in sources.items())
        return self.host.stale_sources(record, self.title, modules=self.modules)

    def test_audited_patch_only_upgrades(self):
        # The previous updater still required an obsolete destination digest.
        self.assertEqual({name: self.sources[name] for name in FFR_CURRENT}, FFR_CURRENT)
        self.assertEqual(self.stale(self.sources['patch_nso.py']), [])
        for digest in self.patch_versions:
            with self.subTest(digest=digest):
                self.assertEqual(self.stale(digest), [])
        self.assertEqual(self.stale(FFR_OLD['patch_nso.py'], **{'nso_asm.py': FFR_OLD['nso_asm.py']}), [])

    def test_unknown_or_mixed_rewriter(self):
        known = self.patch_versions[0]
        self.assertEqual(self.stale('0' * 64), ['patch_nso.py'])
        self.assertEqual(self.stale(FFR_OLD['patch_nso.py']), ['patch_nso.py'])
        for name in ('nso_asm.py', 'nso_code.py', 'ue_region.py', f'../games/{self.title}/patches.py'):
            with self.subTest(source=name):
                self.assertIn('patch_nso.py', self.stale(known, **{name: '0' * 64}))

    def test_exact_patches_and_modules_required(self):
        known = self.patch_versions[0]
        for module in self.modules:
            for rows in ('obs', 'cuts'):
                module[rows].append((0, 'ff', '00'))
                self.assertEqual(self.stale(known), ['patch_nso.py'])
                module[rows].pop()
            if module['cuts']:
                removed = module['cuts'].pop()
                self.assertEqual(self.stale(known), ['patch_nso.py'])
                module['cuts'].append(removed)
        self.modules.pop()
        self.assertEqual(self.stale(known), ['patch_nso.py'])
