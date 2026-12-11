"""Presentation dependency estimates must not charge GPU-retired submissions."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class PaceGPUWatermark(unittest.TestCase):
    def test_retirement_lag(self):
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_pace_policy.h"
int main(void) {
 unsigned long long cases=0, reduced=0;
 for(unsigned submits=1;submits<=32;submits++)for(unsigned pending=0;pending<=submits+1;pending++)
 for(unsigned remaining=0;remaining<=submits+2;remaining++)for(unsigned flags=0;flags<8;flags++)for(unsigned known=0;known<2;known++){
  uint64_t refresh=10000000, serial=known?1000:0, done=1000-remaining, nominal=12000000;
  unsigned n=pending;
  if(known&&remaining&&n>remaining&&n<=submits)n=remaining;
  uint64_t tail=(!!(flags&2)+!!(flags&4))*(refresh/4);
  int need=!(flags&1)&&(!known||remaining);
  uint64_t expect=tail+(need?(n&&n<=submits?nominal*n/submits:nominal):0);
  uint64_t got=vk_pace_dependency_ns(refresh,done,serial,pending,submits,nominal,flags&1,flags&2,flags&4);
  assert(got==expect);
  if(need&&n<pending)reduced++;
  cases++;
 }
 assert(vk_pace_dependency_ns(10000000,UINT64_MAX-1,UINT64_MAX,32,32,12000000,0,0,0)==375000);
 assert(vk_pace_dependency_ns(0,0,0,0,0,0,0,0,0)==8333333);
 printf("%llu dependency combinations PASS; %llu overestimates reduced\n",cases,reduced);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
