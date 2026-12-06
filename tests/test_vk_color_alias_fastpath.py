"""Color write-mask transitions skip irrelevant alias maps, preserving every pass split."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]

class ColorAliasFastPath(unittest.TestCase):
    def test_mask_transition_equivalence(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        start=source.index("static void color_alias_map(")
        end=source.index("\n}",source.index("static void bind_chmask(",start))+2
        code=r'''
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
typedef uintptr_t VkImageView;
static struct {int pass_open,ncol;struct {uint32_t mask;} chmask;} S;
static VkImageView P_alias_views[8];static uint8_t P_alias[8];
static unsigned P_alias_slots,checks,ends;
static void vk_end_pass(void){++ends;S.pass_open=0;}
static int checkmap(const void *a,const void *b,size_t n){++checks;return memcmp(a,b,n);}
#define memcmp checkmap
''' + source[start:end] + r'''
#undef memcmp
static void setup(unsigned n,uint32_t mask){S.ncol=n;S.pass_open=1;S.chmask.mask=mask;color_alias_map(n,P_alias_views,mask,P_alias);P_alias_slots=color_alias_slots(n,P_alias_views);}
int main(void){
 for(int i=0;i<8;i++)P_alias_views[i]=i+1;
 setup(8,0);for(unsigned i=0;i<10000;i++)bind_chmask(i&1?0x12345678u:0xabcdef01u);
 printf("distinct-view remaps=%u\n",checks);assert(!checks&&!ends);
 P_alias_views[4]=P_alias_views[3];setup(8,0x0000f000u);
 bind_chmask(0x0000a000u);bind_chmask(0xf000a00fu);assert(!checks&&!ends);
 bind_chmask(0x000f0000u);assert(checks==1&&ends==1);
 uint32_t rng=7;
 for(int t=0;t<100000;t++){
    rng=rng*1664525u+1013904223u;unsigned n=rng%9;
    for(int i=0;i<8;i++){rng=rng*1664525u+1013904223u;P_alias_views[i]=(rng>>24)%5;}
    rng=rng*1664525u+1013904223u;setup(n,rng);
    rng=rng*1664525u+1013904223u;uint8_t map[8];color_alias_map(n,P_alias_views,rng,map);
    int split=memcmp(map,P_alias,8)!=0;unsigned before=ends;bind_chmask(rng);
    assert(ends==before+split&&S.pass_open==!split&&S.chmask.mask==rng);
 }
 puts("100000 mask transition equivalence checks PASS");
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=undefined","-fno-sanitize-recover=all",str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
    def test_pass_setup_refreshes_alias_slots(self):
        source=(ROOT/"nxnative/dm/android/gfx_vk_exec.c").read_text()
        setup=source.split("static int begin_pass(void) {",1)[1].split("\n}",1)[0]
        self.assertLess(setup.index("P_alias_views[i]=ca[i].imageView"),setup.index("P_alias_slots=color_alias_slots"))
        self.assertLess(setup.index("P_alias_slots=color_alias_slots"),setup.index("S.pass_open = 2"))
