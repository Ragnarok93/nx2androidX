"""Use one fresh low-pressure observation and one strict meminfo parser."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class PressureSampleValidity(unittest.TestCase):
    def test_pressure_stamp_and_worker_refresh(self):
        code=r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_bc_pressure.h"
#include "gfx_vk_pool_pressure.h"
static uint64_t refresh(FILE *f){
    vk_pool_meminfo mem={0};
    if (vk_pool_meminfo_read(f,&mem) && mem.available<=UINT64_MAX/1024)
        return mem.available*1024;
    return 0;
}
int main(void){
 const uint64_t values[]={0,1,NX_BC_PRESSURE_KB-1,NX_BC_PRESSURE_KB,NX_BC_PRESSURE_KB+1,UINT64_MAX};
 const uint64_t stamps[]={0,1,12345678,UINT64_MAX-NX_BC_SAMPLE_MAX_NS,UINT64_MAX};
 unsigned checks=0;
 for(unsigned v=0;v<sizeof values/sizeof values[0];v++)for(unsigned s=0;s<sizeof stamps/sizeof stamps[0];s++)for(unsigned d=0;d<6;d++)for(unsigned valid=0;valid<2;valid++){
  uint64_t kb=values[v],stamp=stamps[s];
  const uint64_t ages[]={0,1,NX_BC_SAMPLE_MAX_NS-1,NX_BC_SAMPLE_MAX_NS,NX_BC_SAMPLE_MAX_NS+1,UINT64_MAX};
  uint64_t now=stamp+ages[d];
  int expected=valid&&stamp&&kb<NX_BC_PRESSURE_KB&&now>=stamp&&now-stamp<=NX_BC_SAMPLE_MAX_NS;
  uint64_t low_stamp=nx_bc_pressure_stamp(kb,valid,stamp);
  int pressure=nx_bc_pressure_fresh(low_stamp,now);
  assert(nx_bc_pressure_low(kb,valid?stamp:0,now)==expected);
  assert(pressure==expected);checks++;
  assert(nx_vk_scratch_trim(32ull<<20,0,0,8ull<<20,pressure,0)==expected);
  assert(!nx_vk_scratch_trim(32ull<<20,1,0,8ull<<20,pressure,0));
 }
 printf("%u pressure validity, age, and native scratch cases PASS\n",checks);
 const char *records[]={"MemAvailable: 100 kB\n","MemAvailable: 0 kB\n","MemAvailable: +100 kB\n","MemAvailable: -1 kB\n","MemAvailable: 100 MB\n","MemAvailable: 100kB\n","MemAvailable: 100 kB garbage\n","MemAvailable: 18446744073709551616 kB\n","MemAvailable: 8193 kB\n","MemAvailable: 100 kB\nMemAvailable: 120 kB\n","MemFree: 100 kB\n"};
 checks=0;
 for(unsigned i=0;i<sizeof records/sizeof records[0];i++)for(unsigned total=0;total<3;total++){
   FILE *f=tmpfile();assert(f);
   fputs(records[i],f);if(total==1)fputs("MemTotal: 8192 kB\n",f);else if(total==2)fputs("MemTotal: 0 kB\n",f);rewind(f);
   assert(refresh(f)==(i==0&&total==1?102400u:0u));fclose(f);checks++;
 }
 FILE *f=tmpfile();assert(f);fputs("MemTotal: 8192 kB\nMemAvailable: 0 kB\n",f);rewind(f);
 vk_pool_meminfo mem={0};assert(vk_pool_meminfo_read(f,&mem)&&mem.available==0);
 fclose(f);printf("%u worker memory-refresh cases PASS\n",checks);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(A),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
