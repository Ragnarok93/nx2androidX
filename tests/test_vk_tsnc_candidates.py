"""Keep capture screening conservative and avoid double-counting aliases."""
from pathlib import Path
import importlib.util
import unittest

spec = importlib.util.spec_from_file_location('tsnc_candidates',
    Path(__file__).resolve().parents[1]/'devtools/tsnc_candidates.py')
tool = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tool)


def frame(n, shader='abcd', **changes):
    entries = []
    for i,fmt in enumerate([134,141,141]):
        row = dict(present=str(n),submission=str(n),shader=shader,image=str(i+1),
                   pool='a',guest_offset=str(i*100000),guest_bytes='90000',
                   role='sampled-binding',storage_format=str(fmt),view_format=str(fmt),
                   slot=str(i+1),element='0',aspect='1',view_swizzle_valid='1',
                   view_swizzle='3,4,5,6',stage='1',write_sequence='0',bc_parent_image='0',
                   width='256',height='256',layers='1',depth='1',samples='1',mips='9',
                   layer='0',mip='0',status='metadata',draws='1',dispatches='0')
        row['pass'] = '1'
        row.update(changes)
        entries.append(row)
    return entries


class Candidates(unittest.TestCase):
    def test_unique_ranges(self):
        result = tool.screen([frame(n)+frame(n,'effe') for n in range(2)])
        self.assertEqual(result['repeated_triplets'],2)
        self.assertEqual(result['disjoint_positive_triplets'],1)
        self.assertEqual(result['estimated_payload_delta'],101768)
        self.assertEqual(tool.screen([frame(1)]*3)['repeated_triplets'],0)

    def test_view_compatibility(self):
        rows = [frame(n) for n in range(2)]
        for group in rows:
            group[1]['view_swizzle']='3,4,4,4'
        result = tool.screen(rows)
        self.assertEqual(result['requiring_opacity_check'],1)
        self.assertEqual(result['candidates'][0]['bindings'][1]['swizzle'],'RGGG')
        for group in rows:
            group[0]['view_swizzle']='0,0,0,2'
        self.assertEqual(tool.screen(rows)['requiring_opacity_check'],0)
        rows[1][1]['slot']='7'
        self.assertEqual(tool.screen(rows)['repeated_triplets'],0)
        for group in rows:
            group.append(dict(group[0],slot='4'))
        self.assertEqual(tool.screen(rows)['repeated_triplets'],0)

    def test_array_ranking(self):
        result = tool.screen([frame(n,layers='83') for n in range(2)])
        self.assertEqual(result['estimated_payload_delta'],0)
        self.assertEqual(len(result['largest_excluded_arrays']),3)
        self.assertEqual(result['largest_excluded_arrays'][0]['observations'],2)

    def test_ineligible(self):
        for change in (dict(guest_offset='0'), dict(layers='83'), dict(write_sequence='1'),
                       dict(stage='5'), dict(mip='1'), dict(view_swizzle_valid='0'),
                       dict(view_swizzle='7,7,7,7'), dict(slot='1'), dict(aspect='2'),
                       dict(storage_format='140',view_format='140'), dict(status='dummy-binding')):
            with self.subTest(change=change):
                self.assertEqual(tool.screen([frame(n,**change) for n in range(2)])['repeated_triplets'],0)
        self.assertEqual(tool.screen([frame(1),frame(2),frame(3,role='storage-binding')])['repeated_triplets'],0)
        self.assertEqual(tool.screen([frame(n,width='8',height='8',mips='4') for n in range(2)])['estimated_payload_delta'],0)

    def test_screened_capture(self):
        def live(n, mode='shared-grad'):
            return frame(n,role='tsnc-binding',status=mode)
        marker = frame(1,role='tsnc-screen',image='0')[0]
        rows = [[marker]+frame(1),frame(2)]
        self.assertEqual(tool.screen(rows)['repeated_triplets'],0)
        result = tool.screen([frame(1)+live(1),live(2)])
        self.assertEqual(result['screened_submissions'],2)
        self.assertEqual(result['requiring_opacity_check'],0)
        self.assertEqual(result['candidates'][0]['sampling'],'shared-grad')
        self.assertEqual(tool.screen([live(1),live(2,'shared-lod')])['repeated_triplets'],0)
        self.assertEqual(tool.screen([live(1),frame(2)])['repeated_triplets'],0)
        for rejected, reason in [(live(3,'shader'),'shader'),(live(3)[:2],'incomplete'),
                                 (live(3,'content')[:1]+live(3)[1:],'incomplete')]:
            result = tool.screen([live(1),live(2),frame(3)+rejected])
            self.assertEqual(result['rejected_checks'],{reason:1})
            self.assertEqual(result['disjoint_positive_triplets'],0)
