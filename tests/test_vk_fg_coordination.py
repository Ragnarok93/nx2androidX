"""Exercise the production cross-workload recovery guard."""
import subprocess,tempfile,unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
class FGCoordination(unittest.TestCase):
    def test_recovery_requires_stability(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_fg_coordination.h"
int main(void){
    dm_fg_coordination c={0};
    assert(!dm_fg_coordination_recover(&c,0));
    assert(dm_fg_coordination_update(&c,10,100,0));
    assert(!dm_fg_coordination_recover(&c,4000000099ULL));
    assert(dm_fg_coordination_recover(&c,4000000100ULL));
    assert(!dm_fg_coordination_update(&c,10,5000000000ULL,1));
    assert(!dm_fg_coordination_recover(&c,9000000000ULL));
    assert(!dm_fg_coordination_update(&c,10,9000000000ULL,0));
    assert(!dm_fg_coordination_recover(&c,12000000000ULL));
    assert(dm_fg_coordination_recover(&c,13000000000ULL));
    assert(dm_fg_coordination_update(&c,11,14000000000ULL,0));
    assert(!dm_fg_coordination_recover(&c,14000000000ULL));
    assert(dm_fg_coordination_update(&c,11,100,0));
    assert(!dm_fg_coordination_recover(&c,100));
    // A valid native-size bypass is not an unsuccessful temporal probe.
    assert(!dm_fg_temporal_blocked(1,0,10,10,1));
    assert(dm_fg_temporal_blocked(1,0,11,10,1));
    assert(dm_fg_temporal_blocked(1,0,10,10,0));
    assert(dm_fg_temporal_blocked(1,0,0,0,1));
    assert(!dm_fg_temporal_blocked(1,1,10,0,1));
    assert(!dm_fg_temporal_blocked(0,0,10,0,1));
    dm_fg_coordination native={0};
    for(uint64_t i=1;i<=161;i++)
        dm_fg_coordination_update(&native,4,i*25000000,
            dm_fg_temporal_blocked(1,0,i,i,1));
    assert(dm_fg_coordination_recover(&native,161*25000000ULL));
    dm_fg_coordination_update(&native,4,162*25000000ULL,1);
    assert(!dm_fg_coordination_recover(&native,162*25000000ULL));
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                '-I',str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)

    def test_geometry_only_bypass_is_ticket_scoped(self):
        android=ROOT/'nxnative/dm/android'
        s=(android/'gfx_vk_spatial.h').read_text()
        self.assertIn('g_spatial.temporal_inapplicable_ticket = 0;',s)
        bypass=s.split('if (dm_recon_non_enlarging_bypass(native_grid, g_spatial.explicit_target, sharpness))',1)[1].split('return NULL;',1)[0]
        self.assertIn('g_spatial.temporal_inapplicable_ticket = ticket;',bypass)
        success=s.split('// Effective sharpening is part of LSFG',1)[1].split('submit_error:',1)[0]
        self.assertIn('temporal_inapplicable && (!sharpness || output_sharpness)',success)
        p=(android/'gfx_vk_present.c').read_text()
        self.assertIn('dm_fg_temporal_blocked(temporal_fallback,coordination_only,ticket,',p)
        self.assertIn('g_spatial.temporal_inapplicable_ticket,fg_source!=NULL)',p)
