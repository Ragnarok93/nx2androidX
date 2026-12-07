"""A real presentation slot must remain available across optional prefixes."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class PresentSlotReservation(unittest.TestCase):
    def test_all_ready_masks_and_wrapping_cursors(self):
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "gfx_vk_present_slot.h"
static unsigned mask,polls;
static int ready(unsigned k){assert(k<8);polls++;return !!(mask&(1u<<k));}
int main(void){
    for(unsigned m=0;m<256;m++)for(unsigned n=0;n<=3;n++)for(unsigned off=0;off<16;off++){
        uint32_t cur=UINT32_MAX-7+off;mask=m;polls=0;
        struct dm_present_slot_plan p=dm_present_reserve_real(cur,n,ready);
        if(!n){assert(!polls&&!p.reserved&&!p.optional_limit&&p.real_cursor==cur);continue;}
        assert(polls<=n+1&&p.optional_limit<=n);
        if(p.reserved){assert(p.real_cursor==cur+p.optional_limit&&ready(p.real_cursor%8));
            for(unsigned i=0;i<p.optional_limit;i++)assert((cur+i)%8!=p.real_cursor%8);
            for(unsigned i=p.optional_limit+1;i<=n;i++)assert(!(mask&(1u<<((cur+i)%8))));
        }else{assert(!p.optional_limit&&p.real_cursor==cur);for(unsigned i=0;i<=n;i++)assert(!(mask&(1u<<((cur+i)%8))));}
    }
    for(unsigned m=0;m<256;m++)for(unsigned off=0;off<16;off++){
        uint32_t cur=UINT32_MAX-7+off;mask=m;polls=0;
        unsigned n=0;while(n<4&&(mask&(1u<<((cur+n)%8))))n++;
        assert(dm_present_preflight_capacity(cur,ready)==(n?n-1:0));
        assert(polls<=4);
    }
    puts("16384 reservation and 4096 preflight slot cases PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_real_reservation_precedes_optional_recording(self):
        s=(A/'gfx_vk_present.c').read_text()
        body=s[s.index('struct dm_present_slot_plan slots='):s.index('g_pace_source_recovery = !accepted_real;')]
        self.assertLess(body.index('dm_present_reserve_real('),body.index('present_one(NULL, gen[g]'))
        self.assertIn('g < slots.optional_limit',body)
        self.assertLess(body.index('g_pi=slots.real_cursor;'),body.index('present_one(source, source->img'))
        self.assertIn('(unsigned)accepted_generated',body)

    def test_preflight_caps_before_generation_recording(self):
        s=(A/'gfx_vk_present.c').read_text()
        i=s.index('unsigned fg_capacity=fg_capacity_check?')
        self.assertLess(i,s.index('int ng = dm_fg_frame',i))
        fg=(A/'dm_framegen.c').read_text()
        i=fg.index('if (ng>present_capacity)')
        self.assertLess(i,fg.index('VkResult result = begin_slot(slot);',i))
        self.assertLess(i,fg.index('lsfg_chain_generate_timed(',i))
        self.assertIn('F.pacer.issued=ng;',fg[i:fg.index('// Only a recent stable',i)])
