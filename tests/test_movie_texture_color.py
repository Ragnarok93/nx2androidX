"""Exercise the production movie texture upload with a fake NVN consumer."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MovieTextureTest(unittest.TestCase):
    def test_color_order_crop_repeat_and_eos(self):
        source = (ROOT / 'nxnative/dm/host/hle_movie.c').read_text()
        start = source.index('static int md_out_tex(')
        fn = source[start:source.index('\n}', start) + 2]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define LOG(...) ((void)0)
#define MD_TRACE(...) ((void)0)
typedef struct { int w,h,red_img,red_dec; uint8_t *bgra; size_t bgra_cap;
    struct { int pic; uint8_t *frm; } out[1]; } mdec_t;
static uint8_t *data(void *b) { return b; }
static size_t cap(void *b) { (void)b; return 8; }
static struct { uint8_t *(*data)(void *); size_t (*cap)(void *);
    void *(*nvn_sync)(void *); } G = {data,cap,0};
static void *guest_sym(const char *s) { (void)s; return 0; }
static int format, calls;
static uint8_t output[16];
static int nvn_host_write_texture(const void *tex,const void *src,int w,int h,
                                  size_t row,int *tw,int *th) {
    (void)tex;
    if (!src) { *tw=1; *th=2; return format; }
    assert(w==1 && h==2 && row==8);
    memcpy(output,src,4); memcpy(output+4,(const uint8_t *)src+row,4);
    calls++; return format;
}
static int nvn_host_signal_sync(void *s) { (void)s; return 0; }
''' + fn + r'''
int main(void) {
    uint8_t frame[] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    uint8_t orig[16]; memcpy(orig,frame,16);
    const uint8_t rgb[] = {1,2,3,4,9,10,11,12};
    const uint8_t bgr[] = {3,2,1,4,11,10,9,12};
    mdec_t d = {.w=2,.h=2,.out={{1,frame}}};
    for (format=0x99;format<=0x9c;format++) {
        assert(md_out_tex(&d,0,frame)==0);
        assert(memcmp(output,bgr,8)==0);
        assert(md_out_tex(&d,0,frame)==0);
        assert(memcmp(output,bgr,8)==0);
    }
    format=0x25; assert(md_out_tex(&d,0,frame)==0);
    assert(memcmp(output,rgb,8)==0 && memcmp(frame,orig,16)==0);
    int before=calls; d.out[0].pic=0;
    assert(md_out_tex(&d,0,frame)==0 && calls==before);
    free(d.bgra);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            p = Path(directory)
            (p / 'movie.c').write_text(harness)
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            str(p / 'movie.c'), '-o', str(p / 'movie')], check=True)
            subprocess.run([str(p / 'movie')], cwd=directory, check=True)
