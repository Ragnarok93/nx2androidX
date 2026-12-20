// One-shot opt-in Vulkan correctness probe. No guest data or replay objects.
// Run before recorder interception and before sharing the queue with workers.
#include "gfx_vk.h"
#include "gfx_vk_tsnc_model.h"
#include "tsnc_decode_comp.spv.h"
#include <math.h>
#include <string.h>

typedef struct {
    nx_tsnc_model model;
    float decoded[16][12];
    uint32_t bc1[4][2];
} tsnc_fixture;

_Static_assert(offsetof(tsnc_fixture,bc1)%8==0,"BC1 block alignment");

static void tsnc_fill(tsnc_fixture *data) {
    // Dense dyadic weights exercise all tiles, both activations and output padding.
    // Use memcpy across struct members, avoiding out-of-bounds float indexing.
    uint32_t state=17;
    for (size_t i=0;i<sizeof(data->model);i+=4) {
        state=state*1664525u+1013904223u;
        float f=((int)(state>>27)-16)/128.f;
        memcpy((unsigned char *)&data->model+i,&f,sizeof f);
    }
    memset(data->decoded,0xff,sizeof data->decoded);
    // Four 4x4 BC1 slices. Endpoint 1 is black. Use only exact endpoints.
    const uint16_t colors[]={0xf800,0x07e0,0x001f,0xffff};
    for (unsigned l=0;l<4;l++) {
        data->bc1[l][0]=colors[l];
        data->bc1[l][1]=0;
        for (unsigned i=0;i<16;i++)
            data->bc1[l][1]|=((i>>l)&1u)<<(2*i);
    }
}

static float tsnc_error(const tsnc_fixture *data) {
    float worst=0;
    for (unsigned i=0;i<16;i++) {
        float x[12]={0}, expected[12]={0};
        for (unsigned l=0;l<4;l++) {
            float value=(i&(1u<<l)) ? 0.f : 1.f;
            if (l<3) x[l*3+l]=value;
            else x[9]=x[10]=x[11]=value;
        }
        nx_tsnc_decode(&data->model,x,expected);
        for (unsigned j=0;j<12;j++) {
            float e=fabsf(data->decoded[i][j]-expected[j]);
            if (!isfinite(e)) return INFINITY;
            if (e>worst) worst=e;
        }
    }
    return worst;
}

static VkResult tsnc_alloc(VkMemoryRequirements req,VkMemoryPropertyFlags flags,VkDeviceMemory *out) {
    for (unsigned i=0;i<V.mem.memoryTypeCount;i++) {
        if (!(req.memoryTypeBits & (1u<<i)) ||
            (V.mem.memoryTypes[i].propertyFlags & flags)!=flags) continue;
        VkMemoryAllocateInfo ai={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,NULL,req.size,i};
        return vkAllocateMemory(V.dev,&ai,NULL,out);
    }
    return VK_ERROR_FEATURE_NOT_PRESENT;
}

int vk_tsnc_probe(void) {
    int passed=0;
    if (!V.has_bc || (V.bc_cpu_mask&1u)) {
        VKLOG("[tsnc] skipped, native BC1 unavailable or disabled");
        return 0;
    }
    VkFormat fmt=VK_FORMAT_BC1_RGB_UNORM_BLOCK;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(V.pd,fmt,&fp);
    VkFormatFeatureFlags features=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    if ((fp.optimalTilingFeatures&features)!=features) {
        VKLOG("[tsnc] skipped, BC1 sampling or transfer unavailable");
        return 0;
    }
    VkDevice dev=V.dev;
    VkBuffer buf=VK_NULL_HANDLE;
    VkDeviceMemory host=VK_NULL_HANDLE, pixels=VK_NULL_HANDLE;
    VkImage img=VK_NULL_HANDLE;
    VkImageView views[4]={0};
    VkSampler sampler=VK_NULL_HANDLE;
    VkDescriptorSetLayout dl=VK_NULL_HANDLE;
    VkDescriptorPool dp=VK_NULL_HANDLE;
    VkPipelineLayout layout=VK_NULL_HANDLE;
    VkShaderModule mod=VK_NULL_HANDLE;
    VkPipeline pipe=VK_NULL_HANDLE;
    VkCommandPool pool=VK_NULL_HANDLE;
    VkFence fence=VK_NULL_HANDLE;
    void *mapped=NULL;
    VkResult result;
// Creation failure leaves the output unspecified. Clear it before cleanup.
#define TSNC_CHECK(call,fail) do { result=(call); if (result!=VK_SUCCESS) { fail; \
    VKLOG("[tsnc] skipped at line %d, Vulkan result %d",__LINE__,result); goto cleanup; } } while (0)
