"""Request pending producer closure only for a registered compatible block alias."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
class PendingBlockAliasPair(unittest.TestCase):
    def test_pending_pair(self):
        source=(ROOT/'nxnative/dm/android/gfx_vk_tex.c').read_text()
        a=source.index('int vk_tex_bc_alias_request_pair(')
        fn=source[a:source.index('\n}',a)+2]
        code=r'''
#include <stdio.h>
#include <assert.h>
#include <stddef.h>
#include <pthread.h>
#define VK_IMAGE_LAYOUT_GENERAL 1
struct vkimg {int novl,layout,match;struct vkimg *ovl[8];};typedef struct vkimg vkimg_t;
static int g_bc_alias_pending;
static pthread_mutex_t g_img_mu=PTHREAD_MUTEX_INITIALIZER;
static int bc_alias_match(vkimg_t *s,vkimg_t *d){return s!=d&&s->match&&d->match;}
'''+fn+r'''
int main(void){
 unsigned cases=0;
 for(int n=-1;n<=9;n++)for(int slot=-1;slot<8;slot++)for(int sl=0;sl<2;sl++)
 for(int dl=0;dl<2;dl++)for(int match=0;match<2;match++)for(int initial=0;initial<2;initial++){
  vkimg_t s={.layout=sl,.match=match},d={.layout=dl,.match=match,.novl=n};
  if(slot>=0)d.ovl[slot]=&s;
  g_bc_alias_pending=initial;
  int expected=n>0&&n<=8&&slot>=0&&slot<n&&sl&&dl&&match;
  assert(vk_tex_bc_alias_request_pair(&s,&d)==expected);
  assert(g_bc_alias_pending==(initial||expected));cases++;
 }
 assert(!vk_tex_bc_alias_request_pair(NULL,NULL));
 printf("%u registered pending-pair cases PASS\n",cases);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
