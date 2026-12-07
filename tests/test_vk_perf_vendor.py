"""Select native Android performance management by actual Vulkan vendor."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class PerfVendor(unittest.TestCase):
    def test_samsung_uses_native_scheduler_and_no_kgsl(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_perf_vendor.h"
int main(void){
    assert(!dm_perf_vendor_kgsl(0x144d));
    assert(dm_perf_vendor_kgsl(0x5143));
    assert(dm_perf_vendor_kgsl(0));
    assert(!dm_perf_vendor_need_pin(0));
    assert(!dm_perf_vendor_need_pin(0x144d));
    assert(dm_perf_vendor_need_pin(0x5143));
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        p=(A/'perf_android.c').read_text()
        self.assertIn('if (dm_perf_vendor_need_pin(atomic_load_explicit',p)
        self.assertIn('int64_t wall=dm_adpf_source_wall(work->start,now);',p)
        self.assertIn('.start=work->start,.wall=wall',p)
        self.assertIn('dm_perf_gpu_vendor(V.props.vendorID);',(A/'gfx_vk_core.c').read_text())
