// Vulkan integration fixture. Real image allocation, staging, production
// mip/layer loop and transfers. Guest pages are already in linear block order.
#include <assert.h>
#include <string.h>
#include <time.h>
#include "radv_test_flags.h"
enum { VK_CONTENT_CPU=2, NVN_TEXTURE_FLAGS_IMAGE=1, NVN_TEXTURE_FLAGS_LINEAR=2,
       NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET=4, NVN_TEXTURE_FLAGS_SPARSE=8,
       NVN_TEXTURE_TARGET_2D_ARRAY=4, SIDE=512, LEVELS=10, LAYERS=83 };
typedef struct {
    unsigned format,width,height,depth,levels,target,flags,stride,pkg_block_h;
} desc;
typedef struct { uint64_t pool; int64_t off; desc d; } akey;
typedef struct {
    desc d;
    uint64_t serial;
    void *pool;
    uint8_t *mem;
    struct { size_t size; unsigned layers,tileH,align; } L;
} tex_t;
typedef struct { VkFormat vk; unsigned compressed,dec,bw,bh,bpb,dbpp; } vkfmt_t;
typedef struct {
    VkImage img;
    VkDeviceMemory mem;
    VkFormat fmt;
    VkImageLayout layout;
    struct { VkImageLayout layout; } *rs_backing;
    struct { unsigned bpb; } plain_alias_layout;
    unsigned aspect,usage,w,h,d,levels,layers,samples;
    uint64_t native_bc_bytes,used,pkg_complete_seq,content_seq,pkg_used,pool,
        last_use,pkg_complete_serial,pkg_retry_frame,pkg_retry_seq,pkg_stamp,pkg_seen,
        pkg_hash,pkg_vgen;
    int64_t size,off;
    const uint8_t *pkg_mem;
    const void *pkg_span;
    size_t pkg_len;
    int nvn_format,packaged,content_kind,pkg_upload_pending,pkg_sparse,gpu_w,wseq,
        novl,plain_alias_incomplete,bc_of,bc_draw,bc4_mask,present_backing,
        rs_presented,flags,sub,target,lin_mem,bc_reload,bc4_mask_disabled,bc_tried,
        pkg_released,looked,guest_clear_write,plain_alias_zeroed;
} vkimg_t;
#include "gfx_vk_bc_residency.h"
#include "gfx_vk_bc_cold.h"
static uint64_t g_pkg_ns,g_pkg_bytes,g_pkg_n,g_tex_frame;
static VkCommandBuffer cmd;
static VkBuffer buffer;
static uint8_t *mapped;
static size_t offsets[LEVELS+1],stride[LEVELS],cursor,capacity;
static unsigned attempts,fail_at,pad_at,commands,regions,layers,partial_refresh;
static vkfmt_t fmt;
static const vkfmt_t *vk_fmt(int format) { (void)format; return &fmt; }
static VkCommandBuffer vk_upload_cmd(void) { return cmd; }
static void *vk_scratch_try(size_t n,size_t align,VkBuffer *buf,VkDeviceSize *off) {
    if (++attempts==fail_at) return NULL;
    if (attempts==pad_at) cursor+=16;
    cursor=(cursor+align-1)&~(align-1);
    assert(cursor+n<=capacity);
    *buf=buffer; *off=cursor; cursor+=n;
    return mapped+*off;
}
static int nvn_deswizzle(const desc *d,unsigned lv,unsigned ly,const uint8_t *src,
                         uint8_t *dst,size_t pitch) {
    assert(d->width==SIDE && lv<LEVELS && ly<LAYERS && pitch<=stride[lv]);
    memcpy(dst,src+offsets[lv]+ly*stride[lv],stride[lv]);
    return 0;
}
static void vk_tex_note_content_write(vkimg_t *im,int kind) {
    im->content_seq++;
    im->content_kind=kind;
}
// The simulated dirty tracker marks two nonadjacent layers of mip zero.
// All other subresources must remain unchanged during a partial refresh.
#define VKRED_ONCE(...) abort()
#define sparse_tex(t) 0
#define nvn_dirty_now() 1
#define nvn_dirty_protect(...) ((void)0)
#define nvn_dirty_span(p,n) (p)
static int nvn_tex_level_slice(const desc *d,const void *layout,unsigned lv,unsigned ly,
                               uint64_t *off,uint64_t *len) {
    (void)d; (void)layout;
    assert(partial_refresh && lv<LEVELS && ly<LAYERS);
    *off=offsets[lv]+ly*stride[lv];
    *len=stride[lv];
    return 1;
}
static int nvn_dirty_since_span(const void *span,const uint8_t *ptr,uint64_t len,uint64_t stamp) {
    size_t start=ptr-(const uint8_t *)span;
    assert(partial_refresh && stamp==1);
    return len==stride[0] && (start==0 || start==2*stride[0]);
}
#define nvn_sparse_gen() 0
#define nvn_sparse_protect(...) abort()
#define nvn_sparse_copy(...) (abort(),0)
#define pkg_hash(...) 1
#define vk_bc_mask_input_shape(...) 0
static int vk_linear_span(size_t pitch,...) { (void)pitch; abort(); }
#define linear_upload_prepare(...) abort()
#define vk_d24s8_unpack_upload(...) abort()
#define vk_d32s8_unpack_upload(...) abort()
#define vk_d24s8_unpack_native(...) abort()
#define vk_d24_unpack_depth(...) abort()
#define bc_decode(...) abort()
static void count_upload(VkCommandBuffer cb,VkBuffer src,VkImage dst,VkImageLayout layout,
                         uint32_t n,const VkBufferImageCopy *r) {
    commands++;
    regions+=n;
    for (unsigned i=0;i<n;i++) {
        VkImageSubresourceLayers sub=r[i].imageSubresource;
        if (partial_refresh) {
            assert(!sub.mipLevel && sub.baseArrayLayer==2*layers && sub.layerCount==1);
        } else assert(sub.mipLevel==layers/LAYERS && sub.baseArrayLayer==layers%LAYERS);
        assert(sub.layerCount && sub.layerCount<=LAYERS-sub.baseArrayLayer);
        layers+=sub.layerCount;
    }
    vkCmdCopyBufferToImage(cb,src,dst,layout,n,r);
}
#define vkCmdCopyBufferToImage count_upload
#include "cold_upload.inc"
#undef vkCmdCopyBufferToImage

