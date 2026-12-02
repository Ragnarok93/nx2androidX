"""Quiet gameplay retains operational clocks and separates prior capture files."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
ANDROID=ROOT/'nxnative/dm/android'

class QuietDiagnostics(unittest.TestCase):
    def test_hot_path_capture_gates(self):
        src=(ANDROID/'gfx_vk_exec.c').read_text()
        for name in ('tb0','tb1','tb2','t0','t1d'):
            self.assertIn('uint64_t '+name+' = diag_timing ? tick() : 0;',src)
        self.assertIn('if (diag_timing) g_ns_set_new += tick() - tb2;',src)
        self.assertIn('uint64_t tdesc = diag_timing ? tick() - t1d : 0;',src)
        self.assertIn('if (diag_timing) g_vkst.ns_pipe += tick() - t0 - tdesc;',src)
        self.assertIn('g_vkst.ns_exec+=tnow()-t0;',src)
        present=(ANDROID/'gfx_vk_present.c').read_text()
        self.assertIn('if (report_window) VKLOG("replay per frame',present)
        self.assertIn('if(vk_pass_dump_user_active())\n        VKLOG("[perf] REPLAY_CPU',present)
        front=(ANDROID/'front_android.c').read_text()
        self.assertLess(front.index('vk_diag_rotate_session(g_root)'),front.index('dm_crash_trace_start(g_root)'))

    def test_previous_capture_files_not_current(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_diag_session_files.h"
int main(int argc,char **argv) {
    assert(argc==2);
    assert(!vk_diag_rotate_session(argv[1]));
    assert(!vk_diag_rotate_session(argv[1]));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            prior=['capture_meta.txt','scaling_frames.tsv','capture_timeline.tsv',
                   'pass_00.raw','pass_95.ppm.f32','surface_samples.raw',
                   'diagnostic-capture-0/complete']
            retained=['log.txt','log.prev.txt','crash_trace.bin','env.txt',
                      'temporal-shaders.json','saves.dat','pass_96.raw']
            for name in prior+retained:
                p=root/name
                p.parent.mkdir(parents=True,exist_ok=True)
                p.write_text(name)
            c=root/'test.c'; c.write_text(code)
            exe=root/'test'
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',
                            '-I',str(ANDROID),str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe),str(root)],check=True,timeout=10)
            for name in prior:
                self.assertFalse((root/name).exists(),name)
                self.assertEqual((root/(name+'.prev')).read_text(),name)
            for name in retained:
                self.assertEqual((root/name).read_text(),name)
