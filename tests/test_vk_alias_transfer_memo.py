"""Image descriptor memos must revisit potential compressed alias producers."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
class AliasTransferMemo(unittest.TestCase):
    def test_transfer_revision_and_memo_admission(self):
        s=(ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a=s.index('static void plain_alias_certify_transfer(')
        fn=s[a:s.index('\n}',a)+2]
        a=s.index('if (memo && (b->kind==RK_IMG')
        stmt=s[a:s.index(';',a)+1]
        code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef struct {int is_int,compressed,dec;} vkfmt_t;
static const vkfmt_t formats[]={{0,0,0},{1,0,0},{1,1,0},{1,0,1}};
static const vkfmt_t *vk_fmt(int n){return n>=0&&n<4?&formats[n]:0;}
typedef struct {int novl,nvn_format;uint64_t plain_alias_write,wseq;} vkimg_t;
typedef struct {int kind;} dmsv_bind;
enum {RK_CBUF,RK_IMG,RK_TEX,RK_TEX_C2A,RK_TEXD,RK_TEX_UBO,RK_IMG_UBO};
static uint64_t g_guest_clear_revision=1;
'''+fn+r'''
static uint64_t memo_revision(int memo,const dmsv_bind *b) {
 uint64_t initial_clear_revision=g_guest_clear_revision,clear_revision=0;
'''+stmt+r'''
 return clear_revision;
}
int main(void){
 unsigned n=0;
 for(int complete=0;complete<2;complete++)for(int fmt=-1;fmt<4;fmt++)
 for(int ovl=0;ovl<=8;ovl++)for(int memo=0;memo<2;memo++)for(int kind=0;kind<=RK_IMG_UBO;kind++){
  vkimg_t im={.novl=ovl,.nvn_format=fmt,.wseq=17};dmsv_bind b={.kind=kind};
  g_guest_clear_revision=5;uint64_t old=memo_revision(memo,&b);
  plain_alias_certify_transfer(&im,complete);
  unsigned revised=complete||(ovl&&fmt==1);
  assert(g_guest_clear_revision==5+revised);
  assert(im.plain_alias_write==(complete?17:0));
  unsigned image=kind!=RK_CBUF;
  assert(old==(memo&&image?5:0));
  if(old)assert((old!=g_guest_clear_revision)==revised);
  n++;
 }
 printf("%u transfer revision and image-memo cases PASS\n",n);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
