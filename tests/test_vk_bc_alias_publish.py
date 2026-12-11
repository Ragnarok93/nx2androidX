"""Eager block-alias copies from one source share a transfer barrier pair."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class BlockAliasPublish(unittest.TestCase):
    def test_eager_publication_barriers(self):
        s=(A/'gfx_vk_tex.c').read_text()
        a=s.index('void vk_tex_bc_alias_publish(')
        fn=s[a:s.index('\n}',a)+2]
        code=r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
typedef int VkCommandBuffer;
typedef struct {int is_int,compressed;} vkfmt_t;
static const vkfmt_t fmt[]={{1,0},{0,1},{0,0}};
static const vkfmt_t *vk_fmt(int n){return n>=0&&n<3?&fmt[n]:NULL;}
typedef struct vkimg {int novl,nvn_format,img,stale;unsigned seq;struct vkimg *ovl[8];} vkimg_t;
static pthread_mutex_t g_img_mu=PTHREAD_MUTEX_INITIALIZER;
static unsigned copies,barriers,seen;
static int bc_alias_stale(vkimg_t *s,vkimg_t *d){return d&&d!=s&&d->stale&&d->seq<s->seq;}
static void vk_img_barrier_all(int cb){assert(cb==1);barriers++;}
static void bc_alias_record_locked(int cb,vkimg_t *s,vkimg_t *d){assert(cb==1&&barriers&&bc_alias_stale(s,d));assert(!(seen&(1u<<d->img)));seen|=1u<<d->img;copies++;d->seq=s->seq;}
static void __attribute__((unused)) bc_alias_copy_locked(int cb,vkimg_t *s,vkimg_t *d){if(!bc_alias_stale(s,d))return;vk_img_barrier_all(cb);bc_alias_record_locked(cb,s,d);vk_img_barrier_all(cb);}
'''+fn+r'''
int main(void){unsigned cases=0,saved=0;for(int f=-1;f<3;f++)for(int n=0;n<=8;n++)for(unsigned stale=0;stale<256;stale++){
 vkimg_t src={.nvn_format=f,.novl=n,.seq=5},dst[8];for(int i=0;i<8;i++){dst[i]=(vkimg_t){.img=i,.stale=!!(stale&(1u<<i)),.seq=1};src.ovl[i]=&dst[i];}copies=barriers=seen=0;
 vk_tex_bc_alias_publish(1,&src);unsigned expected=f==0?stale&((1u<<n)-1):0;unsigned count=(unsigned)__builtin_popcount(expected);
 assert(copies==count&&seen==expected);assert(barriers==(count?2u:0u));for(int i=0;i<8;i++)assert(dst[i].seq==((expected&(1u<<i))?5u:1u));
 saved+=count?2*count-2:0;cases++;
 }printf("%u eager publication combinations PASS; %u synthetic full barriers avoided\n",cases,saved);}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-pthread','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