#define CHECK_VK(call) do { VkResult status=(call); if (status!=VK_SUCCESS) { \
    fprintf(stderr,"%s failed (%d)\n",#call,status); abort(); } } while (0)
static void submit_and_check(vkimg_t *im,const tex_t *t,int verify) {
    VkMemoryBarrier sync={VK_STRUCTURE_TYPE_MEMORY_BARRIER,NULL,
        VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT};
    if (verify) {
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,1,&sync,0,NULL,0,NULL);
        for (unsigned lv=0;lv<LEVELS;lv++) {
            VkBufferImageCopy region={capacity+offsets[lv],0,0,
                {VK_IMAGE_ASPECT_COLOR_BIT,lv,0,LAYERS},{0,0,0},{SIDE>>lv,SIDE>>lv,1}};
            vkCmdCopyImageToBuffer(cmd,im->img,VK_IMAGE_LAYOUT_GENERAL,buffer,1,&region);
        }
        sync.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                             0,1,&sync,0,NULL,0,NULL);
    }
    CHECK_VK(vkEndCommandBuffer(cmd));
    VkFenceCreateInfo fc={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    CHECK_VK(vkCreateFence(V.dev,&fc,NULL,&fence));
    VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cmd};
    CHECK_VK(vkQueueSubmit(V.q,1,&submit,fence));
    CHECK_VK(vkWaitForFences(V.dev,1,&fence,VK_TRUE,10000000000ull));
    vkDestroyFence(V.dev,fence,NULL);
    if (verify) assert(!memcmp(t->mem,mapped+capacity,t->L.size));
    CHECK_VK(vkResetCommandBuffer(cmd,0));
}

