"""A failed CPU visibility wait may not resume an unready submission."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class CpuWriterFailure(unittest.TestCase):
    def test_wait_failure_latches_and_does_not_resume(self):
        src=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        a=src.index('static int cpu_wait_writer(')
        helper=src[a:src.index('\n}',a)+2]
        code=r'''
#include <assert.h>
#include <stdint.h>
#define VK_ERROR_UNKNOWN -13
static uint64_t g_fence=3;
static int ready,failed,waits,cuts,resumes;
static int mtl_wait_guest(uint64_t f,uint64_t t){assert(f<=g_fence&&t==UINT64_MAX);waits++;return ready;}
static uint64_t mtl_sub_commit(void){cuts++;return ++g_fence;}
static void vk_sub_resume(void){resumes++;}
void replay_fail(const char *s,int r){assert(s&&r==VK_ERROR_UNKNOWN);failed++;}
'''+helper+r'''
int main(void){
    assert(!cpu_wait_writer(3)&&waits==1&&failed==1&&!cuts&&!resumes);
    assert(!cpu_wait_writer(4)&&waits==2&&failed==2&&cuts==1&&!resumes);
    ready=1;
    assert(cpu_wait_writer(4)&&waits==3&&failed==2&&cuts==1&&!resumes);
    assert(cpu_wait_writer(5)&&waits==4&&failed==2&&cuts==2&&resumes==1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
        a=src.index('void vk_cpu_ready(uint64_t a, uint64_t n) {')
        b=src.index('// what a GPU read',a)
        body=src[a:b]
        self.assertEqual(body.count('cpu_wait_writer('),3)
        self.assertNotIn('mtl_wait_guest(',body)
        self.assertNotIn('vk_sub_resume(',body)
        self.assertIn('if (!cpu_wait_writer(g_infl_racy_fence)) return;',body)
