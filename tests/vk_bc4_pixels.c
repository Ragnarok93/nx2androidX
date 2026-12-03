/* Real Vulkan BC4 stand-in transfer + sampled-pixel regression.
 * The driver executes all transfers and sampling. bc_region is extracted
 * from the runtime; initialization, allocation and synchronization belong
 * to this isolated probe, not the full Android replay. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "bc_sample.comp.h"
#define CHECK(call) do { VkResult r=(call); if(r!=VK_SUCCESS){fprintf(stderr,"%s: %d\n",#call,r);exit(1);} } while(0)
enum { W=262,H=40,BW=66,BH=10,BYTES=BW*BH*8,PIXELS=W*H };
typedef struct {unsigned bpb,bw,bh,compressed,dec;} vkfmt_t;
static const vkfmt_t formats[]={{8,4,4,1,0},{8,1,1,0,0}};
static const vkfmt_t *vk_fmt(int f){return f>=0&&f<2?formats+f:NULL;}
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
static Image image(VkFormat format,uint32_t w,uint32_t h,VkImageUsageFlags usage){
    Image i={0};
    VkImageFormatProperties limits;
    CHECK(vkGetPhysicalDeviceImageFormatProperties(pd,format,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,usage,0,&limits));
    assert(w<=limits.maxExtent.width&&h<=limits.maxExtent.height);
    VkImageCreateInfo ci={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,.format=format,.extent={w,h,1},
        .mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,.tiling=VK_IMAGE_TILING_OPTIMAL,.usage=usage,
        .sharingMode=VK_SHARING_MODE_EXCLUSIVE,.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED};
    CHECK(vkCreateImage(dev,&ci,NULL,&i.image));
    VkMemoryRequirements mr;vkGetImageMemoryRequirements(dev,i.image,&mr);
    VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=mr.size,.memoryTypeIndex=memory_type(mr.memoryTypeBits,0)};
    CHECK(vkAllocateMemory(dev,&ai,NULL,&i.memory));CHECK(vkBindImageMemory(dev,i.image,i.memory,0));return i;
}
static void prepare(Image i){
    VkImageMemoryBarrier b={.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout=VK_IMAGE_LAYOUT_UNDEFINED,.newLayout=VK_IMAGE_LAYOUT_GENERAL,.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.image=i.image,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,1,&b);
}
static void barrier(void){
    VkMemoryBarrier b={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT,
        .dstAccessMask=VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,NULL,0,NULL);
}
static void free_buffer(Buffer b){if(b.map)vkUnmapMemory(dev,b.memory);vkDestroyBuffer(dev,b.buffer,NULL);vkFreeMemory(dev,b.memory,NULL);}
static void free_image(Image i){vkDestroyImage(dev,i.image,NULL);vkFreeMemory(dev,i.memory,NULL);}
static unsigned value(unsigned block){return 32+block%160;}
int main(void){
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.pApplicationName="nx2a-bc4-pixels",.apiVersion=VK_API_VERSION_1_1};
    VkInstanceCreateInfo ii={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    VkInstance instance;CHECK(vkCreateInstance(&ii,NULL,&instance));
    uint32_t count=0;CHECK(vkEnumeratePhysicalDevices(instance,&count,NULL));assert(count);
    VkPhysicalDevice *devices=calloc(count,sizeof *devices);assert(devices);
    CHECK(vkEnumeratePhysicalDevices(instance,&count,devices));pd=devices[0];free(devices);
    VkPhysicalDeviceProperties props;vkGetPhysicalDeviceProperties(pd,&props);
    printf("BC4 pixel probe: %s\n",props.deviceName);
    VkPhysicalDeviceFeatures features;vkGetPhysicalDeviceFeatures(pd,&features);
    if(!features.textureCompressionBC){fputs("BC texture compression is required for this test\n",stderr);return 1;}
    uint32_t nq=0;vkGetPhysicalDeviceQueueFamilyProperties(pd,&nq,NULL);
    VkQueueFamilyProperties *qs=calloc(nq,sizeof *qs);assert(qs);
    vkGetPhysicalDeviceQueueFamilyProperties(pd,&nq,qs);
    uint32_t qf=0;while(qf<nq&&!(qs[qf].queueFlags&VK_QUEUE_COMPUTE_BIT))qf++;free(qs);assert(qf<nq);
    float priority=1.f;
    VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=qf,.queueCount=1,.pQueuePriorities=&priority};
    VkPhysicalDeviceFeatures enable={.textureCompressionBC=VK_TRUE};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi,.pEnabledFeatures=&enable};
    CHECK(vkCreateDevice(pd,&di,NULL,&dev));vkGetPhysicalDeviceMemoryProperties(pd,&memprops);
    VkQueue queue;vkGetDeviceQueue(dev,qf,0,&queue);
    VkCommandPoolCreateInfo pci={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=qf};
    VkCommandPool pool;CHECK(vkCreateCommandPool(dev,&pci,NULL,&pool));
    VkCommandBufferAllocateInfo cai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
    CHECK(vkAllocateCommandBuffers(dev,&cai,&cb));
    const VkImageUsageFlags transfer=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Image parent=image(VK_FORMAT_BC4_UNORM_BLOCK,W,H,transfer|VK_IMAGE_USAGE_SAMPLED_BIT);
    Image stand=image(VK_FORMAT_R16G16B16A16_UINT,BW,BH,transfer);
    Buffer upload=buffer(BYTES+8,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,1);
    Buffer scratch=buffer(BYTES,VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT,0);
    Buffer raw=buffer(BYTES,VK_BUFFER_USAGE_TRANSFER_DST_BIT,1);
    Buffer pixels=buffer(PIXELS*sizeof(uint32_t),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,1);
    uint8_t *bytes=upload.map;memset(bytes,0,BYTES+8);
    for(unsigned i=0;i<BW*BH;i++)bytes[i*8]=bytes[i*8+1]=(uint8_t)value(i);
    bytes[BYTES]=bytes[BYTES+1]=201;
    memset(raw.map,0,BYTES);memset(pixels.map,0,PIXELS*sizeof(uint32_t));
    vkimg_t p={.w=W,.h=H,.d=1,.layers=1,.levels=1,.vtype=VK_IMAGE_VIEW_TYPE_2D,.nvn_format=0};
    vkimg_t d={.bc_of=&p,.w=BW,.h=BH,.d=1,.layers=1,.levels=1,.vtype=VK_IMAGE_VIEW_TYPE_2D,.nvn_format=1};
    VkBufferImageCopy rd,rp;VkDeviceSize size;
    assert(bc_region(&d,0,0,1,&rd,&rp,&size)&&size==BYTES);
    VkImageViewCreateInfo vi={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=parent.image,.viewType=VK_IMAGE_VIEW_TYPE_2D,.format=VK_FORMAT_BC4_UNORM_BLOCK,
        .subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
    VkImageView view;CHECK(vkCreateImageView(dev,&vi,NULL,&view));
    VkSamplerCreateInfo si={.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,.magFilter=VK_FILTER_NEAREST,.minFilter=VK_FILTER_NEAREST,.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST,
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
    VkDescriptorBufferInfo buffer_info={pixels.buffer,0,PIXELS*sizeof(uint32_t)};
    VkWriteDescriptorSet writes[]={{.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=ds,.dstBinding=0,.descriptorCount=1,.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,.pImageInfo=&image_info},
        {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=ds,.dstBinding=1,.descriptorCount=1,.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.pBufferInfo=&buffer_info}};
    vkUpdateDescriptorSets(dev,2,writes,0,NULL);
    VkPipelineLayoutCreateInfo pli={.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,.setLayoutCount=1,.pSetLayouts=&dsl};
    VkPipelineLayout layout;CHECK(vkCreatePipelineLayout(dev,&pli,NULL,&layout));
    VkShaderModuleCreateInfo mi={.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,.codeSize=sizeof bc_sample_comp,.pCode=bc_sample_comp};
    VkShaderModule module;CHECK(vkCreateShaderModule(dev,&mi,NULL,&module));
    VkComputePipelineCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,.stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage=VK_SHADER_STAGE_COMPUTE_BIT,.module=module,.pName="main"},.layout=layout};
    VkPipeline pipeline;CHECK(vkCreateComputePipelines(dev,VK_NULL_HANDLE,1,&pi,NULL,&pipeline));
    VkCommandBufferBeginInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(cb,&bi));prepare(parent);prepare(stand);
    vkCmdCopyBufferToImage(cb,upload.buffer,parent.image,VK_IMAGE_LAYOUT_GENERAL,1,&rp);barrier();
    vkCmdCopyImageToBuffer(cb,parent.image,VK_IMAGE_LAYOUT_GENERAL,scratch.buffer,1,&rp);barrier();
    vkCmdCopyBufferToImage(cb,scratch.buffer,stand.image,VK_IMAGE_LAYOUT_GENERAL,1,&rd);barrier();
    /* Modify only the right/bottom edge block, preserving every other block. */
    VkBufferImageCopy patch=rd;patch.bufferOffset=BYTES;patch.imageOffset.x=BW-1;patch.imageOffset.y=BH-1;patch.imageExtent.width=1;patch.imageExtent.height=1;
    vkCmdCopyBufferToImage(cb,upload.buffer,stand.image,VK_IMAGE_LAYOUT_GENERAL,1,&patch);barrier();
    vkCmdCopyImageToBuffer(cb,stand.image,VK_IMAGE_LAYOUT_GENERAL,scratch.buffer,1,&rd);barrier();
    vkCmdCopyBufferToImage(cb,scratch.buffer,parent.image,VK_IMAGE_LAYOUT_GENERAL,1,&rp);barrier();
    vkCmdCopyImageToBuffer(cb,parent.image,VK_IMAGE_LAYOUT_GENERAL,raw.buffer,1,&rp);
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&ds,0,NULL);
    vkCmdDispatch(cb,(W+7)/8,(H+7)/8,1);
    VkMemoryBarrier host={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_SHADER_WRITE_BIT,.dstAccessMask=VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,NULL,0,NULL);
    CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo sub={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cb};
    CHECK(vkQueueSubmit(queue,1,&sub,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
    unsigned raw_errors=0,pixel_errors=0;
    for(unsigned block=0;block<BW*BH;block++){
        const uint8_t *expected=bytes+(block==BW*BH-1?BYTES:block*8);
        if(memcmp((uint8_t*)raw.map+block*8,expected,8))raw_errors++;
    }
    for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++){
        unsigned block=(y/4)*BW+x/4;
        unsigned expected=block==BW*BH-1?201:value(block);
        uint32_t observed=((uint32_t*)pixels.map)[y*W+x];
        if(observed!=expected)pixel_errors++;
    }
    printf("BC4 %ux%u: %u blocks, %u pixels, block mismatches=%u pixel mismatches=%u\n",W,H,BW*BH,PIXELS,raw_errors,pixel_errors);
    vkDestroyPipeline(dev,pipeline,NULL);vkDestroyShaderModule(dev,module,NULL);vkDestroyPipelineLayout(dev,layout,NULL);
    vkDestroyDescriptorPool(dev,dp,NULL);vkDestroyDescriptorSetLayout(dev,dsl,NULL);vkDestroySampler(dev,sampler,NULL);vkDestroyImageView(dev,view,NULL);
    free_buffer(pixels);free_buffer(raw);free_buffer(scratch);free_buffer(upload);free_image(stand);free_image(parent);
    vkDestroyCommandPool(dev,pool,NULL);vkDestroyDevice(dev,NULL);vkDestroyInstance(instance,NULL);
    return raw_errors||pixel_errors?1:0;
}
