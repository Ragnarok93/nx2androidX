"""Run private raster geometry and pass selection without a title profile."""
from pathlib import Path
import subprocess
import tempfile
import unittest

NVN = Path(__file__).resolve().parents[1]/'nxnative/dm/gfx/nvn'


class SceneWork(unittest.TestCase):
    def test_scene_budget_and_extents(self):
        code = r"""
#include <assert.h>
#include "gfx_vk_resolution_work.h"
#include "gfx_vk_resolution_extent.h"
int main(void) {
    const unsigned sizes[][2]={{1280,720},{1920,1080},{1152,648},{1366,768},
        {1384,780},{854,480},{1280,719},{540,304},{1232,690},{1808,1016},
        {720,1280},{320,180},{721,721},{640,480},{1024,576},{1920,800}};
    for (unsigned i=0;i<sizeof sizes/sizeof *sizes;i++) {
        const unsigned w=sizes[i][0],h=sizes[i][1];
        unsigned last=0;
        for (unsigned pct=75;pct<=200;pct+=5) {
            nx_rs_raster r;
            if (pct==100) {
                assert(!nx_rs_scene_extent(&r,w,h,pct,4096,4096));
                assert(nx_rs_raster_init(&r,w,h,w,h));
            } else assert(nx_rs_scene_extent(&r,w,h,pct,4096,4096));
            nx_rs_viewport v={0,(float)h,(float)w,-(float)h};
            nx_rs_scale_viewport(&r,&v);
            assert(v.w==r.pw && v.y==r.ph && v.h==-(float)r.ph);
            nx_rs_raster_rect sc;
            assert(nx_rs_clip_scissor(&r,0,0,w,h,1,&sc));
            assert(!sc.x && !sc.y && sc.w==r.pw && sc.h==r.ph);
            assert(r.pw==(w*pct+50)/100 && r.ph==(h*pct+50)/100);
            assert(sc.w*sc.h>last);
            last=sc.w*sc.h;
        }
    }
    nx_rs_raster r;
    assert(!nx_rs_scene_extent(&r,1920,1080,200,2048,2048));
    assert(!nx_rs_scene_extent(&r,0,720,75,4096,4096));
    assert(!nx_rs_scene_extent(&r,1920,1080,99,4096,4096));
    // No private rounding in the shared compute/texture ABI.
    assert(!nx_rs_choose_extent(&r,1366,768,75,4096,4096));
    nx_rs_work w={0};
    for (unsigned frame=1;frame<=4;frame++) {
        nx_rs_work_frame(&w,frame);
        assert(nx_rs_work_admit(&w,1,75,4));
        nx_rs_work_end(&w,998,1);
        nx_rs_work_frame(&w,frame); // submission in the same frame
        assert(nx_rs_work_admit(&w,2,75,5)==(frame==1 || frame==4));
        nx_rs_work_end(&w,frame==3?270:1,frame==1 || frame==4);
        assert(nx_rs_work_admit(&w,3,75,0));
        nx_rs_work_end(&w,1,1);
        assert(nx_rs_work_admit(&w,4,125,5));
        nx_rs_work_end(&w,1,1);
    }
    // Never suppress the only scene because its pass has a low draw count.
    for (int frame=6;frame<10;frame++) {
        nx_rs_work_frame(&w,frame);
        assert(nx_rs_work_admit(&w,1,75,3));
        nx_rs_work_end(&w,4096,0); // unsupported pass
        assert(nx_rs_work_admit(&w,2,75,3));
        nx_rs_work_end(&w,1,1);
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'work'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-I',NVN,
                            '-x','c','-','-o',exe],input=code,text=True,check=True)
            subprocess.run([exe],check=True)
