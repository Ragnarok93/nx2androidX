"""Cached native compressed views must re-register stale alias requests."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class CachedBCAliasSample(unittest.TestCase):
    def test_stale_pairs_on_cached_views(self):
        s=(A/'gfx_vk_tex.c').read_text()
        a=s.index('void vk_tex_bc_alias_sample(vkimg_t *im) {')
        fn=s[a:s.index('\n}',a)+2]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <pthread.h>
#include <stdio.h>
typedef struct vkimg {int novl,nvn_format,stale;struct vkimg *ovl[8];} vkimg_t;
typedef struct {int compressed,dec;} vkfmt_t;
static const vkfmt_t formats[]={{0,0},{1,0},{1,1}};
static const vkfmt_t *vk_fmt(int n){return n>=0&&n<3?&formats[n]:0;}
static pthread_mutex_t g_img_mu=PTHREAD_MUTEX_INITIALIZER;
static int g_bc_alias_pending,checks;
static int bc_alias_stale(vkimg_t *p,vkimg_t *d){(void)d;checks++;return p&&p->stale;}
'''+fn+r'''
int main(void){
 unsigned cases=0;vkimg_t peers[8]={0};
 for(int f=-1;f<3;f++)for(int n=0;n<=8;n++)for(unsigned m=0;m<256;m++){
  vkimg_t im={.nvn_format=f,.novl=n};
  for(int i=0;i<8;i++){im.ovl[i]=&peers[i];peers[i].stale=!!(m&(1u<<i));}
  g_bc_alias_pending=0;checks=0;vk_tex_bc_alias_sample(&im);
  assert(g_bc_alias_pending==(f==1&&!!(m&((1u<<n)-1))));
  assert(checks<=n);
  if(f!=1)assert(!checks);
  cases++;
 }
 vk_tex_bc_alias_sample(NULL);
 printf("%u cached compressed-alias registration cases PASS\n",cases);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-O2','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