#define TRY_TSNC(call) TSNC_CHECK(call,(void)0)
#define MAKE_TSNC(handle,call) TSNC_CHECK(call,handle=VK_NULL_HANDLE)
    VkBufferCreateInfo bc={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=sizeof(tsnc_fixture),
        .usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    MAKE_TSNC(buf,vkCreateBuffer(dev,&bc,NULL,&buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev,buf,&req);
    MAKE_TSNC(host,tsnc_alloc(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,&host));
    TRY_TSNC(vkBindBufferMemory(dev,buf,host,0));
    MAKE_TSNC(mapped,vkMapMemory(dev,host,0,VK_WHOLE_SIZE,0,&mapped));
    tsnc_fill(mapped);

    VkImageCreateInfo ic={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,
        .format=fmt,.extent={4,4,1},.mipLevels=1,.arrayLayers=4,.samples=VK_SAMPLE_COUNT_1_BIT,
        .usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT};
    MAKE_TSNC(img,vkCreateImage(dev,&ic,NULL,&img));
    vkGetImageMemoryRequirements(dev,img,&req);
    MAKE_TSNC(pixels,tsnc_alloc(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,&pixels));
    TRY_TSNC(vkBindImageMemory(dev,img,pixels,0));
    VkSamplerCreateInfo sc={.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    MAKE_TSNC(sampler,vkCreateSampler(dev,&sc,NULL,&sampler));
    VkDescriptorImageInfo images[4];
    for (unsigned i=0;i<4;i++) {
        VkImageViewCreateInfo vi={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=img,
            .viewType=VK_IMAGE_VIEW_TYPE_2D,.format=fmt,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,i,1}};
        MAKE_TSNC(views[i],vkCreateImageView(dev,&vi,NULL,&views[i]));
        images[i]=(VkDescriptorImageInfo){sampler,views[i],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    VkDescriptorSetLayoutBinding bindings[]={
        {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,4,VK_SHADER_STAGE_COMPUTE_BIT,NULL},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,NULL}};
    VkDescriptorSetLayoutCreateInfo dc={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,NULL,0,2,bindings};
    MAKE_TSNC(dl,vkCreateDescriptorSetLayout(dev,&dc,NULL,&dl));
    VkDescriptorPoolSize sizes[]={{bindings[0].descriptorType,4},{bindings[1].descriptorType,1}};
    VkDescriptorPoolCreateInfo pc={VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,NULL,0,1,2,sizes};
    MAKE_TSNC(dp,vkCreateDescriptorPool(dev,&pc,NULL,&dp));
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo sa={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,NULL,dp,1,&dl};
    TRY_TSNC(vkAllocateDescriptorSets(dev,&sa,&set));
    VkDescriptorBufferInfo storage={buf,0,offsetof(tsnc_fixture,bc1)};
    VkWriteDescriptorSet writes[]={
        {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=set,.descriptorCount=4,
         .descriptorType=bindings[0].descriptorType,.pImageInfo=images},
        {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=set,.dstBinding=1,.descriptorCount=1,
         .descriptorType=bindings[1].descriptorType,.pBufferInfo=&storage}};
    vkUpdateDescriptorSets(dev,2,writes,0,NULL);

    VkPushConstantRange range={VK_SHADER_STAGE_COMPUTE_BIT,0,8};
    VkPipelineLayoutCreateInfo lc={VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,NULL,0,1,&dl,1,&range};
    MAKE_TSNC(layout,vkCreatePipelineLayout(dev,&lc,NULL,&layout));
    VkShaderModuleCreateInfo mc={VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,NULL,0,
        sizeof(tsnc_decode_comp_spv),tsnc_decode_comp_spv};
    MAKE_TSNC(mod,vkCreateShaderModule(dev,&mc,NULL,&mod));
    VkComputePipelineCreateInfo ci={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage=VK_SHADER_STAGE_COMPUTE_BIT,.module=mod,.pName="main"},.layout=layout};
    MAKE_TSNC(pipe,vkCreateComputePipelines(dev,VK_NULL_HANDLE,1,&ci,NULL,&pipe));
    VkCommandPoolCreateInfo cp={VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,NULL,0,V.qf};
    MAKE_TSNC(pool,vkCreateCommandPool(dev,&cp,NULL,&pool));
    VkCommandBuffer cb;
    VkCommandBufferAllocateInfo ca={VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,NULL,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    TRY_TSNC(vkAllocateCommandBuffers(dev,&ca,&cb));
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    TRY_TSNC(vkBeginCommandBuffer(cb,&begin));
    VkImageMemoryBarrier barrier={.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .image=img,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,4}};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,1,&barrier);
    VkBufferImageCopy copy={.bufferOffset=offsetof(tsnc_fixture,bc1),
        .imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,4},.imageExtent={4,4,1}};
    vkCmdCopyBufferToImage(cb,buf,img,barrier.newLayout,1,&copy);
    barrier.oldLayout=barrier.newLayout;
    barrier.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,NULL,0,NULL,1,&barrier);
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);
    vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,NULL);
    const uint32_t extent[]={4,4};
    vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof extent,extent);
    vkCmdDispatch(cb,1,1,1);
    VkMemoryBarrier readback={VK_STRUCTURE_TYPE_MEMORY_BARRIER,NULL,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&readback,0,NULL,0,NULL);
    TRY_TSNC(vkEndCommandBuffer(cb));
    VkFenceCreateInfo fc={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    MAKE_TSNC(fence,vkCreateFence(dev,&fc,NULL,&fence));
    VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cb};
    TRY_TSNC(vkQueueSubmit(V.q,1,&submit,fence));
    result=vkWaitForFences(dev,1,&fence,VK_TRUE,2000000000ull);
    if (result!=VK_SUCCESS) {
        // A timed-out submission still owns every resource. Do not destroy
        // pending objects or force a global idle wait on a wedged driver.
        VKLOG("[RED] [tsnc] fence result %d, retaining probe until device teardown",result);
        return 0;
    }
    float error=tsnc_error(mapped);
    passed=error<=0.00001f;
    VKLOG("[tsnc] %s, 4 BC1 inputs, 16 texels, 9 outputs, max error %.8g",
          passed ? "pass" : "[RED] mismatch",error);
cleanup:
    if (fence) vkDestroyFence(dev,fence,NULL);
    if (pool) vkDestroyCommandPool(dev,pool,NULL);
    if (pipe) vkDestroyPipeline(dev,pipe,NULL);
    if (mod) vkDestroyShaderModule(dev,mod,NULL);
    if (layout) vkDestroyPipelineLayout(dev,layout,NULL);
    if (dp) vkDestroyDescriptorPool(dev,dp,NULL);
    if (dl) vkDestroyDescriptorSetLayout(dev,dl,NULL);
    for (unsigned i=0;i<4;i++) if (views[i]) vkDestroyImageView(dev,views[i],NULL);
    if (sampler) vkDestroySampler(dev,sampler,NULL);
    if (img) vkDestroyImage(dev,img,NULL);
    if (pixels) vkFreeMemory(dev,pixels,NULL);
    if (mapped) vkUnmapMemory(dev,host);
    if (buf) vkDestroyBuffer(dev,buf,NULL);
    if (host) vkFreeMemory(dev,host,NULL);
#undef MAKE_TSNC
#undef TRY_TSNC
#undef TSNC_CHECK
    return passed;
}
