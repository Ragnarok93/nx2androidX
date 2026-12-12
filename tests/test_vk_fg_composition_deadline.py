"""Account for matching recent generated-output composition before LSFG dispatch."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class FgCompositionDeadline(unittest.TestCase):
    def test_matching_samples_and_combined_deadline(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_pace_policy.h"
#include "gfx_vk_present_admission.h"
int main(void){
    dm_present_acquire_history w={0};
    uint64_t r=8333333;
    dm_present_acquire_note(&w,1,r,r+5000000);
    dm_present_acquire_note(&w,1,r,r+6000000);
    assert(dm_present_service_ns(&w,2,r,1000000)==1000000);
    dm_present_acquire_note(&w,2,r,r+4000000);
    dm_present_acquire_note(&w,2,r,0);
    assert(dm_present_service_ns(&w,3,r,1000000)==4000000);
    assert(dm_present_service_ns(&w,3,r,5000000)==5000000);
    assert(!dm_present_service_ns(&w,3,r*2,0));
    assert(!dm_present_service_ns(&w,4,r,0));
    dm_present_acquire_note(&w,3,r,r);
    assert(!dm_present_service_ns(&w,4,r,0));
    dm_present_acquire_note(&w,4,r,UINT64_MAX);
    dm_present_acquire_note(&w,5,r,UINT64_MAX);
    assert(dm_present_service_ns(&w,6,r,0)==r);
    dm_present_acquire_note(&w,6,0,1);
    assert(!dm_present_service_ns(&w,7,r,0));
    vk_pace_cost_history h={0};
    uint32_t geo[]={1280,720,1920,1080,2400,1080};
    vk_pace_cost_key k={{1280,720,1920,1080,2400,1080,37,37,1,0,0,0}};
    assert(!vk_pace_fg_compose_ns(&h,geo,37,1,10));
    vk_pace_cost_record(&h,k,10,2000000);
    k.words[9]=1u<<6;vk_pace_cost_record(&h,k,11,9000000); // real output
    k.words[9]=0;k.words[2]=1280;vk_pace_cost_record(&h,k,12,8000000); // other geometry
    k.words[2]=1920;k.words[8]=2;vk_pace_cost_record(&h,k,13,7000000); // other rotation
    k.words[8]=1;k.words[9]=8;vk_pace_cost_record(&h,k,14,3000000); // matching overlay
    assert(vk_pace_fg_compose_ns(&h,geo,37,1,15)==3000000);
    assert(!vk_pace_fg_compose_ns(&h,geo,37,1,31));
    assert(!vk_pace_fg_compose_ns(&h,geo,43,1,15));
    assert(dm_present_generation_fits(1000000,10000000,4.0));
    assert(!dm_present_generation_fits_composed(1000000,10000000,4.0,2,3000000));
    assert(dm_present_generation_fits_composed(1000000,10000000,4.0,1,3000000));
    assert(dm_present_generation_fits_composed(1000000,10000000,4.0,2,0));
    assert(!dm_present_generation_fits_composed(10000000,10000000,0,1,0));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_admission_precedes_graph_recording(self):
        f=(A/'dm_framegen.c').read_text()
        i=f.index('if (!dm_present_generation_fits_composed(')
        self.assertLess(i,f.index('VkResult result = begin_slot(slot);',i))
        p=(A/'gfx_vk_present.c').read_text()
        i=p.index('dm_fg_set_present_compose_ns(fg_capacity_check?')
        self.assertLess(i,p.index('int ng = dm_fg_frame',i))
