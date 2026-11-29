"""Prospective reconstruction budget uses a complete recent replay/FG join."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
class ReconHeadroom(unittest.TestCase):
    def test_same_source_fg_join_and_bounded_allowance(self):
        android=ROOT/'nxnative/dm/android'
        code=r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#ifdef RECON_HEADROOM
#include "gfx_vk_recon_headroom.h"
static uint64_t replay_ticket;
static double replay_cost;
static double replay(uint64_t ticket){return ticket==replay_ticket?replay_cost:-1.;}
#endif
int main(void){
#ifndef RECON_HEADROOM
    fprintf(stderr,"no prospective source-matched reconstruction budget\n");return 1;
#else
    dm_recon_headroom h={0};
    dm_recon_cost_key k={{1,2,3}}, other={{1,2,4}};
    dm_recon_limit p=dm_recon_headroom_limit(&h,20,&k,16.666,3.333f,replay);
    assert(!p.ticket && fabs(p.ms-3.333)<.001);
    // A completed real source with FG disabled can use its replay headroom.
    dm_recon_headroom_begin(&h,19,&k,0,0,0,0,0,0);
    replay_ticket=19;replay_cost=7.;
    p=dm_recon_headroom_limit(&h,20,&k,16.666,3.333f,replay);
    assert(p.ticket==19 && fabs(p.ms-6.6664)<.001);
    // A submitted FG batch is unknown until its exact serial and metadata retire.
    dm_recon_headroom_begin(&h,20,&k,1,55,50,1920,1080,1);
    replay_ticket=20;
    p=dm_recon_headroom_limit(&h,21,&k,16.666,3.333f,replay);assert(!p.ticket);
    assert(!dm_recon_headroom_complete(&h,54,50,1920,1080,1,4.));
    assert(!dm_recon_headroom_complete(&h,55,55,1920,1080,1,4.));
    assert(!dm_recon_headroom_complete(&h,55,50,1280,720,1,4.));
    assert(!dm_recon_headroom_complete(&h,55,50,1920,1080,2,4.));
    assert(!dm_recon_headroom_complete(&h,55,50,1920,1080,1,NAN));
    assert(dm_recon_headroom_complete(&h,55,50,1920,1080,1,4.));
    assert(!dm_recon_headroom_complete(&h,55,50,1920,1080,1,0.));
    p=dm_recon_headroom_limit(&h,21,&k,16.666,3.333f,replay);
    assert(p.ticket==20 && fabs(p.ms-4.666)<.001 && !p.stressed);
    replay_cost=12.;p=dm_recon_headroom_limit(&h,21,&k,16.666,3.333f,replay);
    assert(p.ticket==20 && p.stressed && p.ms>0 && p.ms<.002);
    assert(!dm_recon_headroom_limit(&h,21,&other,16.666,3.333f,replay).ticket);
    assert(!dm_recon_headroom_limit(&h,29,&k,16.666,3.333f,replay).ticket);
    assert(!dm_recon_headroom_limit(&h,20,&k,16.666,3.333f,replay).ticket);
    // Missing FG timing or graph transition cannot masquerade as zero cost.
    dm_recon_headroom_begin(&h,21,&k,1,0,50,1920,1080,0);
    replay_ticket=21;replay_cost=4.;assert(!dm_recon_headroom_limit(&h,22,&k,16.666,3.333f,replay).ticket);
    dm_recon_headroom_clear(&h);assert(!dm_recon_headroom_limit(&h,22,&k,16.666,3.333f,replay).ticket);
    // A seed-only submission has real cost despite zero generated outputs.
    dm_recon_headroom_begin(&h,30,&k,1,60,50,1920,1080,0);
    replay_ticket=30;replay_cost=11.;
    assert(!dm_recon_headroom_limit(&h,31,&k,16.666,3.333f,replay).ticket);
    assert(!dm_recon_headroom_complete(&h,60,50,1920,1080,1,3.));
    assert(!dm_recon_headroom_complete(&h,60,40,1920,1080,0,3.));
    assert(dm_recon_headroom_complete(&h,60,50,1920,1080,0,3.));
    p=dm_recon_headroom_limit(&h,31,&k,16.666,3.333f,replay);
    assert(p.ticket==30 && fabs(p.ms-1.666)<.001);
    assert(!dm_recon_headroom_limit(&h,31,&other,16.666,3.333f,replay).ticket);
    // An enabled but suppressed graph has known zero execution.
    dm_recon_headroom_begin(&h,31,&k,0,0,50,1920,1080,0);
    replay_ticket=31;
    p=dm_recon_headroom_limit(&h,32,&k,16.666,3.333f,replay);
    assert(p.ticket==31 && fabs(p.ms-4.666)<.001);
    // Missing submission identity and contradictory records stay unknown.
    dm_recon_headroom_begin(&h,32,&k,1,0,50,1920,1080,0);
    replay_ticket=32;
    assert(!dm_recon_headroom_limit(&h,33,&k,16.666,3.333f,replay).ticket);
    dm_recon_headroom_begin(&h,33,&k,0,77,50,1920,1080,0);
    assert(!dm_recon_headroom_complete(&h,77,50,1920,1080,0,1.));
    dm_recon_headroom_begin(&h,34,&k,0,0,50,1920,1080,1);
    replay_ticket=34;
    assert(!dm_recon_headroom_limit(&h,35,&k,16.666,3.333f,replay).ticket);
#endif
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(code);exe=p.with_suffix('')
            cmd=['cc','-std=c11','-Wall','-Wextra','-Werror','-I',str(android),str(p),'-lm','-o',str(exe)]
            if (android/'gfx_vk_recon_headroom.h').exists():cmd.append('-DRECON_HEADROOM')
            subprocess.run(cmd,check=True)
            r=subprocess.run([str(exe)],capture_output=True,text=True,timeout=5)
            self.assertEqual(r.returncode,0,r.stdout+r.stderr)
