"""Revision history must never certify an overlapping or unknown write."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class UbdChanges(unittest.TestCase):
    def test_disjoint_history_and_gaps(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_ubd_changes.h"
int main(void){
    vk_ubd_changes h={0};
    vk_ubd_change_record(&h,2,100,20);
    assert(vk_ubd_changes_disjoint(&h,1,2,120,4));
    assert(!vk_ubd_changes_disjoint(&h,1,2,119,4));
    assert(!vk_ubd_changes_disjoint(&h,1,3,200,4));
    vk_ubd_change_record(&h,4,300,4);
    assert(!vk_ubd_changes_disjoint(&h,2,4,200,4));
    for(uint64_t g=5;g<=12;g++)vk_ubd_change_record(&h,g,300+g,4);
    assert(vk_ubd_changes_disjoint(&h,4,12,200,4));
    assert(!vk_ubd_changes_disjoint(&h,3,12,200,4));
    assert(!vk_ubd_changes_disjoint(&h,4,12,UINT64_MAX-1,4));
    assert(!vk_ubd_changes_disjoint(&h,12,11,200,4));
    assert(!vk_ubd_changes_disjoint(&h,0,12,200,4));
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
