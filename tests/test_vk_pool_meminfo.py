"""Memory pressure must not confuse a valid zero with an incomplete sample."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]

class PoolMeminfo(unittest.TestCase):
    def test_meminfo_and_recovery(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_pool_pressure.h"
int main(void) {
    vk_pool_meminfo s={0};
    vk_pool_meminfo_line(&s,"MemTotal:       8388608 kB\n");
    assert(!vk_pool_meminfo_valid(&s));
    vk_pool_meminfo_line(&s,"MemFree:        10 kB\n");
    vk_pool_meminfo_line(&s,"MemAvailable:   0 kB\n");
    assert(vk_pool_meminfo_valid(&s)&&s.available==0);
    vk_pool_recovery recovery={0};
    uint64_t budget=vk_pool_reuse_budget_update(&recovery,384ull<<20,s.available,s.total);
    assert(!budget);
    const char *bad[]={"MemAvailable: -1 kB","MemAvailable: +1 kB","MemAvailable: 18446744073709551616 kB","MemAvailable: 12 MB","MemAvailable: 8388609 kB","MemAvailable: 12 kB garbage","MemAvailable: 12kB","MemAvailable: "};
    for(unsigned i=0;i<sizeof bad/sizeof bad[0];++i){
        s=(vk_pool_meminfo){0};
        vk_pool_meminfo_line(&s,"MemTotal: 8388608 kB");
        vk_pool_meminfo_line(&s,bad[i]);
        assert(!vk_pool_meminfo_valid(&s));
    }
    s=(vk_pool_meminfo){0};
    vk_pool_meminfo_line(&s,"MemAvailable: 3000000 kB");
    vk_pool_meminfo_line(&s,"MemTotal: 8388608 kB");
    assert(vk_pool_meminfo_valid(&s));
    for(unsigned i=0;i<2;++i)assert(!vk_pool_reuse_budget_update(&recovery,0,s.available,s.total));
    // A failed or incomplete read interrupts recovery evidence.
    recovery=(vk_pool_recovery){0};
    for(unsigned i=0;i<2;++i)assert(!vk_pool_reuse_budget_update(&recovery,0,s.available,s.total));
    assert(vk_pool_reuse_budget_update(&recovery,0,s.available,s.total)==(384ull<<20));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_stream_rejects_late_duplicates_and_partial_lines(self):
        code=r'''
#include <assert.h>
#include "gfx_vk_pool_pressure.h"
static int check(const char *input){FILE *f=tmpfile();assert(f);fputs(input,f);rewind(f);vk_pool_meminfo m;int ok=vk_pool_meminfo_read(f,&m);fclose(f);return ok;}
int main(void){unsigned n=0;
const char *keys[]={"MemTotal: 8192 kB\n","MemAvailable: 0 kB\n"};
char buf[2048];
for(int order=0;order<2;order++)for(int duplicate=-1;duplicate<2;duplicate++)for(int pos=0;pos<3;pos++){
 buf[0]=0;for(int i=0;i<3;i++){if(i==pos&&duplicate>=0)strcat(buf,keys[duplicate]);if(i<2)strcat(buf,keys[(i+order)%2]);}assert(check(buf)==(duplicate<0));n++;
}
for(unsigned padding=0;padding<400;padding++){
 snprintf(buf,sizeof buf,"MemTotal: 8192 kB\nMemAvailable: 0 kB%*s%s\n",(int)padding,"","garbage");assert(!check(buf));n++;
 snprintf(buf,sizeof buf,"MemTotal: 8192 kB\nMemAvailable: 0 kB%*s\n",(int)padding,"");assert(check(buf)==(strlen("MemAvailable: 0 kB")+padding+1<192));n++;
}
assert(check("MemTotal: 8192 kB\nMemAvailable: 0 kB"));
assert(!check("MemTotal: 8192 kB\nMemAvailable: 0 kB\nMemAvailable: 10 kB\n"));
printf("%u stream validation cases PASS\n",n);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all','-I',str(ROOT/'nxnative/dm/android'),str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_monitor_uses_validity_not_nonzero_available(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        monitor=source.split('static void *zcf_pressure_main(void *unused)',1)[1].split('static void zcf_pressure_start',1)[0]
        self.assertIn('if (!trim || !valid) { recovery=(vk_pool_recovery){0}; if (trim) slab_pressure_trim(0); continue; }',monitor)
        self.assertIn('atomic_store_explicit(&g_bc_low_ns,0,memory_order_release)',monitor)
        self.assertIn('if (trim) slab_pressure_trim(0); continue;',monitor)
        self.assertIn('int valid=vk_pool_meminfo_read(f,&mem);',monitor)
        refresh=source.split('dm_fg_heap_snapshot vk_fg_heap_refresh(void) {',1)[1].split('static int fg_thermal_status',1)[0]
        self.assertIn('vk_pool_meminfo_read(f,&mem)',refresh)
        self.assertNotIn('sscanf(',refresh)
        self.assertNotIn('!total || !available',monitor)