static void round_trip(VkFormat format,unsigned block_bytes,unsigned guest_format) {
    fmt=(vkfmt_t){format,1,0,4,4,block_bytes,0};
    for (unsigned lv=0;lv<LEVELS;lv++) {
        unsigned blocks=((SIDE>>lv)+3)/4;
        stride[lv]=blocks*blocks*block_bytes;
        offsets[lv+1]=offsets[lv]+LAYERS*stride[lv];
    }
    size_t bytes=offsets[LEVELS];
    capacity=(bytes+LEVELS*LAYERS*16+15)&~(size_t)15;
    VkBufferCreateInfo bc={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=capacity+bytes,
        .usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    CHECK_VK(vkCreateBuffer(V.dev,&bc,NULL,&buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev,buffer,&req);
    VkDeviceMemory host;
    CHECK_VK(tsnc_alloc(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,&host));
    CHECK_VK(vkBindBufferMemory(V.dev,buffer,host,0));
    void *ptr;
    CHECK_VK(vkMapMemory(V.dev,host,0,VK_WHOLE_SIZE,0,&ptr));
    mapped=ptr;
    tex_t t={.d={guest_format,SIDE,SIDE,LAYERS,LEVELS,NVN_TEXTURE_TARGET_2D_ARRAY,0,0,0},
             .serial=100,.mem=malloc(bytes),.L={bytes,LAYERS,0,0}};
    assert(t.mem);
    uint32_t random=17;
    for (size_t i=0;i<bytes;i++) {
        random=1664525u*random+1013904223u;
        t.mem[i]=(uint8_t)(random>>24);
    }
    vk_bc_cold cache={0};
    akey key={1,0,t.d};
    for (unsigned pass=0;pass<2;pass++) {
        VkImageCreateInfo ci={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,
            .format=format,.extent={SIDE,SIDE,1},.mipLevels=LEVELS,.arrayLayers=LAYERS,
            .samples=VK_SAMPLE_COUNT_1_BIT,.tiling=VK_IMAGE_TILING_OPTIMAL,
            .usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT};
        vkimg_t im={.fmt=format,.aspect=VK_IMAGE_ASPECT_COLOR_BIT,.usage=ci.usage,
            .w=SIDE,.h=SIDE,.d=1,.levels=LEVELS,.layers=LAYERS,.samples=1,.pool=1,
            .size=bytes,.nvn_format=guest_format,.target=t.d.target,.used=1,.pkg_used=1};
        CHECK_VK(vkCreateImage(V.dev,&ci,NULL,&im.img));
        vkGetImageMemoryRequirements(V.dev,im.img,&req);
        CHECK_VK(tsnc_alloc(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,&im.mem));
        CHECK_VK(vkBindImageMemory(V.dev,im.img,im.mem,0));
        im.native_bc_bytes=req.size;
        VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        CHECK_VK(vkBeginCommandBuffer(cmd,&begin));
        cursor=attempts=fail_at=0;
        pad_at=commands=regions=layers=0;
        if (!pass) {
            g_tex_frame=1;
            pkg_upload(&im,&t,&fmt);
            assert(commands==1 && regions==LEVELS && layers==LAYERS*LEVELS);
            VKLOG("Native BC upload: format=%d copies=%u regions=%u subresources=%u",
                  format,commands,regions,layers);
            submit_and_check(&im,&t,1);
            // Contiguous staging offsets alone cannot authorize a layer merge.
            partial_refresh=1;
            cursor=attempts=commands=regions=layers=0;
            memset(t.mem,0xaa,stride[0]);
            memset(t.mem+2*stride[0],0xbb,stride[0]);
            CHECK_VK(vkBeginCommandBuffer(cmd,&begin));
            pkg_upload(&im,&t,&fmt);
            assert(attempts==2 && commands==1 && regions==2 && layers==2);
            submit_and_check(&im,&t,1);
            partial_refresh=0;
            im.last_use=1;
            assert(vk_bc_can_retire(&im,1801,1800,1));
            assert(vk_bc_remember(&cache,&key,&im,1801));
        } else {
            g_tex_frame=2000;
            t.serial++;
            im.bc_reload=vk_bc_claim(&cache,&key,(uintptr_t)t.mem,bytes,g_tex_frame);
            assert(im.bc_reload);
            fail_at=420;
            assert(!bc_reload_array(&im,&t,&fmt) && im.pkg_upload_pending && !im.looked);
            assert(layers==fail_at-1 && regions==6);
            submit_and_check(&im,&t,0);
            // Change every block after the partial upload, including the mip tail.
            for (size_t i=0;i<bytes;i++) t.mem[i]^=0x5a;
            memset(mapped+capacity,0,bytes);
            g_tex_frame+=4;
            cursor=attempts=fail_at=commands=regions=layers=0;
            pad_at=42; // Force a gap inside mip zero.
            CHECK_VK(vkBeginCommandBuffer(cmd,&begin));
            assert(bc_reload_array(&im,&t,&fmt)==&im && im.looked);
            assert(im.pkg_complete_serial==t.serial && attempts==LEVELS*LAYERS);
            assert(commands==1 && regions==LEVELS+1 && layers==LAYERS*LEVELS);
            submit_and_check(&im,&t,1);
        }
        vkDestroyImage(V.dev,im.img,NULL);
        vkFreeMemory(V.dev,im.mem,NULL);
    }
    VKLOG("BC array recreation passed: format=%d layers=%u mips=%u bytes=%zu",format,LAYERS,LEVELS,bytes);
    free(t.mem);
    vkUnmapMemory(V.dev,host);
    vkDestroyBuffer(V.dev,buffer,NULL);
    vkFreeMemory(V.dev,host,NULL);
}

static int bc_cold_test(void) {
    VkCommandPoolCreateInfo pc={VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,NULL,
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,V.qf};
    VkCommandPool pool;
    CHECK_VK(vkCreateCommandPool(V.dev,&pc,NULL,&pool));
    VkCommandBufferAllocateInfo ac={VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,NULL,
        pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    CHECK_VK(vkAllocateCommandBuffers(V.dev,&ac,&cmd));
    round_trip(VK_FORMAT_BC1_RGBA_UNORM_BLOCK,8,0x46);
    round_trip(VK_FORMAT_BC7_UNORM_BLOCK,16,0x4d);
    vkDestroyCommandPool(V.dev,pool,NULL);
    return 1;
}
