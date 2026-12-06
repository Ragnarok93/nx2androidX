"""ADPF thread scan selects the highest measured utilization without repeated searches."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ANDROID = ROOT / "nxnative/dm/android"

class AdpfThreads(unittest.TestCase):
    def test_selection(self):
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "gfx_vk_adpf_threads.h"
int main(void) {
    dm_adpf_task prev[]={{4,100},{1,20},{3,0},{2,50},{8,50},{9,100},{10,100},{11,100},{12,100}};
    dm_adpf_task cur[]={{8,70},{4,140},{1,100},{3,50},{2,90},{9,99},{99,99999},{10,135},{11,130},{12,128}};
    int32_t pick[6];
    int n=dm_adpf_pick_tasks(prev,9,cur,10,1,15,pick);
    assert(n==6 && pick[0]==1 && pick[1]==3 && pick[2]==2 && pick[3]==4 && pick[4]==10 && pick[5]==11);
    dm_adpf_task bigprev[512],bigcur[512];
    for(int i=0;i<512;i++){bigprev[i]=(dm_adpf_task){i+1,0};bigcur[511-i]=(dm_adpf_task){i+1,i+1};}
    n=dm_adpf_pick_tasks(bigprev,512,bigcur,512,1,15,pick);
    assert(n==6&&pick[1]==512&&pick[5]==508);
    assert(dm_adpf_pick_tasks(NULL,0,bigcur,512,1,15,pick)==1);
    puts("ADPF selection: zero baseline, sorted ties, reset, new TID, top five and 512-thread workload PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/"case.c";p.write_text(code)
            exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror",
                            "-fsanitize=undefined","-fno-sanitize-recover=all",
                            "-I",str(ANDROID),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_production_scan(self):
        source=(ANDROID/"perf_android.c").read_text()
        scan=source.split("static void hint_threads_scan(int32_t self) {",1)[1].split("\n}",1)[0]
        self.assertIn("tid > 0 && task_ticks(tid, &ticks)",scan)
        self.assertIn("dm_adpf_pick_tasks(prev, np, cur, nc, self, need, pick)",scan)
        self.assertLess(scan.index("if (!nc) return;"),scan.index("last = now;"))
        self.assertIn("0.15 * secs",scan)
