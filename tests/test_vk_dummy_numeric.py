"""Numeric class of sampled fallback must match the rewritten shader."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class DummyNumeric(unittest.TestCase):
    def test_production_numeric_format(self):
        s=(A/'gfx_vk_tex.c').read_text()
        start=s.index('static int dummy_numeric_class(')
        end=s.index('VkImageView vk_dummy_view(',start)
        code='#include <assert.h>\n'+s[start:end]+r'''
int main(void){
    assert(dummy_numeric_class(0)==0&&dummy_guest_format(0)==0x25);
    assert(dummy_numeric_class(1)==1&&dummy_guest_format(1)==0x27);
    assert(dummy_numeric_class(2)==2&&dummy_guest_format(2)==0x28);
    assert(dummy_numeric_class(-1)==0&&dummy_numeric_class(3)==0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
        self.assertIn('cache[4][2][2][2][3]',s)
        self.assertIn('imgs[4][2][2][3]',s)
        self.assertIn('t.d.format = dummy_guest_format(numeric)',s)
        e=(A/'gfx_vk_exec.c').read_text()
        self.assertIn('return s ? s : nearest ? vk_dummy_sampler_nearest() : vk_dummy_sampler();',e)
        self.assertIn('num = t ? view_num(t,v) : 0;',e)
        self.assertIn('storage, num);',e)
