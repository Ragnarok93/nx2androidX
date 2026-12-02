"""A newly created slab reserves its requester's slot before publication."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class SlabReservation(unittest.TestCase):
    def test_publication_and_fence_retirement(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_core.c').read_text()
        start=source.index('static int slab_take(')
        fn=source[start:source.index('\n}',start)+2]
        fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define SLAB_POOL_MAX (256ull<<10)
static const uint32_t SLAB_PAGES[]={1,2,3,4,6,8,12,16,24,32,48,64};
enum {SLAB_NCLS=12, SLAB_SLOTS=512};
typedef struct slab_t {struct slab_t *next;uint64_t allocation_bytes;uint32_t nslot,nfree;uint64_t bits[8],fence[512];} slab_t;
static slab_t storage[8],*g_slab[SLAB_NCLS];static uint64_t g_slab_bytes,g_slab_used,done;
static int g_slab_mu,locked,enabled=1,fail_new,steal,allocs;
static slab_t *published;
static int slab_on(void){return enabled;}
static uint64_t vk_fence_done(void){return done;}
static slab_t *slab_new(int c){assert(!locked);if(fail_new)return NULL;assert(allocs<8);slab_t *s=&storage[allocs++];*s=(slab_t){.allocation_bytes=SLAB_PAGES[c]*4096ull*2,.nslot=2,.nfree=2,.bits={3}};return s;}
static void pthread_mutex_lock(int *m){(void)m;assert(!locked);locked=1;}
static void pthread_mutex_unlock(int *m){(void)m;assert(locked);locked=0;
    // Simulate competing callers taking every unreserved slot immediately.
    if(steal&&g_slab[0]&&g_slab[0]!=published){published=g_slab[0];g_slab_used+=published->nfree;published->nfree=0;published->bits[0]=0;}
}
'''
        cases=r'''
int main(void){slab_t *s=NULL;uint32_t slot=99;
    steal=1;assert(slab_take(4096,&s,&slot));assert(s==&storage[0]&&slot==0&&allocs==1&&g_slab_used==2&&g_slab_bytes==8192&&!s->nfree);
    steal=0;s->nfree=1;s->bits[0]=2;s->fence[1]=9;done=8;
    assert(slab_take(4096,&s,&slot));assert(s==&storage[1]&&slot==0&&allocs==2&&g_slab_used==3);
    assert(slab_take(4096,&s,&slot));assert(s==&storage[1]&&slot==1&&allocs==2);
    done=9;assert(slab_take(4096,&s,&slot));assert(s==&storage[0]&&slot==1&&allocs==2);
    fail_new=1;assert(!slab_take(4096,&s,&slot));assert(allocs==2&&!locked);
    enabled=0;assert(!slab_take(4096,&s,&slot));enabled=1;assert(!slab_take(SLAB_POOL_MAX+1,&s,&slot));
    puts("slab reservation, fence and failure tests passed");return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'case.c';p.write_text(fixture+fn+cases)
            exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
