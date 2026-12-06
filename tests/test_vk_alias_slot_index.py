"""Alias flush skips unrelated hash slots without changing original visit order."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]

class AliasSlotIndex(unittest.TestCase):
    def test_stable_order_and_mutations(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_tex.c").read_text()
        start=source.index("// Replay alias reconciliation must retain hash-slot order")
        body=source[start:source.index("\n}",source.index("static void alias_slots_prepare(",start))+2]
        flush=source.split("void vk_tex_bc_alias_flush(VkCommandBuffer cb) {",1)[1].split("\n}",1)[0]
        self.assertIn("alias_slots_prepare();",flush)
        self.assertIn("uint32_t i=g_alias_slots.full?k:g_alias_slots.slots[k];",flush)
        self.assertLess(flush.index("pthread_mutex_lock(&g_img_mu)"),flush.index("alias_slots_prepare()"))
        for signature in ("static void alias_link(vkimg_t *im) {","static void alias_unlink(vkimg_t *im) {"):
            self.assertIn("g_alias_slots.valid=0;",source.split(signature,1)[1].split("\n}",1)[0])
        self.assertIn("if (added || next_map.cap) g_alias_slots.valid=0;",source)
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
typedef struct {int novl;unsigned seq;} vkimg_t;
static vkimg_t *vals[16384];
static struct {uint32_t cap;vkimg_t **vals;} g_by_key={16384,vals};
''' + body + r'''
static vkimg_t imgs[1024];
static uint32_t rng=5;static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
static unsigned check(void){
 unsigned ref=0;
 alias_slots_prepare();unsigned visits=g_alias_slots.full?g_by_key.cap:g_alias_slots.n;
 for(unsigned k=0;k<visits;k++){
  unsigned i=g_alias_slots.full?k:g_alias_slots.slots[k];
  vkimg_t *im=vals[i];if(!im||!im->novl)continue;
  while(ref<g_by_key.cap&&(!vals[ref]||!vals[ref]->novl))ref++;
  assert(ref==i);ref++;
 }
 while(ref<g_by_key.cap&&(!vals[ref]||!vals[ref]->novl))ref++;
 assert(ref==g_by_key.cap);return visits;
}
int main(void){
 for(unsigned i=0;i<1024;i++){vals[i*13]=&imgs[i];imgs[i].novl=i%128==0;}
 unsigned first=check();printf("stable map visits: %u\n",first);assert(first==8);
 for(unsigned i=0;i<10000;i++)assert(check()==8);
 for(unsigned i=0;i<10000;i++){
  unsigned k=rnd()%1024,slot=k*13;g_alias_slots.valid=0;
  if(rnd()&1){vals[slot]=&imgs[k];imgs[k].novl=rnd()%4==0;}else vals[slot]=NULL;
  check();
 }
 memset(vals,0,sizeof vals);for(unsigned i=0;i<300;i++){vals[i]=&imgs[i];imgs[i].novl=1;}g_alias_slots.valid=0;assert(check()==16384&&g_alias_slots.full);
 for(unsigned i=0;i<44;i++)vals[i]=NULL;
 g_alias_slots.valid=0;assert(check()==256&&!g_alias_slots.full);
 memset(vals,0,sizeof vals);g_alias_slots.valid=0;assert(!check());
 puts("10000 stable flushes, 10000 mutations, overflow and empty cases PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=20)
