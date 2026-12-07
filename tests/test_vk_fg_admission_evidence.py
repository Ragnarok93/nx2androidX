"""Validate FG transfer geometry and preserve measured admission evidence on empty slot reuse."""
from pathlib import Path
import subprocess
import tempfile
import unittest

A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class FgAdmissionEvidence(unittest.TestCase):
    def test_geometry_and_slot_timing(self):
        src=(A/'dm_framegen.c').read_text()
        a=src.index('    if (!im->img || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)')
        guard=src[a:src.index(' {',a)+2]
        a=src.index('    fg_timing_read(slot_index); // existing begin_slot fence already retired')
        # Include the conditional if present; baseline must also compile.
        pre='    if (F.timing_pending[slot_index].serial) {\n'
        if src[:a].rstrip().endswith(pre.strip()):
            a=src.rfind(pre,0,a)
        # In the corrected version the indented call contains the search
        # string starting four characters into its line.
        slot=src[a:src.index('    uint32_t qb=slot_index*FG_QUERY_STRIDE;',a)]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#define VK_FORMAT_FEATURE_BLIT_SRC_BIT 1u
typedef struct {uint32_t w,h,samples;unsigned img;} vkimg_t;
static int admit(const vkimg_t *im,int cx,int cy,int cw,int ch){
    struct {unsigned optimalTilingFeatures;} fp={1};
    (void)cx;(void)cy;
'''+guard+r'''
        return 0;
    }
    return 1;
}
typedef struct {uint64_t serial; int valid;} timing;
static struct {timing timing_pending[3],timing_latest;} F;
static struct {timing timing;} fg_decision;
static unsigned reads;
static void fg_timing_read(unsigned slot){
    timing s=F.timing_pending[slot];F.timing_pending[slot].serial=0;
    F.timing_latest.valid=0;++reads;
    if(s.serial) F.timing_latest=s;
}
static void reuse(unsigned slot_index){
'''+slot+r'''
}
int main(int argc,char **argv){
    vkimg_t im={1920,1080,1,1};
    if(argc>1 && argv[1][0]=='g'){
        assert(admit(&im,0,0,1920,1080));
        assert(!admit(&im,1,0,1920,1080));
        assert(!admit(&im,-1,0,1,1));
        assert(!admit(&im,0,-1,1,1));
        assert(admit(&im,1919,1079,1,1));
        assert(!admit(&im,INT_MAX,0,INT_MAX,1));
        im.samples=4;assert(!admit(&im,0,0,1920,1080));
        puts("FG geometry admission PASS");return 0;
    }
    F.timing_latest=(timing){7,1};reuse(0);
    assert(F.timing_latest.valid&&F.timing_latest.serial==7&&!reads&&!fg_decision.timing.valid);
    F.timing_pending[1]=(timing){8,1};reuse(1);
    assert(reads==1&&F.timing_latest.serial==8&&fg_decision.timing.serial==8);
    fg_decision.timing=(timing){0};reuse(1);
    assert(reads==1&&F.timing_latest.valid&&!fg_decision.timing.valid);
    puts("FG timing reuse PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            for arg in ('geometry','timing'):
                with self.subTest(arg=arg):
                    subprocess.run([str(exe),arg],check=True,timeout=5)
