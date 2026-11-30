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
