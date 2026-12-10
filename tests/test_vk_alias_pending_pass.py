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
typedef struct vkimg {uint64_t pool;int64_t off,size;struct {unsigned bpb;} plain_alias_layout;int novl,match;struct vkimg *ovl[8];} vkimg_t;
static struct {int pass_open;} S;
static struct {unsigned colorAttachmentCount;} P_ri;
static struct {vkimg_t *im;} P_att[8];
static struct {unsigned imageView;} P_ca[8];
static unsigned P_color_cleared,P_color_drawn,requests,bc_requests;
static vkimg_t *target;
static void vk_tex_plain_alias_request(vkimg_t *im){requests++;target=im;}
static int vk_tex_bc_alias_request_pair(vkimg_t *p,vkimg_t *im){if(p->match&&im->match&&im->novl&&im->ovl[0]==p){bc_requests++;return 1;}return 0;}
'''
        cases = r'''
int main(void){
    vkimg_t a={.pool=1,.size=4096,.plain_alias_layout={4}},b={.pool=1,.size=4096,.plain_alias_layout={1}};
    P_ri.colorAttachmentCount=1;P_ca[0].imageView=1;P_att[0].im=&a;S.pass_open=1;
    plain_alias_pending_sample(&b);assert(!requests);
    P_color_drawn=1;plain_alias_pending_sample(&b);assert(requests==1&&target==&b);
    plain_alias_pending_sample(&a);assert(requests==1);
    b.off=16;plain_alias_pending_sample(&b);assert(requests==1);b.off=0;
    P_ca[0].imageView=0;plain_alias_pending_sample(&b);assert(requests==1);P_ca[0].imageView=1;
    S.pass_open=2;plain_alias_pending_sample(&b);assert(requests==1);
    P_color_cleared=1;plain_alias_pending_sample(&b);assert(requests==2);
    S.pass_open=0;plain_alias_pending_sample(&b);assert(requests==2);
    unsigned cases=0;
    for(int pass=0;pass<=2;pass++)for(int drawn=0;drawn<=1;drawn++)for(int cleared=0;cleared<=1;cleared++)
    for(int view=0;view<=1;view++)for(int geom=0;geom<=1;geom++)for(int pb=0;pb<=1;pb++)for(int cb=0;cb<=1;cb++)
    for(int ovl=0;ovl<=1;ovl++)for(int match=0;match<=1;match++)for(int linked=0;linked<=1;linked++){
        vkimg_t p={.pool=1,.size=4096,.plain_alias_layout={pb},.match=match};
        vkimg_t im={.pool=1,.off=geom?0:16,.size=4096,.plain_alias_layout={cb},.novl=ovl,.match=match,.ovl={linked?&p:NULL}};
        S.pass_open=pass;P_ri.colorAttachmentCount=1;P_att[0].im=&p;P_ca[0].imageView=view;
        P_color_cleared=cleared;P_color_drawn=drawn;requests=bc_requests=0;
        plain_alias_pending_sample(&im);
        int ready=pass&&view&&geom&&(cleared||(pass==1&&drawn));
        unsigned plain=ready&&pb&&cb,bc=ready&&!plain&&ovl&&match&&linked;
        assert(requests==plain&&bc_requests==bc);
        cases++;
    }
    assert(cases==1536);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+src[a:b]+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
