"""An alias read must see recorded attachment writes before their certificate exists."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PendingAliasPass(unittest.TestCase):
    def test_pending_color_store_requests_pass_boundary(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        a = src.index('static void plain_alias_pending_sample(')
        b = src.index('\n}', a)+2
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include <stddef.h>
typedef struct {uint64_t pool;int64_t off,size;struct {unsigned bpb;} plain_alias_layout;} vkimg_t;
static struct {int pass_open;} S;
static struct {unsigned colorAttachmentCount;} P_ri;
static struct {vkimg_t *im;} P_att[8];
static struct {unsigned imageView;} P_ca[8];
static unsigned P_color_cleared,P_color_drawn,requests;
static vkimg_t *target;
static void vk_tex_plain_alias_request(vkimg_t *im){requests++;target=im;}
'''
        cases = r'''
int main(void){
    vkimg_t a={1,0,4096,{4}},b={1,0,4096,{1}};
    P_ri.colorAttachmentCount=1;P_ca[0].imageView=1;P_att[0].im=&a;S.pass_open=1;
    plain_alias_pending_sample(&b);assert(!requests);
    P_color_drawn=1;plain_alias_pending_sample(&b);assert(requests==1&&target==&b);
    plain_alias_pending_sample(&a);assert(requests==1);
    b.off=16;plain_alias_pending_sample(&b);assert(requests==1);b.off=0;
    P_ca[0].imageView=0;plain_alias_pending_sample(&b);assert(requests==1);P_ca[0].imageView=1;
    S.pass_open=2;plain_alias_pending_sample(&b);assert(requests==1);
    P_color_cleared=1;plain_alias_pending_sample(&b);assert(requests==2);
    S.pass_open=0;plain_alias_pending_sample(&b);assert(requests==2);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[a:b]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
