/* Real Vulkan BC4 stand-in transfer + sampled-pixel regression.
 * The driver executes all transfers and sampling. bc_region is extracted
 * from the runtime; initialization, allocation and synchronization belong
 * to this isolated probe, not the full Android replay. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "vk_bc4_probe_loader.h"
#include "bc_sample.comp.h"
#include "bc_sample_signed.comp.h"
#include "bc_sample_3d.comp.h"
#include "bc_sample_array.comp.h"
#define CHECK(call) do { VkResult r=(call); if(r!=VK_SUCCESS){fprintf(stderr,"%s: %d\n",#call,r);exit(1);} } while(0)

typedef struct {unsigned bpb,bw,bh,compressed,dec;} vkfmt_t;
enum { BC4_UNSIGNED, UINT64_BLOCK, BC4_SIGNED, BC5_SIGNED, UINT128_BLOCK };
static const vkfmt_t formats[]={
    [BC4_UNSIGNED]={8,4,4,1,0}, [UINT64_BLOCK]={8,1,1,0,0},
    [BC4_SIGNED]={8,4,4,1,0}, [BC5_SIGNED]={16,4,4,1,0}, [UINT128_BLOCK]={16,1,1,0,0},
};
static const vkfmt_t *vk_fmt(int f){return f>=0&&(unsigned)f<sizeof formats/sizeof formats[0]?formats+f:NULL;}
typedef struct vkimg {
    struct vkimg *bc_of;
    uint32_t w,h,d,layers,levels;
    VkImageViewType vtype;
    int nvn_format;
} vkimg_t;
#include "bc_region.inc"
static VkPhysicalDevice pd;
static VkDevice dev;
static VkPhysicalDeviceMemoryProperties memprops;
static VkCommandBuffer cb;
typedef struct {VkBuffer buffer;VkDeviceMemory memory;void *map;} Buffer;
typedef struct {VkImage image;VkDeviceMemory memory;} Image;
static uint32_t memory_type(uint32_t bits,VkMemoryPropertyFlags flags){
    for(uint32_t i=0;i<memprops.memoryTypeCount;i++)
        if((bits&(1u<<i))&&(memprops.memoryTypes[i].propertyFlags&flags)==flags)return i;
    fputs("no compatible memory type\n",stderr);exit(1);
}
static Buffer buffer(VkDeviceSize size,VkBufferUsageFlags usage,int mapped){
    Buffer b={0};
    VkBufferCreateInfo ci={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=size,.usage=usage,.sharingMode=VK_SHARING_MODE_EXCLUSIVE};
    CHECK(vkCreateBuffer(dev,&ci,NULL,&b.buffer));
    VkMemoryRequirements mr;vkGetBufferMemoryRequirements(dev,b.buffer,&mr);
    VkMemoryPropertyFlags flags=mapped?VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT:0;
    VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=mr.size,.memoryTypeIndex=memory_type(mr.memoryTypeBits,flags)};
    CHECK(vkAllocateMemory(dev,&ai,NULL,&b.memory));CHECK(vkBindBufferMemory(dev,b.buffer,b.memory,0));
    if(mapped)CHECK(vkMapMemory(dev,b.memory,0,VK_WHOLE_SIZE,0,&b.map));
    return b;
}
static Image image(VkFormat format,const vkimg_t *shape,VkImageUsageFlags usage){
    VkImageType type=shape->vtype==VK_IMAGE_VIEW_TYPE_3D?VK_IMAGE_TYPE_3D:VK_IMAGE_TYPE_2D;
    Image i={0};
    VkImageFormatProperties limits;
    CHECK(vkGetPhysicalDeviceImageFormatProperties(pd,format,type,VK_IMAGE_TILING_OPTIMAL,usage,0,&limits));
    assert(shape->w<=limits.maxExtent.width&&shape->h<=limits.maxExtent.height&&shape->d<=limits.maxExtent.depth);
    assert(shape->levels<=limits.maxMipLevels&&shape->layers<=limits.maxArrayLayers);
    VkImageCreateInfo ci={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=type,.format=format,.extent={shape->w,shape->h,shape->d},
        .mipLevels=shape->levels,.arrayLayers=shape->layers,.samples=VK_SAMPLE_COUNT_1_BIT,.tiling=VK_IMAGE_TILING_OPTIMAL,.usage=usage,
        .sharingMode=VK_SHARING_MODE_EXCLUSIVE,.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED};
    CHECK(vkCreateImage(dev,&ci,NULL,&i.image));
    VkMemoryRequirements mr;vkGetImageMemoryRequirements(dev,i.image,&mr);
    VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=mr.size,.memoryTypeIndex=memory_type(mr.memoryTypeBits,0)};
    CHECK(vkAllocateMemory(dev,&ai,NULL,&i.memory));CHECK(vkBindImageMemory(dev,i.image,i.memory,0));return i;
}
static void prepare(Image i,const vkimg_t *shape){
    VkImageMemoryBarrier b={.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout=VK_IMAGE_LAYOUT_UNDEFINED,.newLayout=VK_IMAGE_LAYOUT_GENERAL,.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.image=i.image,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,shape->levels,0,shape->layers}};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,1,&b);
}
static void barrier(void){
    VkMemoryBarrier b={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT,
        .dstAccessMask=VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,NULL,0,NULL);
}
static void free_buffer(Buffer b){if(b.map)vkUnmapMemory(dev,b.memory);vkDestroyBuffer(dev,b.buffer,NULL);vkFreeMemory(dev,b.memory,NULL);}
static void free_image(Image i){vkDestroyImage(dev,i.image,NULL);vkFreeMemory(dev,i.memory,NULL);}
// Use endpoint differences divisible by 7 or 5 so interpolation yields
// integral UNORM8 values in both BC4 modes.
static void encode_channel(uint8_t *out,unsigned block,int sign){
    int base=(sign?-90:32)+(int)(block%128);
    out[0]=(uint8_t)((block&1)?base:base+35);
    out[1]=(uint8_t)((block&1)?base+25:base);
    uint64_t indices=0;
    for(unsigned i=0;i<16;i++) indices|=(uint64_t)((i+block)%8)<<(3*i);
    for(unsigned i=0;i<6;i++) out[2+i]=(uint8_t)(indices>>(8*i));
}
static int decode_pixel(const uint8_t *encoded,unsigned x,unsigned y,int sign){
    unsigned bit=3*(4*y+x), byte=2+bit/8;
    unsigned bits=encoded[byte];
    if(byte<7) bits|=(unsigned)encoded[byte+1]<<8;
    int index=(int)((bits>>(bit%8))&7);
    int a=sign?(int8_t)encoded[0]:encoded[0], b=sign?(int8_t)encoded[1]:encoded[1];
    if(index==0) return a;
    if(index==1) return b;
    if(a>b) return ((8-index)*a+(index-1)*b)/7;
    if(index<6) return ((6-index)*a+(index-1)*b)/5;
    return index==6?(sign?-127:0):(sign?127:255);
}
typedef struct {
    VkImageView view;
    VkRenderPass pass;
    VkFramebuffer framebuffer;
} RasterPatch;
static RasterPatch raster_patch(Image stand,unsigned w,unsigned h){
    RasterPatch patch={0};
    const VkFormat format=VK_FORMAT_R16G16B16A16_UINT;
    VkImageViewCreateInfo vi={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=stand.image,
        .viewType=VK_IMAGE_VIEW_TYPE_2D,.format=format,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
    CHECK(vkCreateImageView(dev,&vi,NULL,&patch.view));
    VkAttachmentDescription attachment={.format=format,.samples=VK_SAMPLE_COUNT_1_BIT,
        .loadOp=VK_ATTACHMENT_LOAD_OP_LOAD,.storeOp=VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE,.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout=VK_IMAGE_LAYOUT_GENERAL,.finalLayout=VK_IMAGE_LAYOUT_GENERAL};
    VkAttachmentReference color={0,VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription sub={.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount=1,.pColorAttachments=&color};
    VkRenderPassCreateInfo pi={.sType=VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount=1,.pAttachments=&attachment,.subpassCount=1,.pSubpasses=&sub};
    CHECK(vkCreateRenderPass(dev,&pi,NULL,&patch.pass));
    VkFramebufferCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass=patch.pass,.attachmentCount=1,.pAttachments=&patch.view,.width=w,.height=h,.layers=1};
    CHECK(vkCreateFramebuffer(dev,&fi,NULL,&patch.framebuffer));
    return patch;
}
static void record_raster_patch(RasterPatch r,unsigned w,unsigned h,const uint8_t *encoded){
    VkRenderPassBeginInfo begin={.sType=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass=r.pass,.framebuffer=r.framebuffer,.renderArea={{0,0},{w,h}}};
    VkClearAttachment clear={.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT};
    for(unsigned i=0;i<4;i++) clear.clearValue.color.uint32[i]=encoded[2*i]|((uint32_t)encoded[2*i+1]<<8);
    VkClearRect rect={.rect={{(int32_t)w-1,(int32_t)h-1},{1,1}},.layerCount=1};
    vkCmdBeginRenderPass(cb,&begin,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdClearAttachments(cb,1,&clear,1,&rect);
    vkCmdEndRenderPass(cb);
}
static int run_case(VkQueue queue,vkimg_t p,unsigned lv,unsigned first,unsigned n){
    const VkImageUsageFlags transfer=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    int sign=p.nvn_format!=BC4_UNSIGNED;
    unsigned channels=p.nvn_format==BC5_SIGNED?2:1;
    unsigned block_bytes=vk_fmt(p.nvn_format)->bpb;
    VkFormat compressed=p.nvn_format==BC4_UNSIGNED?VK_FORMAT_BC4_UNORM_BLOCK:
        p.nvn_format==BC4_SIGNED?VK_FORMAT_BC4_SNORM_BLOCK:VK_FORMAT_BC5_SNORM_BLOCK;
    const char *label=p.nvn_format==BC4_UNSIGNED?"BC4_UNORM_BLOCK":
        p.nvn_format==BC4_SIGNED?"BC4_SNORM_BLOCK":"BC5_SNORM_BLOCK";
    VkFormat uncompressed=channels==1?VK_FORMAT_R16G16B16A16_UINT:VK_FORMAT_R32G32B32A32_UINT;
    vkimg_t d={.bc_of=&p,.w=(p.w+3)/4,.h=(p.h+3)/4,.d=p.d,.layers=p.layers,
        .levels=p.levels,.vtype=p.vtype,.nvn_format=channels==1?UINT64_BLOCK:UINT128_BLOCK};
    unsigned W=p.w>>lv?p.w>>lv:1,H=p.h>>lv?p.h>>lv:1;
    unsigned BW=(W+3)/4,BH=(H+3)/4;
    unsigned slices=p.vtype==VK_IMAGE_VIEW_TYPE_3D?(p.d>>lv?p.d>>lv:1):p.layers;
    unsigned BYTES=BW*BH*slices*block_bytes,PIXELS=W*H*slices;
    assert(first<slices && n && n<=slices-first);
    Image parent=image(compressed,&p,transfer|VK_IMAGE_USAGE_SAMPLED_BIT);
    // Signed cases use a power-of-two 2D image so the sample midpoint is exact.
    if(sign){
        VkFormatProperties properties;
        vkGetPhysicalDeviceFormatProperties(pd,compressed,&properties);
        if(!(properties.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)){
            fprintf(stderr,"%s does not support linear sampling\n",label);
            free_image(parent);
            return 1;
        }
    }
    int raster=!sign&&p.vtype==VK_IMAGE_VIEW_TYPE_2D;
    Image stand=image(uncompressed,&d,transfer|(raster?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:0));
    VkBufferImageCopy full_rp[6], final_rp[6], rd, rp;
    unsigned all_blocks=0;
    assert(p.levels<=sizeof full_rp/sizeof full_rp[0]);
    for(unsigned mip=0;mip<p.levels;mip++){
        unsigned depth=p.d>>mip?p.d>>mip:1;
        unsigned mip_slices=p.vtype==VK_IMAGE_VIEW_TYPE_3D?depth:p.layers;
        VkBufferImageCopy unused;
        VkDeviceSize size;
        assert(bc_region(&d,mip,0,mip_slices,&unused,&full_rp[mip],&size));
        full_rp[mip].bufferOffset=(VkDeviceSize)all_blocks*block_bytes;
        if(mip==lv) assert(size==BYTES);
        all_blocks+=(unsigned)(size/block_bytes);
    }
    VkDeviceSize image_bytes=(VkDeviceSize)all_blocks*block_bytes, size;
    for(unsigned mip=0;mip<p.levels;mip++){
        final_rp[mip]=full_rp[mip];
        final_rp[mip].bufferOffset+=image_bytes;
    }
    assert(bc_region(&d,lv,first,n,&rd,&rp,&size)&&size==(VkDeviceSize)BW*BH*n*block_bytes);
    Buffer upload=buffer(image_bytes+block_bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,1);
    Buffer scratch=buffer(BYTES,VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT,0);
    Buffer raw=buffer(2*image_bytes,VK_BUFFER_USAGE_TRANSFER_DST_BIT,1);
    const VkDeviceSize pixel_bytes=2*PIXELS*sizeof(uint32_t);
    Buffer pixels=buffer(pixel_bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,1);
    uint8_t *bytes=upload.map;
    for(unsigned i=0;i<=all_blocks;i++)
        for(unsigned c=0;c<channels;c++) encode_channel(bytes+i*block_bytes+c*8,i+c*29,sign);
    memset(raw.map,0,2*image_bytes);memset(pixels.map,0,pixel_bytes);
    VkImageViewCreateInfo vi={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=parent.image,.viewType=p.vtype,.format=compressed,
        .subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,lv,1,0,p.layers}};
    if(raster) vi.components=(VkComponentMapping){VK_COMPONENT_SWIZZLE_ZERO,
        VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_ZERO,VK_COMPONENT_SWIZZLE_ONE};
    VkImageView view;CHECK(vkCreateImageView(dev,&vi,NULL,&view));
    VkSamplerCreateInfo si={.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,.magFilter=sign?VK_FILTER_LINEAR:VK_FILTER_NEAREST,.minFilter=sign?VK_FILTER_LINEAR:VK_FILTER_NEAREST,.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    VkSampler sampler;CHECK(vkCreateSampler(dev,&si,NULL,&sampler));
    VkDescriptorSetLayoutBinding bindings[]={{0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,NULL},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,NULL}};
    VkDescriptorSetLayoutCreateInfo li={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,.bindingCount=2,.pBindings=bindings};
    VkDescriptorSetLayout dsl;CHECK(vkCreateDescriptorSetLayout(dev,&li,NULL,&dsl));
    VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1}};
    VkDescriptorPoolCreateInfo dpi={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,.maxSets=1,.poolSizeCount=2,.pPoolSizes=sizes};
    VkDescriptorPool dp;CHECK(vkCreateDescriptorPool(dev,&dpi,NULL,&dp));
    VkDescriptorSetAllocateInfo dai={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,.descriptorPool=dp,.descriptorSetCount=1,.pSetLayouts=&dsl};
    VkDescriptorSet ds;CHECK(vkAllocateDescriptorSets(dev,&dai,&ds));
    VkDescriptorImageInfo image_info={sampler,view,VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo buffer_info={pixels.buffer,0,pixel_bytes};
    VkWriteDescriptorSet writes[]={{.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=ds,.dstBinding=0,.descriptorCount=1,.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,.pImageInfo=&image_info},
        {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=ds,.dstBinding=1,.descriptorCount=1,.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.pBufferInfo=&buffer_info}};
    vkUpdateDescriptorSets(dev,2,writes,0,NULL);
    VkPushConstantRange output_offset={VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo pli={.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,.setLayoutCount=1,.pSetLayouts=&dsl,
        .pushConstantRangeCount=1,.pPushConstantRanges=&output_offset};
    VkPipelineLayout layout;CHECK(vkCreatePipelineLayout(dev,&pli,NULL,&layout));
    const uint32_t *code=bc_sample_comp;size_t code_size=sizeof bc_sample_comp;
    if(sign){code=bc_sample_signed_comp;code_size=sizeof bc_sample_signed_comp;}
    if(p.vtype==VK_IMAGE_VIEW_TYPE_3D){code=bc_sample_3d_comp;code_size=sizeof bc_sample_3d_comp;}
    if(p.vtype==VK_IMAGE_VIEW_TYPE_2D_ARRAY){code=bc_sample_array_comp;code_size=sizeof bc_sample_array_comp;}
    VkShaderModuleCreateInfo mi={.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,.codeSize=code_size,.pCode=code};
    VkShaderModule module;CHECK(vkCreateShaderModule(dev,&mi,NULL,&module));
    VkComputePipelineCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,.stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage=VK_SHADER_STAGE_COMPUTE_BIT,.module=module,.pName="main"},.layout=layout};
    VkPipeline pipeline;CHECK(vkCreateComputePipelines(dev,VK_NULL_HANDLE,1,&pi,NULL,&pipeline));
    VkCommandBufferBeginInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    RasterPatch render=raster?raster_patch(stand,BW,BH):(RasterPatch){0};
    CHECK(vkResetCommandBuffer(cb,0));CHECK(vkBeginCommandBuffer(cb,&bi));prepare(parent,&p);prepare(stand,&d);
    vkCmdCopyBufferToImage(cb,upload.buffer,parent.image,VK_IMAGE_LAYOUT_GENERAL,p.levels,full_rp);barrier();
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&ds,0,NULL);
    uint32_t pixel_offset=0;
    vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof pixel_offset,&pixel_offset);
    vkCmdDispatch(cb,(W+7)/8,(H+7)/8,slices);
    vkCmdCopyImageToBuffer(cb,parent.image,VK_IMAGE_LAYOUT_GENERAL,raw.buffer,p.levels,full_rp);
    vkCmdCopyImageToBuffer(cb,parent.image,VK_IMAGE_LAYOUT_GENERAL,scratch.buffer,1,&rp);barrier();
    vkCmdCopyBufferToImage(cb,scratch.buffer,stand.image,VK_IMAGE_LAYOUT_GENERAL,1,&rd);barrier();
    /* Modify only one block in the last selected slice, preserving all other slices. */
    VkBufferImageCopy patch=rd;patch.bufferOffset=image_bytes;patch.imageOffset.x=BW-1;patch.imageOffset.y=BH-1;
    patch.imageExtent.width=1;patch.imageExtent.height=1;patch.imageExtent.depth=1;
    if(p.vtype==VK_IMAGE_VIEW_TYPE_3D)patch.imageOffset.z=(int32_t)(first+n-1);
    else {patch.imageSubresource.baseArrayLayer=first+n-1;patch.imageSubresource.layerCount=1;}
    if(raster) record_raster_patch(render,BW,BH,bytes+image_bytes);
    else vkCmdCopyBufferToImage(cb,upload.buffer,stand.image,VK_IMAGE_LAYOUT_GENERAL,1,&patch);
    barrier();
    vkCmdCopyImageToBuffer(cb,stand.image,VK_IMAGE_LAYOUT_GENERAL,scratch.buffer,1,&rd);barrier();
    vkCmdCopyBufferToImage(cb,scratch.buffer,parent.image,VK_IMAGE_LAYOUT_GENERAL,1,&rp);barrier();
    vkCmdCopyImageToBuffer(cb,parent.image,VK_IMAGE_LAYOUT_GENERAL,raw.buffer,p.levels,final_rp);
    pixel_offset=PIXELS;
    vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof pixel_offset,&pixel_offset);
    vkCmdDispatch(cb,(W+7)/8,(H+7)/8,slices);
    VkMemoryBarrier host={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT,.dstAccessMask=VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,NULL,0,NULL);
    CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo sub={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cb};
    CHECK(vkQueueSubmit(queue,1,&sub,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
    int failed=0;
    unsigned mip_base=(unsigned)(full_rp[lv].bufferOffset/block_bytes);
    unsigned changed=mip_base+(first+n)*BW*BH-1;
    for(unsigned patched=0;patched<2;patched++){
        const char *stage=patched?"writeback":"upload";
        unsigned raw_errors=0,pixel_errors=0;
        int max_fetch_delta=0,max_linear_delta_twice=0;
        for(unsigned mip=0;mip<p.levels;mip++){
            unsigned begin=(unsigned)(full_rp[mip].bufferOffset/block_bytes);
            unsigned end=mip+1<p.levels?(unsigned)(full_rp[mip+1].bufferOffset/block_bytes):all_blocks;
            for(unsigned block=begin;block<end;block++){
                const uint8_t *expected=bytes+(patched&&block==changed?image_bytes:block*block_bytes);
                const uint8_t *received=(uint8_t*)raw.map+patched*image_bytes+block*block_bytes;
                if(!memcmp(received,expected,block_bytes)) continue;
                if(raw_errors++<8){
                    unsigned byte=0;
                    while(received[byte]==expected[byte]) byte++;
                    fprintf(stderr,"%s %s mip=%u block=%u byte=%u: expected=%02x observed=%02x\n",
                        label,stage,mip,block-begin,byte,expected[byte],received[byte]);
                }
            }
        }
        for(unsigned z=0;z<slices;z++)for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++){
            unsigned neighbor=x+1<W?x+1:x;
            unsigned block=mip_base+(z*BH+y/4)*BW+x/4;
            unsigned next_block=mip_base+(z*BH+y/4)*BW+neighbor/4;
            const uint8_t *encoded=bytes+(patched&&block==changed?image_bytes:block*block_bytes);
            const uint8_t *next=bytes+(patched&&next_block==changed?image_bytes:next_block*block_bytes);
            uint32_t packed=((uint32_t*)pixels.map)[patched*PIXELS+(z*H+y)*W+x];
            for(unsigned c=0;c<(sign?2u:1u);c++){
                int expected=c<channels?decode_pixel(encoded+c*8,x%4,y%4,sign):0;
                int expected_next=c<channels?decode_pixel(next+c*8,neighbor%4,y%4,sign):0;
                int observed=sign?(int)((packed>>(c*8))&255)-127:(int)packed;
                int linear=sign?(int)((packed>>(16+c*8))&255)-127:0;
                int fetch_delta=abs(observed-expected);
                int linear_delta_twice=sign?abs(2*linear-expected-expected_next):0;
                if(fetch_delta>max_fetch_delta) max_fetch_delta=fetch_delta;
                if(linear_delta_twice>max_linear_delta_twice) max_linear_delta_twice=linear_delta_twice;
                // Each decoded endpoint can differ by one code value. The signed
                // midpoint can add another half unit when rounded for readback.
                if(fetch_delta<=1 && linear_delta_twice<=3) continue;
                if(pixel_errors++<8)
                    fprintf(stderr,"%s %s mip=%u slice=%u pixel=(%u,%u) channel=%u expected=%d observed=%d linear=%.1f/%d\n",
                        label,stage,lv,z,x,y,c,expected,observed,(expected+expected_next)/2.0,linear);
            }
        }
        printf("%s %s %ux%u slices=%u mip=%u selected=%u+%u: %u blocks across %u mips, %u interpolated pixels, block mismatches=%u pixel mismatches=%u max fetch delta=%d max linear delta=%.1f\n",
            label,stage,W,H,slices,lv,first,n,all_blocks,p.levels,PIXELS,raw_errors,pixel_errors,max_fetch_delta,max_linear_delta_twice/2.0);
        failed|=raw_errors||pixel_errors;
    }
    if(raster){
        vkDestroyFramebuffer(dev,render.framebuffer,NULL);
        vkDestroyRenderPass(dev,render.pass,NULL);
        vkDestroyImageView(dev,render.view,NULL);
    }
    vkDestroyPipeline(dev,pipeline,NULL);vkDestroyShaderModule(dev,module,NULL);vkDestroyPipelineLayout(dev,layout,NULL);
    vkDestroyDescriptorPool(dev,dp,NULL);vkDestroyDescriptorSetLayout(dev,dsl,NULL);vkDestroySampler(dev,sampler,NULL);vkDestroyImageView(dev,view,NULL);
    free_buffer(pixels);free_buffer(raw);free_buffer(scratch);free_buffer(upload);free_image(stand);free_image(parent);
    return failed;
}

