import tempfile
import unittest
from pathlib import Path
from porter.botw_shader_evidence import verify

NAMES = ('shader_map.tsv', 'shader_facts.tsv', 'shader_pairs.tsv')
A, B, C, D, E = (f'{i:016x}' for i in range(1, 6))


def tables(keys, facts, pairs):
    return dict(zip(NAMES, (
        ('package\tindex\tstage\tdm_ctl_sha16\tsource\n' + ''.join(
            f'pkg.bin\t{i}\t{stage}\t{k}\tfile\n' for i, (k, stage) in enumerate(keys))).encode(),
        ''.join(f'{k}\t{v}\n' for k, v in facts).encode(),
        ''.join(f'{v}\t{p}\n' for v, p in pairs).encode(),
    )))


class BotwShaderEvidence(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(); self.addCleanup(tmp.cleanup)
        self.base, self.union, self.selected = [Path(tmp.name)/n for n in ('base', 'union', 'selected')]
        for p in (self.base, self.union, self.selected): p.mkdir()
        self.write(self.base, tables([(A,'vertex'),(B,'pixel'),(C,'compute')], [(C,'{"local":[1,1,1],"shared":0}')], [(A,B)]))
        self.write(self.union, tables([(A,'vertex'),(B,'pixel'),(C,'compute'),(D,'vertex'),(E,'pixel')], [(C,'{"local":[1,1,1],"shared":0}')], [(A,B),(D,E)]))
        self.good = tables([(D,'vertex'),(E,'pixel'),(C,'compute'),(B,'pixel')], [(C,'{"local":[1,1,1],"shared":0}')], [(D,E)])
        self.write(self.selected, self.good)

    def write(self, path, data):
        for name, value in data.items(): (path/name).write_bytes(value)

    def check(self): return verify(self.base, self.union, self.selected, expected_count=4)

    def test_selected_layout_may_differ_and_shared_key_may_be_absent(self):
        self.assertEqual(self.check(), 4)

    def test_missing_unknown_changed_or_duplicate_key_rejected(self):
        for old, new in ((D, A),(E, 'aaaaaaaaaaaaaaaa'), ('vertex\t'+D, 'pixel\t'+D), (E, D), ('3\tpixel', '2\tpixel')):
            with self.subTest(old=old,new=new):
                self.write(self.selected, self.good)
                p=self.selected/NAMES[0]; p.write_bytes(p.read_bytes().replace(old.encode(),new.encode()))
                with self.assertRaises(ValueError): self.check()

    def test_count_facts_and_pairs_fail_closed(self):
        for name, data in ((NAMES[0],self.good[NAMES[0]].splitlines(keepends=True)[0]),
                           (NAMES[1],b''),(NAMES[1],self.good[NAMES[1]].replace(b'"shared":0',b'"shared":1')),
                           (NAMES[2],b''),(NAMES[2],f'{A}\t{B}\n'.encode()),
                           (NAMES[2],self.good[NAMES[2]]*2)):
            with self.subTest(name=name,data=data):
                self.write(self.selected,self.good); (self.selected/name).write_bytes(data)
                with self.assertRaises(ValueError): self.check()

    def test_manual_pixel_facts_are_also_preserved(self):
        for folder in (self.base, self.union, self.selected):
            p = folder/NAMES[1]
            p.write_bytes(p.read_bytes() + f'{B}\t{{"fout":{{"0":"uint"}}}}\n'.encode())
        self.assertEqual(self.check(), 4)

    def test_manual_facts_for_absent_shader_are_emitted_by_splitter(self):
        row = f'{A}\t{{"fout":{{"0":"uint"}}}}\n'.encode()
        (self.base/'shader_facts_manual.tsv').write_bytes(row)
        for folder in (self.base,self.union,self.selected):
            p=folder/NAMES[1]; p.write_bytes(p.read_bytes()+row)
        self.assertEqual(self.check(),4)

    def test_reference_inconsistency_is_rejected(self):
        (self.union/NAMES[2]).write_bytes(f'{D}\t{E}\n'.encode())
        with self.assertRaises(ValueError): self.check()
