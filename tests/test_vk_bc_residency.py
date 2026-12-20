"""Exercise the native BC sweep with the production format mapping."""
from pathlib import Path
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'


class BCResidency(unittest.TestCase):
    def test_snapshot(self):
        code = r"""
#include <assert.h>
#include <stdint.h>
#include "radv_test_flags.h"
enum { VK_CONTENT_CPU = 2, NVN_TEXTURE_FLAGS_IMAGE = 1, NVN_TEXTURE_FLAGS_LINEAR = 2,
       NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET = 4, NVN_TEXTURE_FLAGS_SPARSE = 8 };
typedef struct {
    uint64_t native_bc_bytes, used, pkg_complete_seq, content_seq;
    int nvn_format, layers, packaged, pkg_mem, content_kind, pkg_upload_pending,
        pkg_sparse, gpu_w, wseq, novl, plain_alias_incomplete, bc_of, bc_draw,
        bc4_mask, rs_backing, present_backing, rs_presented, d, samples, levels, flags;
} vkimg_t;
#include "gfx_vk_bc_residency.h"
int main(void) {
    vk_bc_residency s = {0};
    vkimg_t t = {.nvn_format=0x46, .native_bc_bytes=4096, .layers=83, .used=100,
        .packaged=1, .pkg_mem=1, .pkg_complete_seq=2, .content_seq=2,
        .content_kind=VK_CONTENT_CPU, .d=1, .samples=1, .levels=11};
    vk_bc_observe(&s,&t,1900,1800);
    assert(s.images==1 && s.cold==4096 && s.candidate_cold==4096 && s.arrays==4096);
    t.nvn_format=0x4d; t.layers=1;
    vk_bc_observe(&s,&t,99,1800);
    assert(s.total==8192 && s.by_family[0]==4096 && s.by_family[6]==4096);
    assert(s.candidates==8192 && s.arrays==4096 && s.cold==4096);
#define EXCLUDE(field,value) do { vkimg_t b=t; b.field=value; vk_bc_observe(&s,&b,1900,1800); assert(s.candidates==8192); } while(0)
    EXCLUDE(gpu_w,1); EXCLUDE(wseq,1); EXCLUDE(novl,1); EXCLUDE(pkg_sparse,1);
    EXCLUDE(bc4_mask,1); EXCLUDE(pkg_upload_pending,1); EXCLUDE(content_seq,3);
    EXCLUDE(flags,NVN_TEXTURE_FLAGS_IMAGE); EXCLUDE(levels,1); EXCLUDE(rs_presented,1);
    assert(s.cold_arrays==4096 && s.candidate_arrays==4096 && s.cold_candidate_arrays==4096);
    t.layers=2;
    EXCLUDE(gpu_w,1);
    assert(s.cold_arrays==8192 && s.candidate_arrays==4096 && s.cold_candidate_arrays==4096);
    unsigned n=s.images;
    EXCLUDE(native_bc_bytes,0); EXCLUDE(nvn_format,0);
    assert(s.images==n);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'snapshot'
            subprocess.run(['cc','-std=gnu11','-Wall','-Werror','-I',str(SRC),
                            '-x','c','-','-o',str(exe)], input=code, text=True, check=True)
            subprocess.run([exe], check=True)
