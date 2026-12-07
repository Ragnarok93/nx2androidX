"""Native compressed upload batches preserve complete block payloads and region order."""
from pathlib import Path
import subprocess,tempfile,unittest

A=Path(__file__).resolve().parents[1]/'nxnative/dm/android'

class CompressedUploadBatch(unittest.TestCase):
    def test_block_regions_and_fallbacks(self):
        src=(A/'gfx_vk_tex.c').read_text()
        a=src.index('enum { PKG_COPY_REGIONS')
        helpers=src[a:src.index('static void pkg_upload_(',a)]
        a=src.index('int batch_color =')
        gate=src[a:src.index(';',a)+1]
        code=r'''
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#define VK_IMAGE_ASPECT_COLOR_BIT 1
#define VK_IMAGE_LAYOUT_GENERAL 1
typedef unsigned VkBuffer,VkImage,VkCommandBuffer;
typedef struct {uint32_t mip,layer;uint64_t offset;unsigned bytes;} VkBufferImageCopy;
typedef struct {unsigned levels,layers,fmt,aspect,samples,novl;struct {unsigned bpb;}plain_alias_layout;void *rs_backing,*bc_of,*bc_draw;} vkimg_t;
typedef struct {unsigned compressed,dec,vk;} vkfmt_t;
static unsigned calls,regions;static uint8_t src[2][8192],dst[64][128];
static void vkCmdCopyBufferToImage(VkCommandBuffer cb,VkBuffer b,VkImage im,unsigned layout,uint32_t n,const VkBufferImageCopy *r){
    assert(cb==1&&im==2&&layout==1&&b<2);calls++;
    for(unsigned i=0;i<n;i++){
        unsigned k=r[i].mip*8+r[i].layer;
        assert(k==regions++&&r[i].offset+r[i].bytes<=8192&&r[i].bytes<=128);
        memcpy(dst[k],src[b]+r[i].offset,r[i].bytes);
    }
}
'''+helpers+r'''
static unsigned run(vkimg_t *im,vkfmt_t *f,int sparse,unsigned count,unsigned split){
'''+gate+r'''
    pkg_copy_batch batch={0};calls=regions=0;memset(dst,0,sizeof dst);
    for(unsigned k=0;k<count;k++){
        unsigned b=(k/split)%2,dim=16>>(k/8%5),blocks=(dim+3)/4,bytes=blocks*blocks*8;
        VkBufferImageCopy r={k/8,k%8,k*128,bytes};
        if(batch_color)pkg_copy_add(1,2,&batch,b,r);
        else vkCmdCopyBufferToImage(1,b,2,1,1,&r);
    }
    pkg_copy_flush(1,2,&batch);assert(regions==count);
    for(unsigned k=0;k<count;k++){
        unsigned dim=16>>(k/8%5),blocks=(dim+3)/4,bytes=blocks*blocks*8;
        assert(!memcmp(dst[k],src[(k/split)%2]+k*128,bytes));
    }
    return calls;
}
int main(void){
    for(unsigned i=0;i<8192;i++){src[0][i]=(uint8_t)(i*13+7);src[1][i]=(uint8_t)(i*7+11);}
    vkimg_t im={.levels=8,.layers=8,.fmt=7,.aspect=1,.samples=1};vkfmt_t f={.compressed=1,.vk=7};
    unsigned n=run(&im,&f,0,64,64);printf("64 native BC regions: %u calls\n",n);assert(n==4);
    assert(run(&im,&f,0,64,17)==7);assert(run(&im,&f,0,21,64)==2);
    assert(run(&im,&f,1,64,64)==64);
    f.dec=1;assert(run(&im,&f,0,64,64)==64);f.dec=0;
    im.novl=1;assert(run(&im,&f,0,64,64)==64);im.novl=0;
    im.aspect=2;assert(run(&im,&f,0,64,64)==64);im.aspect=1;
    im.rs_backing=&im;assert(run(&im,&f,0,64,64)==64);
    puts("compressed batch PASS");
}
'''
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'case.c';p.write_text(code);exe=p.with_suffix('')
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',str(p),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
