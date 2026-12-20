// One-shot opt-in Vulkan correctness probe. No guest data or replay objects.
// Run before recorder interception and before sharing the queue with workers.
#include "gfx_vk.h"
#include "gfx_vk_tsnc_sample.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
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

#include "gfx_vk_tsnc_draw.h"

enum { TSNC_TILE=8, TSNC_TILES=3*15, TSNC_PIXELS=TSNC_TILE*TSNC_TILE*TSNC_TILES };
typedef struct {
    uint32_t w,h,x,y,tw,th,dst,inputs;
    float lod[4];
} tsnc_tile;
_Static_assert(sizeof(tsnc_tile)==48,"TSNC shader constants");

static unsigned tsnc_tiles(const nx_tsnc_bundle *b,tsnc_tile *tiles,unsigned *levels) {
    unsigned n=0;
    for (unsigned k=0;k<b->latent[0].count;k++) {
        const nx_tsnc_mip *m=&b->latent[0].mip[k];
        unsigned tw=m->width<TSNC_TILE ? m->width : TSNC_TILE;
        unsigned th=m->height<TSNC_TILE ? m->height : TSNC_TILE;
        for (unsigned i=0;i<3;i++) {
            levels[n]=k;
            tsnc_tile *t=tiles+n;
            *t=(tsnc_tile){.w=m->width,.h=m->height,.tw=tw,.th=th,
                .x=(m->width-tw)*i/2,.y=(m->height-th)*i/2,
                .dst=n*TSNC_TILE*TSNC_TILE*3,.inputs=TSNC_PIXELS*3};
            for (unsigned l=0;l<4;l++)
                t->lod[l]=((float)k/b->latent[0].count)*(b->latent[l].count-1);
            n++;
            if (tw==m->width && th==m->height) break;
            if (!i && m->width-tw<=1 && m->height-th<=1) i++;
        }
    }
    return n;
}

static int tsnc_compare(const nx_tsnc_bundle *b,const tsnc_tile *tiles,const unsigned *levels,unsigned n,
                        const float (*values)[12]) {
    float worst_input=0,worst_network=0,worst_output=0;
    unsigned samples=0;
    for (unsigned i=0;i<n;i++) {
        const tsnc_tile *t=&tiles[i];
        unsigned level=levels[i];
        for (unsigned y=0;y<t->th;y++) for (unsigned x=0;x<t->tw;x++) {
            unsigned idx=t->dst/3+y*t->tw+x;
            const float *actual=values[idx], *sample=values[TSNC_PIXELS+idx];
            float ref[12], from_gpu[12]={0}, from_cpu[12]={0};
            if (!nx_tsnc_sample(b,level,t->x+x,t->y+y,ref)) return 0;
            nx_tsnc_decode(&b->model,sample,from_gpu);
            nx_tsnc_decode(&b->model,ref,from_cpu);
            for (unsigned j=0;j<12;j++) {
                if (!isfinite(actual[j]) || !isfinite(sample[j]) ||
                    !isfinite(from_gpu[j]) || !isfinite(from_cpu[j])) return 0;
                worst_input=fmaxf(worst_input,fabsf(sample[j]-ref[j])*255.f);
                worst_network=fmaxf(worst_network,fabsf(actual[j]-from_gpu[j]));
                worst_output=fmaxf(worst_output,fabsf(actual[j]-from_cpu[j]));
            }
            samples++;
        }
    }
    // Compare inference independently of implementation-dependent BC rounding.
    int ok=worst_input<=2.001f && worst_network<=0.0001f;
    VKLOG("[tsnc] %s v%u fp%u mips=%u tiles=%u texels=%u max_input_u8=%g max_network=%g max_end_to_end=%g",
          ok ? "pass" : "[RED] mismatch",b->version,b->fp16?16:32,b->latent[0].count,
          n,samples,worst_input,worst_network,worst_output);
    return ok;
}

