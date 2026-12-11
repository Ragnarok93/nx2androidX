"""A transient packaged upload failure must be retried, without overwriting newer GPU content."""
from pathlib import Path
import subprocess,tempfile,unittest
A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'
class PackagedRetry(unittest.TestCase):
    def test_bounded_retry_and_newer_authoritative_write(self):
        s=(A/'gfx_vk_tex.c').read_text()
        i=s.index('        if (im->pkg_upload_pending && im->pkg_retry_seq!=im->content_seq)')
        guard=s[i:s.index('        if (!im->packaged)',i)]
        i=s.index('        else if (im->pkg_upload_pending)',i)
        retry=s[i:s.index('        else {',i)].replace('else if','if',1)
        i=s.index('    im->pkg_upload_pending=0;',s.index('static void pkg_upload(vkimg_t'))
        wrapper=s[i:s.index('    clock_gettime(CLOCK_MONOTONIC, &b);',i)]
        code=r'''
#include <assert.h>
#include <stdint.h>
typedef struct {uint64_t content_seq,pkg_retry_seq,pkg_retry_frame;int pkg_upload_pending,packaged;} vkimg_t;
typedef int tex_t,vkfmt_t;
static uint64_t g_tex_frame;
static int uploads,dirty,failed;
static void pkg_upload_(vkimg_t *im,const tex_t *t,const vkfmt_t *f){(void)t;(void)f;uploads++;im->pkg_upload_pending=failed;}
static void pkg_upload(vkimg_t *im,const tex_t *t,const vkfmt_t *f){
'''+wrapper+r'''
}
static void visit(vkimg_t *im){
    const tex_t *t=0;const vkfmt_t *f=0;
'''+guard+retry+r'''
    else if(dirty)pkg_upload(im,t,f);
}
int main(void){
    vkimg_t im={.packaged=1,.pkg_upload_pending=1,.pkg_retry_frame=8,.content_seq=4,.pkg_retry_seq=4};
    g_tex_frame=8;failed=1;visit(&im);assert(!uploads);g_tex_frame=11;visit(&im);assert(!uploads);
    g_tex_frame=12;visit(&im);assert(uploads==1&&im.pkg_upload_pending&&im.pkg_retry_frame==12);
    visit(&im);assert(uploads==1);g_tex_frame=16;failed=0;visit(&im);assert(uploads==2&&!im.pkg_upload_pending);
    im.pkg_upload_pending=1;im.pkg_retry_seq=4;im.content_seq=5;g_tex_frame=20;visit(&im);assert(uploads==2&&!im.pkg_upload_pending);
    dirty=1;visit(&im);assert(uploads==3);
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',
                            '-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
    def test_only_transient_allocation_failures_mark_pending(self):
        s=(A/'gfx_vk_tex.c').read_text().split('static void pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f) {',1)[1].split('static int packaged_tex(',1)[0]
        self.assertIn('if (!(copy = malloc(t->L.size))) {im->pkg_upload_pending=1;return;}',s)
        self.assertIn('if (f->dec && !blocks) {im->pkg_upload_pending=1;goto finish;}',s)
        self.assertIn('if (!dst) { im->pkg_upload_pending=1; goto finish; }',s)
        self.assertEqual(s.count('if (!dst) { im->pkg_upload_pending=1; goto finish; }'),2)
        self.assertEqual(s.count('free(blocks);'),1)
        self.assertIn('finish:\n    free(blocks);',s)
        self.assertEqual(s.count('if (!stencil) { im->pkg_upload_pending=1; goto finish; }'),2)
        self.assertEqual(s.count('im->pkg_upload_pending=1'),6)
