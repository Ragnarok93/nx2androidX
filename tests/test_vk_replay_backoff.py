"""Regression for repeat replay affinity transitions (upstream #656)."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ReplayBackoff(unittest.TestCase):
    def test_rapid_repin_requires_longer_continuous_low_cost(self):
        source = r'''#include <assert.h>
#include "gfx_vk_replay_need.h"
#define S 1000000000ll
#define MS 1000000ll
static int step(dm_replay_need_state *p,int t,int64_t mean){return dm_replay_need_step(p,t*S,mean);}
int main(void){
    dm_replay_need_state p={0};
    assert(step(&p,1,10*MS)==1);dm_replay_need_commit(&p,1);
    for(int t=2;t<22;t++) assert(!step(&p,t,5*MS));
    assert(step(&p,22,5*MS)==-1);dm_replay_need_commit(&p,-1);
    assert(step(&p,23,10*MS)==1); /* refused, no policy change */
    assert(step(&p,24,10*MS)==1);dm_replay_need_commit(&p,1);
    for(int t=25;t<=50;t++) assert(!step(&p,t,5*MS));
    for(int t=51;t<91;t++) assert(!step(&p,t,4*MS));
    assert(step(&p,91,4*MS)==-1);dm_replay_need_commit(&p,-1);
    assert(step(&p,92,10*MS)==1);dm_replay_need_commit(&p,1);
    for(int t=93;t<=180;t++) assert(!step(&p,t,4*MS));
    for(int t=181;t<261;t++) assert(!step(&p,t,3*MS));
    assert(step(&p,261,3*MS)==-1);dm_replay_need_commit(&p,-1);
    assert(step(&p,262,10*MS)==1);dm_replay_need_commit(&p,1);
    for(int t=263;t<300;t++) assert(!step(&p,t,2*MS));
    assert(!step(&p,400,2*MS)); /* gap is not dwell */
    for(int t=401;t<560;t++) assert(!step(&p,t,2*MS));
    assert(step(&p,560,2*MS)==-1);
    assert(step(&p,561,2*MS)==-1); /* refused unpin */
    dm_replay_need_commit(&p,-1);
    assert(!step(&p,562,0));
    assert(step(&p,563,10*MS)==1);dm_replay_need_commit(&p,1);
    assert(p.hold_ns==300*S && p.off_limit_ns==3*MS);
    for(int t=564;t<864;t++) assert(!step(&p,t,2*MS));
    assert(step(&p,864,2*MS)==-1);dm_replay_need_commit(&p,-1);
    assert(step(&p,865,10*MS)==1);dm_replay_need_commit(&p,1);
    assert(p.hold_ns==300*S && p.off_limit_ns==3*MS);
    dm_replay_need_state q={0};
    assert(step(&q,1,10*MS)==1);dm_replay_need_commit(&q,1);
    for(int t=2;t<22;t++) assert(!step(&q,t,5*MS));
    assert(step(&q,22,5*MS)==-1);dm_replay_need_commit(&q,-1);
    assert(step(&q,82,10*MS)==1);dm_replay_need_commit(&q,1);
    assert(q.hold_ns==20*S && q.off_limit_ns==6*MS);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / 'test.c'
            p.write_text(source)
            exe = p.with_suffix('')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-I', str(ROOT/'nxnative/dm/android'),
                            str(p), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)
