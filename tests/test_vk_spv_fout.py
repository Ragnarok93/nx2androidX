"""SPIR-V fragment output retyping preserves register bits, not numeric values."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class FragmentOutputTest(unittest.TestCase):
    def test_float_output_retyped_with_bitcast(self):
        harness = r'''
#include <assert.h>
#include "gfx_vk_spv_fout.h"
#define OP(n,o) (((n)<<16)|(o))
int main(void) {
    // Minimal instruction fixture: vec4 float output at location 0 and a store.
    uint32_t w[]={0x07230203,0x10000,0,32,0,
        OP(4,OpDecorate),10,DecLocation,0,
        OP(3,OpTypeFloat),1,32,
        OP(4,OpTypeVector),2,1,4,
        OP(4,OpTypePointer),3,SCOutput,2,
        OP(4,OpVariable),3,10,SCOutput,
        OP(5,OpFunction),20,21,0,22,
        OP(2,248),23,
        OP(3,OpStore),10,24,
        OP(1,253),OP(1,56)};
    assert(nx_spv_float_outputs(w,sizeof w/4)==1);
    for(unsigned signedness=0;signedness<2;signedness++) {
        size_t n=0; char err[128];
        uint32_t *r=nx_spv_fout_retype(w,sizeof w/4,!signedness,signedness,&n,err,sizeof err);
        assert(r && n>sizeof w/4);
        assert(nx_spv_float_outputs(r,n)==0);
        unsigned casts=0,stores=0,integer_type=0,cast_id=0;
        for(size_t i=5;i<n;i+=r[i]>>16) {
            unsigned op=r[i]&65535;
            if(op==OpTypeInt && r[i+2]==32 && r[i+3]==signedness) integer_type++;
            if(op==OpBitcast){casts++;cast_id=r[i+2];assert(r[i+3]==24);}
            if(op==OpStore){stores++;assert(r[i+1]==10 && r[i+2]==cast_id);}
        }
        assert(casts==1 && stores==1 && integer_type==1);free(r);
    }
    size_t n=0; char err[128];
    assert(!nx_spv_fout_retype(w,sizeof w/4,2,0,&n,err,sizeof err));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)
            (p / 'fout.c').write_text(harness)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(ROOT / 'nxnative/dm/android'),
                            str(p / 'fout.c'),'-o',str(p / 'fout')],check=True)
            subprocess.run([str(p / 'fout')],cwd=directory,check=True)