static int tsnc_run(const nx_tsnc_bundle *bundle) {
    tsnc_tile tiles[TSNC_TILES]={{.w=4,.h=4,.tw=4,.th=4}};
    unsigned levels[TSNC_TILES];
    unsigned tile_count=bundle ? tsnc_tiles(bundle,tiles,levels) : 1;
    size_t staging=bundle ? sizeof(nx_tsnc_model)+2*TSNC_PIXELS*12*sizeof(float) : offsetof(tsnc_fixture,bc1);
    const uint32_t first=2*TSNC_PIXELS*3;
    size_t query_start=staging;
    if (bundle) staging+=TSNC_QUERIES*sizeof(nx_tsnc_request);
    size_t output=(staging+(bundle ? bundle->latent_bytes : 32)+15)&~(size_t)15;
    size_t bytes=output+(bundle ? TSNC_OUTPUT_BYTES : 0);
    tsnc_draw draw={0};
    VkShaderStageFlags stages=VK_SHADER_STAGE_COMPUTE_BIT|(bundle ? VK_SHADER_STAGE_FRAGMENT_BIT : 0);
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
    VkDeviceMemory host=VK_NULL_HANDLE, pixels[4]={0};
    VkImage img[4]={0};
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
    VkBufferCreateInfo bc={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=bytes,
        .usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    MAKE_TSNC(buf,vkCreateBuffer(dev,&bc,NULL,&buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev,buf,&req);
    MAKE_TSNC(host,tsnc_alloc(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,&host));
    TRY_TSNC(vkBindBufferMemory(dev,buf,host,0));
    MAKE_TSNC(mapped,vkMapMemory(dev,host,0,VK_WHOLE_SIZE,0,&mapped));
    if (bundle) {
        memcpy(mapped,&bundle->model,sizeof bundle->model);
        memset((uint8_t *)mapped+sizeof bundle->model,0xff,staging-sizeof bundle->model);
        if (!tsnc_queries((nx_tsnc_request *)((uint8_t *)mapped+query_start),bundle->latent[0].count))
            goto cleanup;
    } else tsnc_fill(mapped);

    VkSamplerCreateInfo sc={.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .maxLod=14.f,.addressModeU=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,.addressModeV=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    MAKE_TSNC(sampler,vkCreateSampler(dev,&sc,NULL,&sampler));
    VkDescriptorImageInfo images[4];
    for (unsigned i=0;i<4;i++) {
        const nx_tsnc_surface *s=bundle ? &bundle->latent[i] : NULL;
        VkImageCreateInfo ic={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,
            .format=fmt,.extent={s?s->mip[0].width:4,s?s->mip[0].height:4,1},
            .mipLevels=s?s->count:1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,
            .usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT};
        MAKE_TSNC(img[i],vkCreateImage(dev,&ic,NULL,&img[i]));
        vkGetImageMemoryRequirements(dev,img[i],&req);
        MAKE_TSNC(pixels[i],tsnc_alloc(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,&pixels[i]));
        TRY_TSNC(vkBindImageMemory(dev,img[i],pixels[i],0));
        VkImageViewCreateInfo vi={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=img[i],
            .viewType=VK_IMAGE_VIEW_TYPE_2D,.format=fmt,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,ic.mipLevels,0,1}};
        MAKE_TSNC(views[i],vkCreateImageView(dev,&vi,NULL,&views[i]));
        images[i]=(VkDescriptorImageInfo){sampler,views[i],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    VkDescriptorSetLayoutBinding bindings[]={
        {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,4,stages,NULL},
        {1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,stages,NULL}};
    VkDescriptorSetLayoutCreateInfo dc={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,NULL,0,2,bindings};
    MAKE_TSNC(dl,vkCreateDescriptorSetLayout(dev,&dc,NULL,&dl));
    VkDescriptorPoolSize sizes[]={{bindings[0].descriptorType,4},{bindings[1].descriptorType,1}};
    VkDescriptorPoolCreateInfo pc={VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,NULL,0,1,2,sizes};
    MAKE_TSNC(dp,vkCreateDescriptorPool(dev,&pc,NULL,&dp));
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo sa={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,NULL,dp,1,&dl};
    TRY_TSNC(vkAllocateDescriptorSets(dev,&sa,&set));
    VkDescriptorBufferInfo storage={buf,0,staging};
    VkWriteDescriptorSet writes[]={
        {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=set,.descriptorCount=4,
         .descriptorType=bindings[0].descriptorType,.pImageInfo=images},
        {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=set,.dstBinding=1,.descriptorCount=1,
         .descriptorType=bindings[1].descriptorType,.pBufferInfo=&storage}};
    vkUpdateDescriptorSets(dev,2,writes,0,NULL);

    VkPushConstantRange range={stages,0,sizeof(tsnc_tile)};
    VkPipelineLayoutCreateInfo lc={VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,NULL,0,1,&dl,1,&range};
    MAKE_TSNC(layout,vkCreatePipelineLayout(dev,&lc,NULL,&layout));
    VkShaderModuleCreateInfo mc={VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,NULL,0,
        sizeof(tsnc_decode_comp_spv),tsnc_decode_comp_spv};
    MAKE_TSNC(mod,vkCreateShaderModule(dev,&mc,NULL,&mod));
    VkComputePipelineCreateInfo ci={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage=VK_SHADER_STAGE_COMPUTE_BIT,.module=mod,.pName="main"},.layout=layout};
    MAKE_TSNC(pipe,vkCreateComputePipelines(dev,VK_NULL_HANDLE,1,&ci,NULL,&pipe));
    if (bundle) TRY_TSNC(tsnc_draw_create(dev,layout,&draw));
    VkCommandPoolCreateInfo cp={VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,NULL,0,V.qf};
    MAKE_TSNC(pool,vkCreateCommandPool(dev,&cp,NULL,&pool));
    VkCommandBuffer cb;
    VkCommandBufferAllocateInfo ca={VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,NULL,pool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    TRY_TSNC(vkAllocateCommandBuffers(dev,&ca,&cb));
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    TRY_TSNC(vkBeginCommandBuffer(cb,&begin));
    size_t offset=staging;
    for (unsigned i=0;i<4;i++) {
        unsigned levels=bundle ? bundle->latent[i].count : 1;
        VkImageMemoryBarrier barrier={.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
            .image=img[i],.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,levels,0,1}};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,1,&barrier);
        VkBufferImageCopy regions[15];
        for (unsigned k=0;k<levels;k++) {
            const nx_tsnc_mip *m=bundle ? &bundle->latent[i].mip[k] : NULL;
            regions[k]=(VkBufferImageCopy){.bufferOffset=offset,
                .imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,k,0,1},
                .imageExtent={m?m->width:4,m?m->height:4,1}};
            if (m) memcpy((uint8_t *)mapped+offset,m->data,m->size);
            offset+=m?m->size:8;
        }
        vkCmdCopyBufferToImage(cb,buf,img[i],barrier.newLayout,levels,regions);
        barrier.oldLayout=barrier.newLayout;
        barrier.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|(bundle ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : 0),0,0,NULL,0,NULL,1,&barrier);
    }
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);
    vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,NULL);
    for (unsigned i=0;i<tile_count;i++) {
        vkCmdPushConstants(cb,layout,stages,0,sizeof tiles[i],&tiles[i]);
        vkCmdDispatch(cb,1,1,1);
    }
    if (bundle) tsnc_draw_record(&draw,cb,layout,set,buf,output,first);
    VkMemoryBarrier readback={VK_STRUCTURE_TYPE_MEMORY_BARRIER,NULL,
        VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&readback,0,NULL,0,NULL);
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
    if (bundle) {
        const uint8_t *values=(uint8_t *)mapped+sizeof(nx_tsnc_model);
        passed=tsnc_compare(bundle,tiles,levels,tile_count,(const float (*)[12])values);
        passed&=tsnc_filter_compare(bundle,(const nx_tsnc_request *)((uint8_t *)mapped+query_start),
                                    (const float *)((uint8_t *)mapped+output));
    } else {
        float error=tsnc_error(mapped);
        passed=error<=0.00001f;
        VKLOG("[tsnc] %s, 4 BC1 inputs, 16 texels, 9 outputs, max error %.8g",
              passed ? "pass" : "[RED] mismatch",error);
    }
