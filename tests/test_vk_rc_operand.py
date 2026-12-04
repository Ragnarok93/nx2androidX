"""Conditional operands must not read GPU writes that have not completed."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class RenderCondition(unittest.TestCase):
    def test_known_operand(self):
        core = (ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a = src.index('static int rc_value(')
        fn = src[a:src.index('\n}',a)+2]
        helper = ''
        if 'int vk_rc_operand(' in core:
            a = core.index('int vk_rc_operand(')
            helper = core[a:core.index('\n}',a)+2]+'\n'
        fixture = r'''#include <stdint.h>
#include <string.h>
#include <assert.h>
static uint64_t words[4]={42,0,7,0};
static uint64_t completed;
static int pending,readable=1,g_nubd,g_ninfl;
static struct {uint64_t lo,hi;const uint8_t *p;} g_ubd[3];
static struct {uint64_t lo,hi,fence;} g_infl[3];
static int vk_gpu_pending(uint64_t a,uint64_t n){(void)a;(void)n;return pending;}
static uint64_t vk_fence_done(void){return completed;}
static int nvn_host_readable(uint64_t a,uint64_t n){(void)a;(void)n;return readable;}
static int rc_occ_has(uint64_t a){(void)a;return 0;}
static int g_rc_npend;
static struct {uint64_t addr;int kind;} g_rc_pend[4];
'''
        cases = r'''
int main(void){
    uint64_t a=(uintptr_t)words,v=0,update=99,tail=123;
    assert(rc_value(a,&v)&&v==42);
    pending=1;assert(!rc_value(a,&v));pending=0;
    g_ninfl=1;g_infl[0].lo=a;g_infl[0].hi=a+8;g_infl[0].fence=3;
    assert(!rc_value(a,&v));completed=3;assert(rc_value(a,&v)&&v==42);
    g_nubd=1;g_ubd[0].lo=a;g_ubd[0].hi=a+8;g_ubd[0].p=(uint8_t*)&update;
    pending=1;assert(rc_value(a,&v)&&v==99);
    g_ubd[0].hi=a+4;assert(!rc_value(a,&v));pending=0;
    assert(rc_value(a,&v)&&v==99);
    g_nubd=2;g_ubd[1].lo=a;g_ubd[1].hi=a+8;g_ubd[1].p=(uint8_t*)&tail;
    assert(rc_value(a,&v)&&v==123);
    g_nubd=0;readable=0;assert(!rc_value(a,&v));readable=1;
    g_rc_npend=1;g_rc_pend[0].addr=a;g_rc_pend[0].kind=1;assert(rc_value(a,&v)&&v==0);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+helper+fn+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-variable','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_retired_landed_updates_not_scanned(self):
        core=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        a=core.index('int vk_rc_operand(uint64_t a, uint64_t *v) {')
        fn=core[a:core.index('\n}',a)+2]
        fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static uint64_t words[4]={42,0,7,0},completed;
static int pending,readable=1,g_nubd,g_ninfl;
static unsigned probes;
static struct {uint64_t lo,hi;const uint8_t *p;} g_ubd[3];
typedef struct {uint64_t lo,hi,fence;} entry;
static entry infl[4096];
static entry *counted(void){++probes;return infl;}
#define g_infl counted()
static int vk_gpu_pending(uint64_t a,uint64_t n){(void)a;(void)n;return pending;}
static uint64_t vk_fence_done(void){return completed;}
static int nvn_host_readable(uint64_t a,uint64_t n){(void)a;(void)n;return readable;}
'''
        cases=r'''
#undef g_infl
int main(void){
 uint64_t a=(uintptr_t)words,v=0,update=99;
 g_ninfl=4096;for(int i=0;i<g_ninfl;i++)infl[i]=(entry){a,a+8,(uint64_t)i/4+1};
 completed=1024;probes=0;assert(vk_rc_operand(a,&v)&&v==42);printf("all retired: %u accesses\n",probes);fflush(stdout);assert(probes<=1);
 completed=1023;for(int i=4092;i<4096;i++)infl[i]=(entry){a+8,a+16,1024};
 probes=0;assert(vk_rc_operand(a,&v)&&v==42);printf("4 pending: %u accesses\n",probes);assert(probes<=13);
 infl[4092].lo=a;infl[4092].hi=a+8;assert(!vk_rc_operand(a,&v));
 g_nubd=1;g_ubd[0].lo=a;g_ubd[0].hi=a+8;g_ubd[0].p=(uint8_t*)&update;
 pending=1;probes=0;assert(vk_rc_operand(a,&v)&&v==99&&!probes);
 g_ubd[0].hi=a+4;assert(!vk_rc_operand(a,&v));pending=0;assert(!vk_rc_operand(a,&v));
 completed=1024;assert(vk_rc_operand(a,&v)&&v==99);
 readable=0;assert(!vk_rc_operand(a,&v));
 puts("conditional operand retirement and conservative admission PASS");return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+fn+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
