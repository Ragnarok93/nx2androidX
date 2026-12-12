"""Sparse changed-byte copyback preserves independent CPU writes."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class CopybackWordSkip(unittest.TestCase):
    def test_sparse_and_dense_merge(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_core.c").read_text()
        i=source.index("static uint64_t pool_merge_back(")
        helper=source[source.index("enum { POOL_BASELINE_PART"):source.index("static void pool_baseline_release(vkpool_t *p) {")]
        body=helper+source[i:source.index("\n}",i)+2]
        body=body.replace("            for (size_t i = 0; i < n; ) {","            for (size_t i = 0; i < n; ) {\n                ++scans;")
        body=body.replace("                while (i < n) {","                while (i < n) {\n                    ++dense_probes;")
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
typedef struct {uint64_t lo;uint8_t *shadow,*baseline,**baseline_parts;} vkpool_t;
static uint64_t scans,prep,dense_probes;
static int mem_diag_on(void){return 0;}
static uint64_t mem_diag_ns(void){return 0;}
static void mem_diag_note(int k,uint64_t t,uint64_t n){(void)k;(void)t;(void)n;}
static void dm_guest_write_prepare(void *p,size_t n){(void)p;(void)n;prep++;}
''' + body + r'''
static uint32_t rng=4193;static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
int main(void){uint8_t base[8193],shadow[8193],dst[8193],expected[8193],expected_base[8193];vkpool_t p={(uintptr_t)dst,shadow,base,NULL};memset(base,3,sizeof base);memcpy(shadow,base,sizeof base);memset(dst,7,sizeof dst);shadow[2048]=9;uint64_t got=pool_merge_back(&p,p.lo,p.lo+4096);printf("sparse merge loop iterations: %llu\n",(unsigned long long)scans);fflush(stdout);assert(got==1&&dst[2048]==9&&dst[2047]==7&&scans<=520&&prep==1);
memset(base,0,sizeof base);memset(shadow,0xff,sizeof shadow);memset(dst,7,sizeof dst);dense_probes=0;
assert(pool_merge_back(&p,p.lo,p.lo+4096)==4096);
printf("dense changed-run probes: %llu\n",(unsigned long long)dense_probes);
assert(dense_probes>0&&dense_probes<=520);
for(unsigned k=0;k<20000;k++){size_t off=rnd()%64,n=rnd()%(sizeof base-off+1);for(size_t i=0;i<sizeof base;i++){base[i]=rnd();shadow[i]=(rnd()%(1u<<(k%8)))?base[i]:(uint8_t)rnd();dst[i]=rnd();}memcpy(expected,dst,sizeof dst);memcpy(expected_base,base,sizeof base);uint64_t count=0;for(size_t i=off;i<off+n;i++)if(base[i]!=shadow[i]){expected[i]=expected_base[i]=shadow[i];count++;}assert(pool_merge_back(&p,p.lo+off,p.lo+off+n)==count);assert(!memcmp(expected,dst,sizeof dst)&&!memcmp(expected_base,base,sizeof base));}puts("20000 randomized merge cases: byte-exact output and independent CPU bytes preserved");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=20)