cleanup:
    if (fence) vkDestroyFence(dev,fence,NULL);
    if (pool) vkDestroyCommandPool(dev,pool,NULL);
    tsnc_draw_destroy(dev,&draw);
    if (pipe) vkDestroyPipeline(dev,pipe,NULL);
    if (mod) vkDestroyShaderModule(dev,mod,NULL);
    if (layout) vkDestroyPipelineLayout(dev,layout,NULL);
    if (dp) vkDestroyDescriptorPool(dev,dp,NULL);
    if (dl) vkDestroyDescriptorSetLayout(dev,dl,NULL);
    for (unsigned i=0;i<4;i++) if (views[i]) vkDestroyImageView(dev,views[i],NULL);
    if (sampler) vkDestroySampler(dev,sampler,NULL);
    for (unsigned i=0;i<4;i++) {
        if (img[i]) vkDestroyImage(dev,img[i],NULL);
        if (pixels[i]) vkFreeMemory(dev,pixels[i],NULL);
    }
    if (mapped) vkUnmapMemory(dev,host);
    if (buf) vkDestroyBuffer(dev,buf,NULL);
    if (host) vkFreeMemory(dev,host,NULL);
#undef MAKE_TSNC
#undef TRY_TSNC
#undef TSNC_CHECK
    return passed;
}

// Read a bounded, immutable test bundle only when explicitly requested.
int vk_tsnc_probe(void) {
    const char *file=getenv("DM_VK_TSNC_FILE");
    if (!file || !*file) return tsnc_run(NULL);
    int fd=open(file,O_RDONLY|O_CLOEXEC|O_NONBLOCK);
    struct stat st;
    if (fd<0 || fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_size<=0 || st.st_size>128*1024*1024) {
        if (fd>=0) close(fd);
        VKLOG("[tsnc] skipped, invalid file or size");
        return 0;
    }
    size_t n=(size_t)st.st_size;
    const uint8_t *p=mmap(NULL,n,PROT_READ,MAP_PRIVATE,fd,0);
    close(fd);
    if (p==MAP_FAILED) { VKLOG("[tsnc] skipped, unable to map bundle"); return 0; }
    nx_tsnc_bundle b;
    int ok=nx_tsnc_read(p,n,&b);
    if (ok) ok=tsnc_run(&b);
    else VKLOG("[tsnc] skipped, unsupported or malformed bundle");
    munmap((void *)p,n);
    return ok;
}
