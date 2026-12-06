"""Native texture readback span and conservative fallback regression tests."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
A=ROOT/"nxnative/dm/android"

class TextureReadbackSpan(unittest.TestCase):
    def run_case(self,code):
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"case.c";p.write_text(code);exe=p.with_suffix("")
            subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-O2",
                "-fsanitize=undefined","-fno-sanitize-recover=all","-I",str(A),str(p),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=10)

    def test_block_footprints(self):
        self.run_case(r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include "gfx_vk_readback_span.h"
static uint32_t rnd=0x9abcdef0;
static unsigned next(void){rnd^=rnd<<13;rnd^=rnd>>17;rnd^=rnd<<5;return rnd;}
int main(void){
 assert(dm_readback_span(64,64,1,1,0,0,1,1,4)==16384);
 assert(dm_readback_span(5,7,1,3,8,8,4,4,16)==192);
 assert(dm_readback_span(7,3,2,1,16,8,1,1,4)==668);
 assert(!dm_readback_span(7,3,2,2,16,8,1,1,4));
 assert(!dm_readback_span(7,3,1,1,6,8,1,1,4));
 assert(!dm_readback_span(7,3,1,1,9,8,4,4,16));
 assert(!dm_readback_span(UINT32_MAX,UINT32_MAX,UINT32_MAX,1,0,0,1,1,16));
 for(unsigned i=0;i<100000;i++){
  unsigned bw=1+(next()%4),bh=1+(next()%4),b=1+(next()%16);
  unsigned w=1+next()%33,h=1+next()%31,n=1+next()%5;
  unsigned row=(next()&1)?((w+bw-1)/bw+next()%4)*bw:0;
  unsigned height=(next()&1)?((h+bh-1)/bh+next()%4)*bh:0;
  unsigned d=(next()&1)?n:1,l=d==1?n:1;
  uint64_t pitch=((row?row:w)+bw-1)/bw*b,slice=((height?height:h)+bh-1)/bh*pitch;
  uint64_t end=0;
  for(unsigned z=0;z<d*l;z++)for(unsigned y=0;y<h;y+=bh)for(unsigned x=0;x<w;x+=bw){uint64_t e=z*slice+(y/bh)*pitch+(x/bw)*b+b;if(e>end)end=e;}
  assert(dm_readback_span(w,h,d,l,row,height,bw,bh,b)==end);
 }
 puts("100000 block-address enumeration cases PASS");
}
''')

    def test_tracking_and_fallback(self):
        s=(A/"gfx_vk_exec.c").read_text()
        start=s.index("static void track_texture_readback(")
        body=s[start:s.index("\n}",start)+2]
        self.run_case(r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_readback_span.h"
typedef uint64_t VkBuffer,VkDeviceSize;
enum {VK_IMAGE_ASPECT_COLOR_BIT=1};
typedef struct {int fmt,samples,aspect;} vkimg_t;
typedef struct {int dec,depth,stencil,vk;unsigned bw,bh,bpb;} vkfmt_t;
typedef struct {uint64_t bufferOffset;uint32_t bufferRowLength,bufferImageHeight;struct {unsigned aspectMask,layerCount;} imageSubresource;struct {uint32_t width,height,depth;} imageExtent;} VkBufferImageCopy;
typedef struct {uint64_t hi;} vkpool_t;
static vkpool_t pool={100+64*1024*1024};
static uint64_t written;static int unknown,backing,lookup;
static int vk_buf_at(uint64_t a,uint64_t n,VkBuffer *b,VkDeviceSize *o){assert(a==100);lookup++;*b=backing==1?8:7;*o=backing==2?8:4;return backing!=3&&n<=pool.hi-a;}
static vkpool_t *vk_pool_of(uint64_t a,uint64_t n){assert(a==100&&n==1);return &pool;}
void vk_gpu_wrote(uint64_t a,uint64_t n){assert(a==100);written=n;}
static void vk_readback_unknown(void){unknown++;}
''' + body + r'''
int main(void){vkimg_t im={9,1,1};vkfmt_t f={0,0,0,9,1,1,4};VkBufferImageCopy r={4,0,0,{1,1},{64,64,1}};
for(unsigned mask=0;mask<1024;mask++){vkimg_t x=im;vkfmt_t y=f;VkBufferImageCopy z=r;backing=0;unknown=0;written=0;lookup=0;
if(mask&1)y.dec=1;
if(mask&2)y.depth=1;
if(mask&4)y.stencil=1;
if(mask&8)x.fmt=10;
if(mask&16)x.samples=2;
if(mask&32)x.aspect=2;
if(mask&64)z.imageSubresource.aspectMask=2;
if(mask&128)z.bufferOffset=1;
if(mask&256)backing=1;
if(mask&512)backing=2;
track_texture_readback(&x,&y,&z,100,7,1);assert(written==(mask?64*1024*1024:16384)&&unknown==!!mask);}
backing=3;unknown=0;track_texture_readback(&im,&f,&r,100,7,1);assert(unknown&&written==64*1024*1024);
backing=0;unknown=0;track_texture_readback(&im,&f,&r,100,7,0);assert(unknown);
puts("1024 format/backing combinations and invalid range fallback PASS");}
''')
        copy=s.split("static void copy_b2t(const p_copy_b2t *c, int to_texture) {",1)[1].split("\n}",1)[0]
        self.assertLess(copy.index("vkCmdCopyImageToBuffer("),copy.index("track_texture_readback("))
        self.assertTrue(copy.rstrip().endswith("vk_img_barrier_all(cb);"))
