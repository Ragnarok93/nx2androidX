"""Pass diagnostics must inspect resolved images without resolving them again."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AttachmentProvenance(unittest.TestCase):
    def test_sample_diagnostic_does_not_mark_images_written(self):
        src = (ROOT/'nxnative/dm/android/gfx_vk_exec.c').read_text()
        # Only the two read-only queries, not the intervening command split.
        depth = next(line for line in src.splitlines() if line.startswith('    vkimg_t *dim = ') and ('da.imageView' in line))
        start = src.index('    { static int n; uint32_t cs[9]')
        end = src.index('\n', src.index('" MISMATCH" : ""); } }', start))
        body = depth+'\n'+src[start:end]
        fixture = r'''#include <stdint.h>
#include <assert.h>
#include <stddef.h>
#include <stdarg.h>
typedef struct {unsigned samples,wseq;} vkimg_t;
static vkimg_t images[9],g_s0_image;
static struct {vkimg_t *im;} P_att[9];
static struct {int rt_dep,rt_dview,rt_has_dview,rt_col[8],rt_has_cview[8],rt_cview[8];} S;
static unsigned resolves,logs;
static void vk_tex_view(int *t,int *v,int d,int a,int att,vkimg_t **out){(void)v;(void)d;(void)a;(void)att;resolves++;*out=&images[*t];(*out)->wseq++;}
static void VKLOG(const char *s,...){(void)s;logs++;}
static void run(void){
    struct {int imageView;} ca[8]={{1}},da={1};
    unsigned w=32,h=32;int ncol=1;
'''
        cases = r'''
    assert(dim==&images[8]);
}
int main(void){
    P_att[0].im=&images[0];P_att[8].im=&images[8];
    S.rt_dep=8;images[0].samples=4;images[8].samples=4;
    run();assert(logs==1);assert(resolves==0 && images[0].wseq==0 && images[8].wseq==0);
    return 0;
}'''
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'test.c';p.write_text(fixture+body+cases);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-variable','-fsanitize=undefined',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)
