"""Pool insertion/removal and submission shadow check must agree without scanning."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

class ShadowPoolPresence(unittest.TestCase):
    def test_pool_mutations_and_constant_time_submission_check(self):
        source = (ROOT / 'nxnative/dm/android/gfx_vk_core.c').read_text()
        def segment(a,b):
            i=source.index(a)
            return source[i:source.index(b,i)]
        decl=source.split('static vkpool_t g_pool[MAXPOOL]; static int g_npool;',1)[1].split('\n',1)[0]
        add=segment('    g_pool[g_npool] = q;', '    int np = g_npool;')
        drop=segment('        vkpool_t p = g_pool[i];', '        vkpool_t span = p;')
        # Instrument only the old full-table traversal. The real production
        # statements for registration, removal and presence are compiled.
        check=segment('    pthread_rwlock_rdlock(&g_pool_mu); int shadow =', '    s->copied_pools = shadow;')
        check=check.replace('shadow |= g_pool[i].shadow != NULL', 'shadow |= (visits++, g_pool[i].shadow != NULL)')
        span=segment('static uint16_t g_pool_shadow[MAXPOOL];', '// The index kept in order')
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#define MAXPOOL 8192
typedef struct {void *shadow; uint64_t serial,lo,hi;} vkpool_t;
static vkpool_t g_pool[MAXPOOL]; static int g_npool;
'''+decl+r'''
static uint32_t g_pool_gen;
static pthread_rwlock_t g_pool_mu=PTHREAD_RWLOCK_INITIALIZER;
static unsigned visits;
static void pool_ord_insert(int k){(void)k;}
static void pool_ord_remove(int k){(void)k;}
'''+span+r'''
static void add(vkpool_t q){pthread_rwlock_wrlock(&g_pool_mu);
 q.lo=q.serial*4096; q.hi=q.lo+4096;
'''+add+r'''
 pthread_rwlock_unlock(&g_pool_mu);}
static void drop(int i){pthread_rwlock_wrlock(&g_pool_mu);
'''+drop+r'''
 (void)p;pthread_rwlock_unlock(&g_pool_mu);}
static int has_shadow(void){
'''+check+r'''
 return shadow;}
int main(void){
 for(unsigned i=0;i<4096;i++)add((vkpool_t){.serial=i+1});
 for(unsigned i=0;i<100;i++)assert(!has_shadow());
 printf("pool slots inspected=%u\n",visits);fflush(stdout);
 if(visits)return 6;
 add((vkpool_t){.shadow=(void*)1,.serial=4097});assert(has_shadow());
 drop(0);assert(has_shadow()&&g_pool[0].serial==4097);
 add((vkpool_t){.shadow=(void*)2,.serial=4098});assert(has_shadow());
 drop(0);assert(has_shadow()&&g_pool[0].serial==4098);
 drop(0);assert(!has_shadow());
 // Empty table, re-registration and repeated swap-removal.
 while(g_npool)drop(g_npool/2);
 for(unsigned i=0;i<512;i++)add((vkpool_t){.shadow=i%3?(void*)1:NULL,.serial=i+1});
 while(g_npool){
    unsigned j=0;
    for(int i=0;i<g_npool;i++)if(g_pool[i].shadow)assert(j<g_nshadow_pool&&g_pool_shadow[j++]==i);
    assert(j==g_nshadow_pool);
    drop((g_npool*7/11+13)%g_npool);
 }
 assert(!has_shadow());add((vkpool_t){.shadow=(void*)3,.serial=4099});assert(has_shadow());drop(0);assert(!has_shadow());
 puts("shadow presence, insertion, last-entry swap, and removal PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            c=Path(d)/'case.c';c.write_text(code);exe=c.with_suffix('')
            subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all',str(c),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