int main(int argc,char **argv){
    probe_open(argc,argv);
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.pApplicationName="nx2a-bc4-pixels",.apiVersion=VK_API_VERSION_1_2};
    VkInstanceCreateInfo ii={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    VkInstance instance;CHECK(vkCreateInstance(&ii,NULL,&instance));probe_load_instance(instance);
    uint32_t count=0;CHECK(vkEnumeratePhysicalDevices(instance,&count,NULL));assert(count);
    VkPhysicalDevice *devices=calloc(count,sizeof *devices);assert(devices);
    CHECK(vkEnumeratePhysicalDevices(instance,&count,devices));pd=devices[0];free(devices);
    VkPhysicalDeviceProperties props;vkGetPhysicalDeviceProperties(pd,&props);
    printf("BC4 pixel probe: %s\n",props.deviceName);probe_check_driver(pd);
    VkPhysicalDeviceFeatures features;vkGetPhysicalDeviceFeatures(pd,&features);
    if(!features.textureCompressionBC){fputs("BC texture compression is required for this test\n",stderr);return 1;}
    uint32_t nq=0;vkGetPhysicalDeviceQueueFamilyProperties(pd,&nq,NULL);
    VkQueueFamilyProperties *qs=calloc(nq,sizeof *qs);assert(qs);
    vkGetPhysicalDeviceQueueFamilyProperties(pd,&nq,qs);
    const VkQueueFlags required=VK_QUEUE_COMPUTE_BIT|VK_QUEUE_GRAPHICS_BIT;
    uint32_t qf=0;
    while(qf<nq&&(qs[qf].queueFlags&required)!=required)qf++;
    free(qs);assert(qf<nq);
    float priority=1.f;
    VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=qf,.queueCount=1,.pQueuePriorities=&priority};
    VkPhysicalDeviceFeatures enable={.textureCompressionBC=VK_TRUE};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi,.pEnabledFeatures=&enable};
    CHECK(vkCreateDevice(pd,&di,NULL,&dev));probe_load_device(dev);vkGetPhysicalDeviceMemoryProperties(pd,&memprops);
    VkQueue queue;vkGetDeviceQueue(dev,qf,0,&queue);
    VkCommandPoolCreateInfo pci={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,.queueFamilyIndex=qf};
    VkCommandPool pool;CHECK(vkCreateCommandPool(dev,&pci,NULL,&pool));
    VkCommandBufferAllocateInfo cai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
    CHECK(vkAllocateCommandBuffers(dev,&cai,&cb));
    int failed=run_case(queue,(vkimg_t){.w=262,.h=40,.d=1,.layers=1,.levels=1,.vtype=VK_IMAGE_VIEW_TYPE_2D,.nvn_format=0},0,0,1);
    vkimg_t volume={.w=32,.h=32,.d=32,.layers=1,.levels=6,.vtype=VK_IMAGE_VIEW_TYPE_3D,.nvn_format=0};
    for(unsigned lv=0;lv<6;lv++){
        unsigned depth=32>>lv;
        unsigned first=depth>2?1:0,n=depth>2?2:1;
        failed|=run_case(queue,volume,lv,first,n);
    }
    failed|=run_case(queue,(vkimg_t){.w=64,.h=64,.d=1,.layers=6,.levels=1,.vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY,.nvn_format=0},0,3,2);
    vkimg_t signed_shape={.w=16,.h=8,.d=1,.layers=1,.levels=1,.vtype=VK_IMAGE_VIEW_TYPE_2D,.nvn_format=BC4_SIGNED};
    failed|=run_case(queue,signed_shape,0,0,1);
    signed_shape.nvn_format=BC5_SIGNED;
    failed|=run_case(queue,signed_shape,0,0,1);
    vkDestroyCommandPool(dev,pool,NULL);vkDestroyDevice(dev,NULL);vkDestroyInstance(instance,NULL);
    return failed?1:0;
}
