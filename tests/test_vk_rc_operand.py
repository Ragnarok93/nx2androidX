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
static uint64_t guest_memory_done(void){return completed;}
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
static uint64_t guest_memory_done(void){return completed;}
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


    def test_complete_deferred_operand_fast_path(self):
        core=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        a=core.index('int vk_rc_operand(uint64_t a, uint64_t *v) {')
        fn=core[a:core.index('\n}',a)+2]
        fn=fn.replace('if (!(known & (1u << j)) && a + j', 'if ((++visits,1) && !(known & (1u << j)) && a + j')
        fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static unsigned visits,pending_checks,readable_checks,fence_checks;
static int g_nubd,g_ninfl,pending,readable;
static uint64_t done;
static struct {uint64_t lo,hi; const uint8_t *p;} g_ubd[32];
static struct {uint64_t lo,hi,fence;} g_infl[32];
static uint8_t guest[128],data[32][128];
static int vk_gpu_pending(uint64_t a,uint64_t n){(void)a;(void)n;pending_checks++;return pending;}
static int nvn_host_readable(uint64_t a,uint64_t n){(void)a;(void)n;readable_checks++;return readable;}
static uint64_t guest_memory_done(void){fence_checks++;return done;}
'''
        reference=r'''
static int baseline(uint64_t a, uint64_t *v) {
    if (!a || a > UINT64_MAX - 8) return 0;
    uint8_t bytes[8]; unsigned known = 0;
    // Deferred updates are newer than landed GPU buffer writes. Take the
    // newest deferred byte, without reading pending guest memory at all.
    for (int i = g_nubd - 1; i >= 0 && known != 255; --i) {
        if (g_ubd[i].lo >= a + 8 || g_ubd[i].hi <= a) continue;
        for (unsigned j = 0; j < 8; ++j)
            if (!(known & (1u << j)) && a + j >= g_ubd[i].lo && a + j < g_ubd[i].hi) {
                bytes[j] = g_ubd[i].p[a + j - g_ubd[i].lo]; known |= 1u << j;
            }
    }
    if (known != 255) {
        // In-flight inline copies do not carry ordering relative to every
        // other GPU producer. Leave such operands unknown rather than wait.
        if (vk_gpu_pending(a, 8)) return 0;
        if (g_ninfl) {
            uint64_t done = guest_memory_done();
            // Landed writes are in nondecreasing fence order. Retired
            // entries cannot veto a read, so stop at the live suffix boundary.
            for (int i = g_ninfl - 1; i >= 0 && g_infl[i].fence > done; --i)
                if (g_infl[i].lo < a + 8 && a < g_infl[i].hi) return 0;
        }
        if (!nvn_host_readable(a, 8)) return 0;
        uint8_t base[8]; memcpy(base, (const void *)(uintptr_t)a, 8);
        for (unsigned j = 0; j < 8; ++j) if (!(known & (1u << j))) bytes[j] = base[j];
    }
    memcpy(v, bytes, 8);
    return 1;
}
'''
        cases=r'''
static uint32_t rng=41431;static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
int main(void){uint64_t a=(uintptr_t)guest+8,v=0,w=0;memset(data,37,sizeof data);g_nubd=1;g_ubd[0].lo=a-4;g_ubd[0].hi=a+12;g_ubd[0].p=data[0];pending=1;readable=0;assert(vk_rc_operand(a,&v)&&v==UINT64_C(0x2525252525252525));printf("complete deferred operand: byte-loop visits=%u\n",visits);fflush(stdout);assert(!visits&&!pending_checks&&!readable_checks&&!fence_checks);
 for(unsigned t=0;t<100000;t++){
  a=(uintptr_t)guest+rnd()%121;g_nubd=rnd()%33;g_ninfl=rnd()%33;pending=rnd()%2;readable=rnd()%2;done=rnd()%10;for(unsigned i=0;i<128;i++)guest[i]=rnd();
  for(int i=0;i<g_nubd;i++){unsigned lo=rnd()%128,n=1+rnd()%(128-lo);g_ubd[i].lo=(uintptr_t)guest+lo;g_ubd[i].hi=g_ubd[i].lo+n;g_ubd[i].p=data[i];for(unsigned j=0;j<n;j++)data[i][j]=rnd();}
  for(int i=0;i<g_ninfl;i++){unsigned lo=rnd()%128;g_infl[i].lo=(uintptr_t)guest+lo;g_infl[i].hi=g_infl[i].lo+1+rnd()%(128-lo);g_infl[i].fence=1+i/4;}
  v=w=UINT64_C(0xabcdef1234567890);pending_checks=readable_checks=fence_checks=0;int old=baseline(a,&v);unsigned p=pending_checks,r=readable_checks,f=fence_checks;pending_checks=readable_checks=fence_checks=0;int got=vk_rc_operand(a,&w);assert(old==got&&v==w&&p==pending_checks&&r==readable_checks&&f==fence_checks);
 }
 puts("100000 operand comparisons: value, admission and dependency checks PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+reference+fn+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
