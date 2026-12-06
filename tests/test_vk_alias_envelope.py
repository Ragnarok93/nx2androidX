"""Conservative texture pool envelopes may reject only provably disjoint inserts."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class AliasEnvelope(unittest.TestCase):
    def test_pool_envelopes(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_tex.c").read_text()
        start=source.index("// Conservative per-pool envelopes.")
        body=source[start:source.index("static void alias_link(",start)]
        link=source.split("static void alias_link(vkimg_t *im) {",1)[1].split("\n}",1)[0]
        self.assertIn("alias_envelope_add(e,o->off,o->size);",link)
        self.assertEqual(link.count("alias_envelope_add(e,im->off,im->size);"),2)
        self.assertIn("if (added) memset(g_alias_envelopes,0,sizeof g_alias_envelopes);",source)
        self.assertIn("if (alias_envelope_disjoint(alias_envelope_for(pool),pool,off,size)) return;",source)
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
typedef struct {uint64_t pool;int64_t off,size;} vkimg_t;
''' + body + r'''
static vkimg_t imgs[2048];
static unsigned live;
static unsigned long long scans;
static void insert(vkimg_t im){
    alias_envelope *e=alias_envelope_for(im.pool);
    int skip=alias_envelope_disjoint(e,im.pool,im.off,im.size);
    unsigned overlaps=0;
    for(unsigned i=0;i<live;i++){
        vkimg_t *o=&imgs[i];
        if(o->pool==im.pool && o->off>=0 && o->size>0 && im.off>=0 && im.size>0 && o->off<im.off+im.size && im.off<o->off+o->size) overlaps++;
    }
    if(skip)assert(!overlaps);
    if(!skip){
        *e=(alias_envelope){.pool=im.pool,.valid=1};
        for(unsigned i=0;i<live;i++){scans++;if(imgs[i].pool==im.pool)alias_envelope_add(e,imgs[i].off,imgs[i].size);}
    }
    alias_envelope_add(e,im.off,im.size);
    assert(live<2048);imgs[live++]=im;
}
static uint32_t r=13;static uint32_t rnd(void){r^=r<<13;r^=r>>17;r^=r<<5;return r;}
int main(void){
 for(unsigned i=0;i<1024;i++)insert((vkimg_t){1,i*64,32});
 printf("1024 monotonic inserts: %llu scanned entries\n",scans);assert(scans==0);
 assert(!alias_envelope_disjoint(alias_envelope_for(1),1,31,2));
 assert(alias_envelope_disjoint(alias_envelope_for(1),1,1024*64,1));
 for(unsigned t=0;t<100000;t++){
   if(live>1000 || (live && rnd()%4==0)){unsigned k=rnd()%live;imgs[k]=imgs[--live];}
   else if(rnd()%29==0){memset(g_alias_envelopes,0,sizeof g_alias_envelopes);imgs[live++]=(vkimg_t){1+rnd()%129,rnd()%100000,1+rnd()%256};}
   else insert((vkimg_t){1+rnd()%129,rnd()%100000,1+rnd()%256});
 }
 alias_envelope *e=alias_envelope_for(333);*e=(alias_envelope){.pool=333,.valid=1};alias_envelope_add(e,-1,10);assert(!alias_envelope_disjoint(e,333,100,1));
 *e=(alias_envelope){.pool=333,.valid=1};alias_envelope_add(e,INT64_MAX-1,4);assert(!alias_envelope_disjoint(e,333,0,1));
 assert(!alias_envelope_disjoint(e,333,INT64_MAX-1,4));
 puts("100000 insert/delete/transaction mutations and malformed ranges PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
