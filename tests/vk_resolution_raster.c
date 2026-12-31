// Real Vulkan regression using extracted production allocation and raster code.
// Tests physical memory requirements, mapped viewport/scissor, depth, and
// logical-coordinate sampling into a native-size image. No Android device
// or game bundle is required; this does not validate the full NVN replay.
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <vulkan/vulkan.h>
#include "nvn_obj.h"
#include "gfx_vk_resolution_budget.h"
#include "gfx_vk_resolution_restore.h"
#include "gfx_vk_resolution_draw.h"
#include "gfx_vk_resolution_extent.h"
#include "gfx_vk_resolution_storage_format.h"
#include "rs_types.inc"
#include "producer.vert.h"
#include "slope.vert.h"
#include "producer.frag.h"
#include "consumer.frag.h"
#include "stencil.frag.h"
#include "gfx_vk_view_usage.h"
#include "rs_stencil_swizzle.inc"
#define CHECK(x) do {VkResult r=(x);if(r!=VK_SUCCESS){fprintf(stderr,"%s: %d\n",#x,r);exit(1);}}while(0)
static struct {VkPhysicalDevice pd;VkDevice dev;VkPhysicalDeviceProperties props;VkPhysicalDeviceMemoryProperties mem;VkPipelineCache pcache;int has_dynrender,has_vertex_layer,has_gs;} V;
static int vk_sub_open(void){return 1;}
// Match the production allocator's format contract, not just its flags.
typedef struct {int compressed,is_int,dec,depth,stencil; VkFormat vk;} vkfmt_t;
static const vkfmt_t *vk_fmt(int fmt) {
    static const vkfmt_t rgba8={.vk=VK_FORMAT_R8G8B8A8_UNORM},
        srgb={.vk=VK_FORMAT_R8G8B8A8_SRGB},
        packed={.vk=VK_FORMAT_B10G11R11_UFLOAT_PACK32},
        red={.vk=VK_FORMAT_R32_SFLOAT},
        rgba16={.vk=VK_FORMAT_R16G16B16A16_SFLOAT},
        rgba32={.vk=VK_FORMAT_R32G32B32A32_SFLOAT},
        depth={.vk=VK_FORMAT_D32_SFLOAT};
    switch(fmt) {
    case NVN_FORMAT_RGBA8:return &rgba8;
    case NVN_FORMAT_RGBA8_SRGB:return &srgb;
    case NVN_FORMAT_R11G11B10F:return &packed;
    case NVN_FORMAT_R32F:return &red;
    case NVN_FORMAT_RGBA16F:return &rgba16;
    case NVN_FORMAT_RGBA32F:return &rgba32;
    case NVN_FORMAT_DEPTH32F:return &depth;
    case NVN_FORMAT_DEPTH24_STENCIL8: { static const vkfmt_t zs={.depth=1,.stencil=1,.vk=VK_FORMAT_D24_UNORM_S8_UINT}; return &zs; }
    case NVN_FORMAT_DEPTH32F_STENCIL8: { static const vkfmt_t zs={.depth=1,.stencil=1,.vk=VK_FORMAT_D32_SFLOAT_S8_UINT}; return &zs; }
    default:return NULL;
    }
}
// This isolated probe allocates dedicated VkDeviceMemory only. The real
// destructor also supports Android's shared slots; an unexpected slot in
// this fixture is a failure, not an invitation to silently skip cleanup.
void img_sub_free_(void *slot) {
    (void)slot;
    fputs("unexpected Android image suballocation in dedicated raster probe\n", stderr);
    abort();
}
#include "rs_alloc.inc"
static struct {vkimg_t *im;uint32_t w,h,layers;VkFormat fmt;} P_att[9];
static VkRenderingInfo P_ri;
static nx_rs_raster g_rs_raster;
static int g_rs_pass_scaled,g_lower_left,g_flipy;
static struct {uint32_t pass_w,pass_h;int sc_set;p_scissor sc;VkPipeline bound_pipe;int ncol;uint32_t cfmt[8],dfmt,samples;} S;
#include "rs_raster.inc"
enum {OUT_W=1920,OUT_H=1080};
static VkQueue queue;
static VkCommandBuffer cb;
static VkCommandPool cmdpool;
static VkBuffer host;
static VkDeviceMemory hostmem;
static uint8_t *mapped;
static VkDescriptorSetLayout dsl;
static VkDescriptorPool pool;
static VkDescriptorSet ds;
static VkSampler sampler;
static VkPipelineLayout layout;
static VkPipeline depth_prepass,producer,consumer;
static const VkFormat colorfmt=VK_FORMAT_R8G8B8A8_UNORM,depthfmt=VK_FORMAT_D32_SFLOAT;
static void memory_barrier(void) {
    VkMemoryBarrier b={VK_STRUCTURE_TYPE_MEMORY_BARRIER,NULL,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,NULL,0,NULL);
}
enum { LRZ_CORNER=32 };
static int g_lrz_touch;
static void vk_img_barrier_all(VkCommandBuffer cmd) { assert(cmd==cb); memory_barrier(); }
#include "rs_touch.inc"
static vk_rs_variant *physical(vkimg_t *im,VkFormat fmt,VkImageAspectFlags aspect,
                               uint32_t lw,uint32_t lh,uint32_t w,uint32_t h) {
    VkImageUsageFlags usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|
        (aspect==VK_IMAGE_ASPECT_COLOR_BIT?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    const int nvn_format=aspect==VK_IMAGE_ASPECT_COLOR_BIT?NVN_FORMAT_RGBA8:NVN_FORMAT_DEPTH32F;
    assert(vk_fmt(nvn_format)->vk==fmt);
    *im=(vkimg_t){.usage=usage,.fmt=fmt,.nvn_format=nvn_format,.aspect=aspect,.w=lw,.h=lh,.d=1,.layers=1,.levels=1,.samples=1,
        .target=NVN_TEXTURE_TARGET_2D,.pool=1,.layout=VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageCreateInfo ci={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,NULL,0,VK_IMAGE_TYPE_2D,fmt,{lw,lh,1},1,1,VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL,usage,VK_SHARING_MODE_EXCLUSIVE,0,NULL,VK_IMAGE_LAYOUT_UNDEFINED};
    CHECK(vkCreateImage(V.dev,&ci,NULL,&im->img));
    vk_rs_variant *v=vk_rs_variant_create(im,w,h);
    vkDestroyImage(V.dev,im->img,NULL);
    assert(v && v->native_bytes && v->physical_w==w && v->physical_h==h);
    if(w<lw)assert(v->bytes<v->native_bytes);
    else if(w>lw)assert(v->bytes>v->native_bytes);
    else assert(v->bytes==v->native_bytes);
    im->img=v->image;im->mem=v->memory;im->rs_backing=v;
    return v;
}
static void prepare(vk_rs_variant *v) {
    VkImageMemoryBarrier b={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,NULL,0,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,v->image,{v->aspect,0,1,0,1}};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,NULL,0,NULL,1,&b);
    v->layout=VK_IMAGE_LAYOUT_GENERAL;
}
static VkShaderModule module(const uint32_t *p,size_t n) {
    VkShaderModuleCreateInfo ci={VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,NULL,0,n,p};
    VkShaderModule m;CHECK(vkCreateShaderModule(V.dev,&ci,NULL,&m));return m;
}
static VkPipeline raster_pipeline(int depth,const uint32_t *words,size_t size,
                                  int slope,int write_depth,VkCompareOp compare) {
    VkShaderModule vs=slope?module(slope_vert,sizeof slope_vert):module(producer_vert,sizeof producer_vert);
    VkShaderModule fs=words?module(words,size):VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo st[2]={{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,NULL,0,VK_SHADER_STAGE_VERTEX_BIT,vs,"main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,NULL,0,VK_SHADER_STAGE_FRAGMENT_BIT,fs,"main"}};
    VkPipelineVertexInputStateCreateInfo vi={VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia={VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,NULL,0,VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp={VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,NULL,0,1,NULL,1,NULL};
    VkPipelineRasterizationStateCreateInfo rs={VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,NULL,0,0,0,VK_POLYGON_MODE_FILL,VK_CULL_MODE_NONE,VK_FRONT_FACE_COUNTER_CLOCKWISE,0,0,0,0,1};
    VkPipelineMultisampleStateCreateInfo ms={VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,NULL,0,VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo dz={VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,NULL,0,depth,write_depth,compare};
    VkPipelineColorBlendAttachmentState att={.colorWriteMask=15};
    VkPipelineColorBlendStateCreateInfo bl={VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,NULL,0,0,VK_LOGIC_OP_COPY,words?1:0,words?&att:NULL};
    VkDynamicState states[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn={VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,NULL,0,2,states};
    VkPipelineRenderingCreateInfo render={VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,NULL,0,words?1:0,words?&colorfmt:NULL,depth?depthfmt:VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo ci={VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,&render,0,words?2:1,st,&vi,&ia,NULL,&vp,&rs,&ms,&dz,&bl,&dyn,layout};
    VkPipeline p;CHECK(vkCreateGraphicsPipelines(V.dev,VK_NULL_HANDLE,1,&ci,NULL,&p));
    vkDestroyShaderModule(V.dev,vs,NULL);vkDestroyShaderModule(V.dev,fs,NULL);return p;
}
static VkPipeline pipeline(int depth,const uint32_t *words,size_t size) {
    return raster_pipeline(depth,words,size,0,depth && !words,words?VK_COMPARE_OP_EQUAL:VK_COMPARE_OP_LESS);
}
static void setup(uint32_t qf) {
    VkCommandPoolCreateInfo cp={VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,NULL,VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,qf};
    CHECK(vkCreateCommandPool(V.dev,&cp,NULL,&cmdpool));
    VkCommandBufferAllocateInfo ca={VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,NULL,cmdpool,VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    CHECK(vkAllocateCommandBuffers(V.dev,&ca,&cb));
    VkBufferCreateInfo bi={VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,NULL,0,(OUT_W*OUT_H+2*3840*2160)*4,VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT,VK_SHARING_MODE_EXCLUSIVE};
    CHECK(vkCreateBuffer(V.dev,&bi,NULL,&host));VkMemoryRequirements mr;vkGetBufferMemoryRequirements(V.dev,host,&mr);
    uint32_t mt=vk_mem_type(mr.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,0);assert(mt!=UINT32_MAX);
    VkMemoryAllocateInfo ma={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,NULL,mr.size,mt};
    CHECK(vkAllocateMemory(V.dev,&ma,NULL,&hostmem));CHECK(vkBindBufferMemory(V.dev,host,hostmem,0));
    CHECK(vkMapMemory(V.dev,hostmem,0,VK_WHOLE_SIZE,0,(void **)&mapped));
    VkDescriptorSetLayoutBinding b={0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo sl={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,NULL,0,1,&b};
    CHECK(vkCreateDescriptorSetLayout(V.dev,&sl,NULL,&dsl));
    VkDescriptorPoolSize ps={VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1};
    VkDescriptorPoolCreateInfo pi={VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,NULL,0,1,1,&ps};CHECK(vkCreateDescriptorPool(V.dev,&pi,NULL,&pool));
    VkDescriptorSetAllocateInfo da={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,NULL,pool,1,&dsl};CHECK(vkAllocateDescriptorSets(V.dev,&da,&ds));
    VkPushConstantRange pc={VK_SHADER_STAGE_FRAGMENT_BIT,0,2*sizeof(float)};
    VkPipelineLayoutCreateInfo pl={VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,NULL,0,1,&dsl,1,&pc};CHECK(vkCreatePipelineLayout(V.dev,&pl,NULL,&layout));
    VkSamplerCreateInfo si={VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,NULL,0,VK_FILTER_NEAREST,VK_FILTER_NEAREST,VK_SAMPLER_MIPMAP_MODE_NEAREST,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    CHECK(vkCreateSampler(V.dev,&si,NULL,&sampler));
    depth_prepass=pipeline(1,NULL,0);producer=pipeline(1,producer_frag,sizeof producer_frag);consumer=pipeline(0,consumer_frag,sizeof consumer_frag);
}
static void run(unsigned W,unsigned H,unsigned pct) {
    nx_rs_raster planned;
    uint32_t w=W,h=H;
    if (pct!=100) {
        assert(nx_rs_choose_extent(&planned,W,H,pct,3840,2160));
        w=planned.pw;h=planned.ph;
        assert(fabsf(planned.scale*100-pct)<=2.501f);
    }
    if (W==1280 || pct==200 || pct==75) assert(w*100==W*pct && h*100==H*pct);
    vkimg_t first_col,col,dep,out;
    vk_rs_variant *o=physical(&out,colorfmt,VK_IMAGE_ASPECT_COLOR_BIT,OUT_W,OUT_H,OUT_W,OUT_H);
    vk_rs_variant *first=physical(&first_col,colorfmt,VK_IMAGE_ASPECT_COLOR_BIT,W,H,w,h);
    vk_rs_variant *c=physical(&col,colorfmt,VK_IMAGE_ASPECT_COLOR_BIT,W,H,w,h);
    vk_rs_variant *d=physical(&dep,depthfmt,VK_IMAGE_ASPECT_DEPTH_BIT,W,H,w,h);
    VkDescriptorImageInfo di={sampler,c->view,VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,ds,0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&di};
    vkUpdateDescriptorSets(V.dev,1,&wr,0,NULL);
    CHECK(vkResetCommandBuffer(cb,0));VkCommandBufferBeginInfo begin={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,NULL,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(cb,&begin));prepare(first);prepare(c);prepare(d);prepare(o);
    VkRenderingAttachmentInfo ca={VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,NULL,first->view,VK_IMAGE_LAYOUT_GENERAL,0,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED,
        VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,.clearValue.color={{0,0,1,1}}};
    VkRenderingAttachmentInfo da={VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,NULL,d->view,VK_IMAGE_LAYOUT_GENERAL,0,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED,
        VK_ATTACHMENT_LOAD_OP_CLEAR,VK_ATTACHMENT_STORE_OP_STORE,.clearValue.depthStencil={.625f,0}};
    memset(P_att,0,sizeof P_att);
    P_att[8].im=&dep;P_att[8].w=W;P_att[8].h=H;P_att[8].layers=1;P_att[8].fmt=depthfmt;
    P_ri=(VkRenderingInfo){VK_STRUCTURE_TYPE_RENDERING_INFO,NULL,0,{{0,0},{W,H}},1,0,0,NULL,&da,NULL};
    g_rs_pass_scaled=0;assert(resolution_configure_pass());assert(P_ri.renderArea.extent.width==w && P_ri.renderArea.extent.height==h);
    assert(g_rs_pass_scaled==(pct!=100));
    assert(nx_rs_raster_init(&g_rs_raster,W,H,w,h));
    S.pass_w=W;S.pass_h=H;S.sc_set=1;S.sc=(p_scissor){0,0,W,H*2/3};
    nx_rs_viewport vp={0,0,W,H};nx_rs_scale_viewport(&g_rs_raster,&vp);
    VkViewport v={vp.x,vp.y,vp.w,vp.h,0,1};VkRect2D sc=scissor_rect();
    assert(sc.extent.width==w && sc.extent.height==h*2/3);
    float scale[]={g_rs_raster.scale,W*0.5f};
    vkCmdBeginRendering(cb,&P_ri);vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,depth_prepass);
    vkCmdSetViewport(cb,0,1,&v);vkCmdSetScissor(cb,0,1,&sc);
    vkCmdDraw(cb,3,1,0,0);vkCmdEndRendering(cb);
    memory_barrier();
    // Exercise the driver depth workaround on both corners, including
    // downscaled depth where the logical bottom right would be out of bounds.
    g_lrz_touch=0;
    lrz_record_touch(cb,&dep,host,0);
    g_lrz_touch=LRZ_CORNER;
    lrz_record_touch(cb,&dep,host,1);
    da.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
    P_ri.colorAttachmentCount=1;P_ri.pColorAttachments=&ca;
    vkimg_t *colors[]={&first_col,&col};
    for (unsigned i=0;i<2;i++) {
        ca.imageView=colors[i]->rs_backing->view;
        P_att[0].im=colors[i];P_att[0].w=W;P_att[0].h=H;P_att[0].layers=1;P_att[0].fmt=colorfmt;
        P_att[8].w=W;P_att[8].h=H;
        P_ri.renderArea.extent=(VkExtent2D){W,H};
        assert(resolution_configure_pass() && P_ri.renderArea.extent.width==w && P_ri.renderArea.extent.height==h);
        vkCmdBeginRendering(cb,&P_ri);vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,producer);
        vkCmdSetViewport(cb,0,1,&v);
        // Use a full scissor. The stored depth from the prepass must reject
        // fragments in the bottom stripe in both later passes.
        VkRect2D full={{0,0},{w,h}};
        vkCmdSetScissor(cb,0,1,&full);
        vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof scale,&scale);
        vkCmdDraw(cb,3,1,0,0);vkCmdEndRendering(cb);
        memory_barrier();
    }
    ca.imageView=o->view;P_ri.renderArea.extent=(VkExtent2D){OUT_W,OUT_H};P_ri.pDepthAttachment=NULL;
    v=(VkViewport){0,0,OUT_W,OUT_H,0,1};sc=(VkRect2D){{0,0},{OUT_W,OUT_H}};
    vkCmdBeginRendering(cb,&P_ri);vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,consumer);
    vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&ds,0,NULL);
    vkCmdSetViewport(cb,0,1,&v);vkCmdSetScissor(cb,0,1,&sc);
    vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof scale,&scale);vkCmdDraw(cb,3,1,0,0);vkCmdEndRendering(cb);
    memory_barrier();
    VkBufferImageCopy copy={0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0},{OUT_W,OUT_H,1}};
    vkCmdCopyImageToBuffer(cb,o->image,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
    copy=(VkBufferImageCopy){OUT_W*OUT_H*4,0,0,{VK_IMAGE_ASPECT_DEPTH_BIT,0,0,1},{0},{w,h,1}};
    vkCmdCopyImageToBuffer(cb,d->image,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
    copy.bufferOffset+=w*h*4;
    copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;
    vkCmdCopyImageToBuffer(cb,first->image,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
    memory_barrier();CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo sub={VK_STRUCTURE_TYPE_SUBMIT_INFO,NULL,0,NULL,NULL,1,&cb};CHECK(vkQueueSubmit(queue,1,&sub,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
    for(unsigned y=0;y<OUT_H;y++)for(unsigned x=0;x<OUT_W;x++){
        const uint8_t *p=mapped+4*(y*OUT_W+x);
        unsigned expected=y>=OUT_H*2/3?2:x<OUT_W/2?0:1;
        for(unsigned k=0;k<3;k++)assert(p[k]==(k==expected?255:0));
        assert(p[3]==255);
    }
    const float *z=(const float *)(mapped+OUT_W*OUT_H*4);
    const uint8_t *first_pixels=mapped+(OUT_W*OUT_H+w*h)*4;
    for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
        assert(fabsf(z[y*w+x]-(y<h*2/3?.25f:.625f))<.00001f);
        const uint8_t *p=first_pixels+4*(y*w+x);
        unsigned expected=y>=h*2/3?2:x<w/2?0:1;
        for(unsigned k=0;k<3;k++)assert(p[k]==(k==expected?255:0));
        assert(p[3]==255);
    }
    printf("scale %u%%: %ux%u, two colors+retained depth %llu native bytes -> %llu allocated bytes; all color/depth readbacks pass\n",
        pct,w,h,(unsigned long long)(first->native_bytes+c->native_bytes+d->native_bytes),(unsigned long long)(first->bytes+c->bytes+d->bytes));
    vk_rs_variant_destroy(first);vk_rs_variant_destroy(c);vk_rs_variant_destroy(d);vk_rs_variant_destroy(o);
    assert(!atomic_load(&g_rs_budget.bytes) && !atomic_load(&g_rs_restore_budget.bytes));
}
// Probe-only ownership adapters; actual shader/pipeline/recording code
// comes from gfx_vk_exec.c. Exact view creation uses the same format,
// identity mapping, single subresource and role usage as production.
static int g_bc_stale;
static VkDescriptorPool direct_pool;
static VkImageView direct_views[2];
static unsigned direct_nviews;
static VkFormat no_blit_format;
static VkFormatProperties format_properties_cached(PFN_vkGetPhysicalDeviceFormatProperties get,VkPhysicalDevice pd,VkFormat fmt) {
    VkFormatProperties p;get(pd,fmt,&p);
    if (fmt==no_blit_format)
        p.optimalTilingFeatures&=~(VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT);
    return p;
}
void vk_dsl_register(VkDescriptorSetLayout l,const VkDescriptorSetLayoutBinding *b,uint32_t n) {
    assert(l && ((n==1 && b->descriptorType==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) || (n==2 && b->descriptorType==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)));
}
static void vk_pipeline_cache_changed(void) {}
static VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout l) {
    VkDescriptorSet result;
    VkDescriptorSetAllocateInfo a={VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,NULL,direct_pool,1,&l};
    CHECK(vkAllocateDescriptorSets(V.dev,&a,&result));
    return result;
}
static VkImageView vk_img_exact_color_view(vkimg_t *im,VkFormat fmt,int attach) {
    assert(direct_nviews<2);
    VkImageViewUsageCreateInfo u={VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,NULL,
        attach?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_SAMPLED_BIT};
    VkImageViewCreateInfo ci={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,&u,0,im->img,VK_IMAGE_VIEW_TYPE_2D,
        fmt,{0},{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
    VkImageView v;CHECK(vkCreateImageView(V.dev,&ci,NULL,&v));
    direct_views[direct_nviews++]=v;return v;
}
#include "vk_resolution_scene.inc"
#include "vk_resolution_work.inc"
#include "vk_resolution_mutable.inc"
#include "rs_direct_blit.inc"
static vkimg_t direct_image(uint32_t w,uint32_t h,VkFormat fmt,int mutable) {
    VkImageUsageFlags usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|
        (mutable?(VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT):0);
    vkimg_t i={.fmt=fmt,.w=w,.h=h,.d=1,.layers=1,.levels=1,.samples=1,
        .vtype=VK_IMAGE_VIEW_TYPE_2D,.aspect=VK_IMAGE_ASPECT_COLOR_BIT,.usage=usage,
        .cflags=mutable?VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT:0};
    VkImageCreateInfo ci={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,NULL,i.cflags,VK_IMAGE_TYPE_2D,fmt,{w,h,1},1,1,
        VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,usage,VK_SHARING_MODE_EXCLUSIVE,0,NULL,VK_IMAGE_LAYOUT_UNDEFINED};
    CHECK(vkCreateImage(V.dev,&ci,NULL,&i.img));
    VkMemoryRequirements req;vkGetImageMemoryRequirements(V.dev,i.img,&req);
    uint32_t mt=vk_mem_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,0);
    VkMemoryAllocateInfo ma={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,NULL,req.size,mt};
    CHECK(vkAllocateMemory(V.dev,&ma,NULL,&i.mem));CHECK(vkBindImageMemory(V.dev,i.img,i.mem,0));
    return i;
}
static void direct_prepare(vkimg_t *i) {
    VkImageMemoryBarrier b={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,NULL,0,
        VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,
        VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,i->img,{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,NULL,0,NULL,1,&b);
    i->layout=VK_IMAGE_LAYOUT_GENERAL;
}
static void direct_drop(vkimg_t *i) {
    vkDestroyImage(V.dev,i->img,NULL);vkFreeMemory(V.dev,i->mem,NULL);
}
static void direct_compare(void) {
    V.has_dynrender=1;
    assert(!setenv("DM_VK_BLIT_DRAW","1",1));
    VkDescriptorPoolSize ps={VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1};
    VkDescriptorPoolCreateInfo pi={VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,NULL,0,1,1,&ps};
    CHECK(vkCreateDescriptorPool(V.dev,&pi,NULL,&direct_pool));
    const vkfmt_t f={.vk=VK_FORMAT_R8G8B8A8_SRGB};
    const VkImageSubresourceLayers sub={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    for(unsigned mode=0;mode<8;mode++) {
        vkimg_t src=direct_image(4,4,VK_FORMAT_R8G8B8A8_UNORM,1),
            dst=direct_image(8,8,VK_FORMAT_R8G8B8A8_UNORM,1),
            staged_src=direct_image(4,4,f.vk,0),staged_dst=direct_image(8,8,f.vk,0);
        for(unsigned i=0;i<16;i++) {
            mapped[4*i]=(uint8_t)(11+13*i);mapped[4*i+1]=(uint8_t)(240-11*i);
            mapped[4*i+2]=(uint8_t)(40+7*i);mapped[4*i+3]=(uint8_t)(31+14*i);
        }
        CHECK(vkResetDescriptorPool(V.dev,direct_pool,0));direct_nviews=0;
        CHECK(vkResetCommandBuffer(cb,0));
        VkCommandBufferBeginInfo begin={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,NULL,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        CHECK(vkBeginCommandBuffer(cb,&begin));
        direct_prepare(&src);direct_prepare(&dst);direct_prepare(&staged_src);direct_prepare(&staged_dst);
        VkBufferImageCopy upload={0,0,0,sub,{0,0,0},{4,4,1}};
        vkCmdCopyBufferToImage(cb,host,src.img,VK_IMAGE_LAYOUT_GENERAL,1,&upload);
        memory_barrier();
        p_copy_t2t copy={.sr={0,0,0,4,4,1},.dr={0,0,0,8,8,1},
            .flags=(mode&1)|((mode&2)?4:0)|((mode&4)?8:0)};
        assert(direct_format_blit(cb,&src,&dst,&f,&f,&copy));
        memory_barrier();
        VkImageCopy cp={sub,{0,0,0},sub,{0,0,0},{4,4,1}};
        vkCmdCopyImage(cb,src.img,VK_IMAGE_LAYOUT_GENERAL,staged_src.img,VK_IMAGE_LAYOUT_GENERAL,1,&cp);
        memory_barrier();
        VkImageBlit blit={sub,{{0,0,0},{4,4,1}},sub,{{0,0,0},{8,8,1}}};
        if(copy.flags&4){blit.dstOffsets[0].x=8;blit.dstOffsets[1].x=0;}
        if(copy.flags&8){blit.dstOffsets[0].y=8;blit.dstOffsets[1].y=0;}
        vkCmdBlitImage(cb,staged_src.img,VK_IMAGE_LAYOUT_GENERAL,staged_dst.img,VK_IMAGE_LAYOUT_GENERAL,1,&blit,
            (copy.flags&1)?VK_FILTER_LINEAR:VK_FILTER_NEAREST);
        memory_barrier();
        VkBufferImageCopy out={64,0,0,sub,{0,0,0},{8,8,1}};
        vkCmdCopyImageToBuffer(cb,dst.img,VK_IMAGE_LAYOUT_GENERAL,host,1,&out);
        out.bufferOffset+=256;
        vkCmdCopyImageToBuffer(cb,staged_dst.img,VK_IMAGE_LAYOUT_GENERAL,host,1,&out);
        memory_barrier();CHECK(vkEndCommandBuffer(cb));
        VkSubmitInfo submit={VK_STRUCTURE_TYPE_SUBMIT_INFO,NULL,0,NULL,NULL,1,&cb};
        CHECK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
        for(unsigned i=0;i<256;i++) {
            int delta=abs((int)mapped[64+i]-(int)mapped[320+i]);
            if(delta>1){fprintf(stderr,"direct sRGB mismatch mode=%u byte=%u delta=%d\\n",mode,i,delta);abort();}
        }
        for(unsigned i=0;i<direct_nviews;i++)vkDestroyImageView(V.dev,direct_views[i],NULL);
        direct_drop(&src);direct_drop(&dst);direct_drop(&staged_src);direct_drop(&staged_dst);
    }
    vkDestroyDescriptorPool(V.dev,direct_pool,NULL);
    for(unsigned i=0;i<g_direct_blit.n;i++)if(g_direct_blit.pipeline[i])vkDestroyPipeline(V.dev,g_direct_blit.pipeline[i],NULL);
    for(unsigned i=0;i<2;i++)vkDestroySampler(V.dev,g_direct_blit.sampler[i],NULL);
    vkDestroyShaderModule(V.dev,g_direct_blit.vs,NULL);vkDestroyShaderModule(V.dev,g_direct_blit.fs,NULL);
    vkDestroyPipelineLayout(V.dev,g_direct_blit.layout,NULL);vkDestroyDescriptorSetLayout(V.dev,g_direct_blit.dsl,NULL);
    puts("direct sRGB blit: nearest/linear and X/Y mirror byte equivalence within one LSB PASS");
}
// Scoped clear probe uses production shader and pipeline recording, with
// dedicated views instead of Android's shared view cache.
#include "maskclear_vert.spv.h"
#include "maskclear_frag.spv.h"
#include "maskclear_uint_frag.spv.h"
#include "maskclear_sint_frag.spv.h"
#include "maskclear_layer_vert.spv.h"
#include "maskclear_layer_gs_vert.spv.h"
#include "maskclear_layer_geom.spv.h"
#include "gfx_vk_maskclear_location.h"
#define VKRED_ONCE(...) do { fputs("scoped clear pipeline failed\n",stderr); abort(); } while(0)
static int fragment_attachment_class(VkFormat fmt) {
    assert(fmt==VK_FORMAT_R8G8B8A8_UNORM || fmt==VK_FORMAT_R8G8B8A8_SRGB);return 0;
}
static int fmt_has_stencil(uint32_t f) {assert(!f);return 0;}
static int rp_on(void){return 0;}
static VkRenderPass rp_compat(uint32_t n,uint32_t *f,uint32_t d,uint32_t s) {
    (void)n;(void)f;(void)d;(void)s;abort();
}
static void vk_defer_free_pipeline(VkPipeline p){(void)p;abort();} // at most 28 live variants
static int vk_tex_plain_alias_sync(VkCommandBuffer cmd,vkimg_t *im){(void)cmd;assert(!im->plain_alias_layout.bpb);return 1;}
static VkImageView vk_img_exact_color_view_range(vkimg_t *im,VkFormat fmt,int attach,uint32_t mip,uint32_t base,uint32_t count) {
    assert(attach);
    if(im->vtype!=VK_IMAGE_VIEW_TYPE_3D) {
        assert(!mip&&!base&&count==1);
        return vk_img_exact_color_view(im,fmt,attach);
    }
    assert(direct_nviews<2&&mip==0&&count&&base+count<=im->d);
    VkImageViewCreateInfo ci={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,NULL,0,im->img,
        count>1?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D,fmt,{0},
        {VK_IMAGE_ASPECT_COLOR_BIT,mip,1,base,count}};
    VkImageView view;CHECK(vkCreateImageView(V.dev,&ci,NULL,&view));
    direct_views[direct_nviews++]=view;return view;
}
static VkImageView vk_img_exact_depth_view_range(vkimg_t *im,uint32_t mip,uint32_t base,uint32_t count) {
    assert(direct_nviews<2);
    VkImageViewCreateInfo ci={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,NULL,0,im->img,
        count>1?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D,im->fmt,{0},{im->aspect,mip,1,base,count}};
    VkImageView view;CHECK(vkCreateImageView(V.dev,&ci,NULL,&view));direct_views[direct_nviews++]=view;return view;
}
#include "rs_scoped_clear.inc"
#undef VKRED_ONCE
static void scoped_clear_compare(void) {
    const VkImageSubresourceLayers sub={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    const VkImageSubresourceRange range={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    const VkRect2D rect={{1,2},{3,2}};
    const VkClearColorValue value={.float32={.25f,.5f,.75f,.125f}};
    unsigned checks=0;
    for(unsigned srgb=0;srgb<2;++srgb)for(unsigned mask=1;mask<16;++mask) {
        VkFormat fmt=srgb?VK_FORMAT_R8G8B8A8_SRGB:VK_FORMAT_R8G8B8A8_UNORM;
        vkimg_t im=direct_image(6,6,VK_FORMAT_R8G8B8A8_UNORM,1);
        uint8_t original[6*6*4];
        for(unsigned i=0;i<sizeof original;++i)original[i]=(uint8_t)(i*29+17);
        memcpy(mapped,original,sizeof original);
        direct_nviews=0;
        CHECK(vkResetCommandBuffer(cb,0));
        VkCommandBufferBeginInfo begin={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,NULL,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        CHECK(vkBeginCommandBuffer(cb,&begin));direct_prepare(&im);
        VkBufferImageCopy copy={0,0,0,sub,{0,0,0},{6,6,1}};
        vkCmdCopyBufferToImage(cb,host,im.img,VK_IMAGE_LAYOUT_GENERAL,1,&copy);memory_barrier();
        assert(clear_tex_region(cb,&im,fmt,range,rect,6,6,mask,value));
        memory_barrier();copy.bufferOffset=256;
        vkCmdCopyImageToBuffer(cb,im.img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
        memory_barrier();CHECK(vkEndCommandBuffer(cb));
        VkSubmitInfo submit={VK_STRUCTURE_TYPE_SUBMIT_INFO,NULL,0,NULL,NULL,1,&cb};
        CHECK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
        for(unsigned y=0;y<6;++y)for(unsigned x=0;x<6;++x)for(unsigned c=0;c<4;++c) {
            unsigned off=4*(y*6+x)+c;
            int changed=x>=1&&x<4&&y>=2&&y<4&&(mask&(1u<<c));
            float v=value.float32[c];
            if(srgb&&c<3)v=1.055f*powf(v,1.f/2.4f)-.055f;
            int expect=changed?(int)lroundf(255*v):original[off];
            int delta=abs((int)mapped[256+off]-expect);
            if(delta>(changed?1:0)){
                fprintf(stderr,"scoped clear mismatch srgb=%u mask=%u x=%u y=%u c=%u actual=%u expected=%d\n",
                    srgb,mask,x,y,c,mapped[256+off],expect);abort();
            }
            checks++;
        }
        for(unsigned i=0;i<direct_nviews;++i)vkDestroyImageView(V.dev,direct_views[i],NULL);
        direct_drop(&im);
    }
    // Volume test: full-channel and masked clears on selected slices,
    // preserving all other slices, rectangles and channels.
    unsigned volume_checks=0;
    for(unsigned mode=0;mode<4;++mode) {
        if(mode==2&&!V.has_gs)continue;
        const unsigned count=mode==1?1:2,mask=mode?8:15;
        vkimg_t im={.fmt=colorfmt,.w=6,.h=6,.d=4,.layers=1,.levels=1,.samples=1,
            .vtype=VK_IMAGE_VIEW_TYPE_3D,.aspect=VK_IMAGE_ASPECT_COLOR_BIT,
            .usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            .cflags=VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT};
        VkImageCreateInfo ci={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,NULL,im.cflags,VK_IMAGE_TYPE_3D,
            im.fmt,{6,6,4},1,1,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,im.usage,
            VK_SHARING_MODE_EXCLUSIVE,0,NULL,VK_IMAGE_LAYOUT_UNDEFINED};
        CHECK(vkCreateImage(V.dev,&ci,NULL,&im.img));
        VkMemoryRequirements req;vkGetImageMemoryRequirements(V.dev,im.img,&req);
        VkMemoryAllocateInfo ma={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,NULL,req.size,
            vk_mem_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,0)};
        CHECK(vkAllocateMemory(V.dev,&ma,NULL,&im.mem));CHECK(vkBindImageMemory(V.dev,im.img,im.mem,0));
        uint8_t original[6*6*4*4];
        for(unsigned i=0;i<sizeof original;++i)original[i]=(uint8_t)(i*29+17);
        memcpy(mapped,original,sizeof original);
        direct_nviews=0;
        CHECK(vkResetCommandBuffer(cb,0));
        VkCommandBufferBeginInfo begin={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,NULL,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        CHECK(vkBeginCommandBuffer(cb,&begin));direct_prepare(&im);
        VkBufferImageCopy copy={0,0,0,sub,{0,0,0},{6,6,4}};
        vkCmdCopyBufferToImage(cb,host,im.img,VK_IMAGE_LAYOUT_GENERAL,1,&copy);memory_barrier();
        VkImageSubresourceRange slices={VK_IMAGE_ASPECT_COLOR_BIT,0,1,1,count};
        int gs=V.has_gs,vl=V.has_vertex_layer;
        if(mode==3) V.has_gs=V.has_vertex_layer=0;
        assert(clear_tex_region(cb,&im,colorfmt,slices,rect,6,6,mask,value));
        if(mode==3) assert(direct_nviews==2);
        V.has_gs=gs;V.has_vertex_layer=vl;
        memory_barrier();copy.bufferOffset=1024;
        vkCmdCopyImageToBuffer(cb,im.img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
        memory_barrier();CHECK(vkEndCommandBuffer(cb));
        VkSubmitInfo submit={VK_STRUCTURE_TYPE_SUBMIT_INFO,NULL,0,NULL,NULL,1,&cb};
        CHECK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
        for(unsigned z=0;z<4;++z)for(unsigned y=0;y<6;++y)for(unsigned x=0;x<6;++x)for(unsigned c=0;c<4;++c) {
            unsigned off=4*(z*36+y*6+x)+c;
            int changed=z>=1&&z<1+count&&x>=1&&x<4&&y>=2&&y<4&&(mask&(1u<<c));
            int expect=changed?(int)lroundf(255*value.float32[c]):original[off];
            int delta=abs((int)mapped[1024+off]-expect);
            if(delta>(changed?1:0)){
                fprintf(stderr,"volume clear mismatch mode=%u z=%u x=%u y=%u c=%u actual=%u expected=%d\n",
                    mode,z,x,y,c,mapped[1024+off],expect);abort();
            }
            volume_checks++;
        }
        for(unsigned i=0;i<direct_nviews;++i)vkDestroyImageView(V.dev,direct_views[i],NULL);
        direct_drop(&im);
    }
    printf("scoped volume slices and channel masks: %u byte checks PASS\n",volume_checks);
    for(int i=0;i<g_mc.n;++i)if(g_mc.p[i])vkDestroyPipeline(V.dev,g_mc.p[i],NULL);
    for(unsigned i=0;i<3;++i){
        if(g_mc.vs[i])vkDestroyShaderModule(V.dev,g_mc.vs[i],NULL);
        for(unsigned j=0;j<8;++j)if(g_mc.fs[i][j])vkDestroyShaderModule(V.dev,g_mc.fs[i][j],NULL);
    }
    if(g_mc.gs)vkDestroyShaderModule(V.dev,g_mc.gs,NULL);
    vkDestroyPipelineLayout(V.dev,g_mc.pl,NULL);
    printf("scoped UNORM/sRGB rectangle and channel masks: %u byte checks PASS\n",checks);
}
// Use actual production scoped depth/stencil clear recording on a combined
// image. Read both planes independently after every aspect combination.
static void scoped_depth_compare(void) {
    const VkImageAspectFlags both=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
    unsigned checks=0;
    for(unsigned mode=1;mode<=3;mode++){
        vkimg_t im={.fmt=VK_FORMAT_D32_SFLOAT_S8_UINT,.aspect=both,.w=6,.h=6,.d=1,.levels=1,.layers=2,.samples=1,
            .vtype=VK_IMAGE_VIEW_TYPE_2D_ARRAY,.usage=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VkImageCreateInfo ci={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,NULL,0,VK_IMAGE_TYPE_2D,im.fmt,{6,6,1},1,2,VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL,im.usage,VK_SHARING_MODE_EXCLUSIVE,0,NULL,VK_IMAGE_LAYOUT_UNDEFINED};
        CHECK(vkCreateImage(V.dev,&ci,NULL,&im.img));VkMemoryRequirements req;vkGetImageMemoryRequirements(V.dev,im.img,&req);
        VkMemoryAllocateInfo ma={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,NULL,req.size,vk_mem_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,0)};
        CHECK(vkAllocateMemory(V.dev,&ma,NULL,&im.mem));CHECK(vkBindImageMemory(V.dev,im.img,im.mem,0));
        CHECK(vkResetCommandBuffer(cb,0));direct_nviews=0;
        VkCommandBufferBeginInfo begin={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,NULL,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        CHECK(vkBeginCommandBuffer(cb,&begin));
        VkImageSubresourceRange all={both,0,1,0,2};
        VkImageMemoryBarrier b={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,NULL,0,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,im.img,all};
        vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,NULL,0,NULL,1,&b);
        VkClearDepthStencilValue original={.25f,17},value={.75f,83};
        vkCmdClearDepthStencilImage(cb,im.img,VK_IMAGE_LAYOUT_GENERAL,&original,1,&all);memory_barrier();
        VkImageSubresourceRange region={mode<<1,0,1,1,1};VkRect2D rect={{1,2},{3,2}};
        assert(clear_tex_depth_region(cb,&im,region,rect,value));memory_barrier();
        VkBufferImageCopy cp={0,0,0,{VK_IMAGE_ASPECT_DEPTH_BIT,0,0,2},{0,0,0},{6,6,1}};
        vkCmdCopyImageToBuffer(cb,im.img,VK_IMAGE_LAYOUT_GENERAL,host,1,&cp);
        cp.bufferOffset=512;cp.imageSubresource.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT;
        vkCmdCopyImageToBuffer(cb,im.img,VK_IMAGE_LAYOUT_GENERAL,host,1,&cp);
        memory_barrier();CHECK(vkEndCommandBuffer(cb));
        VkSubmitInfo submit={VK_STRUCTURE_TYPE_SUBMIT_INFO,NULL,0,NULL,NULL,1,&cb};
        CHECK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
        for(unsigned z=0;z<2;z++)for(unsigned y=0;y<6;y++)for(unsigned x=0;x<6;x++){
            unsigned idx=z*36+y*6+x;float d;memcpy(&d,mapped+idx*4,4);
            int inside=z==1&&x>=1&&x<4&&y>=2&&y<4;
            assert(d==(inside&&(mode&1)?value.depth:original.depth));
            assert(mapped[512+idx]==(inside&&(mode&2)?value.stencil:original.stencil));checks+=2;
        }
        for(unsigned i=0;i<direct_nviews;i++)vkDestroyImageView(V.dev,direct_views[i],NULL);
        direct_drop(&im);
    }
    printf("scoped depth/stencil plane and rectangle preservation: %u checks PASS\n",checks);
}
// Actual Vulkan sampled stencil plane, with the production component mapping.
// Dedicated probe images avoid Android cache and guest pool dependencies.
static void stencil_compare(void) {
    VkPipeline p=pipeline(0,stencil_frag,sizeof stencil_frag);
    const VkFormat formats[]={VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT};
    const VkImageAspectFlags both=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
    for(unsigned fi=0;fi<2;fi++){
        VkFormat fmt=formats[fi];
        VkFormatProperties fp;vkGetPhysicalDeviceFormatProperties(V.pd,fmt,&fp);
        assert((fp.optimalTilingFeatures&(VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT))==
            (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT));
        VkImageCreateInfo ci={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,NULL,0,VK_IMAGE_TYPE_2D,fmt,{4,4,1},
            1,1,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
            VK_SHARING_MODE_EXCLUSIVE,0,NULL,VK_IMAGE_LAYOUT_UNDEFINED};
        vkimg_t src={0};CHECK(vkCreateImage(V.dev,&ci,NULL,&src.img));
        VkMemoryRequirements req;vkGetImageMemoryRequirements(V.dev,src.img,&req);
        uint32_t mt=vk_mem_type(req.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,0);
        assert(mt!=UINT32_MAX);
        VkMemoryAllocateInfo ma={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,NULL,req.size,mt};
        CHECK(vkAllocateMemory(V.dev,&ma,NULL,&src.mem));CHECK(vkBindImageMemory(V.dev,src.img,src.mem,0));
        vkimg_t dst=direct_image(4,4,colorfmt,1);
        VkImageViewUsageCreateInfo au={VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,NULL,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
        VkImageViewCreateInfo av={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,&au,0,dst.img,VK_IMAGE_VIEW_TYPE_2D,colorfmt,
            {0},{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
        VkImageView target;CHECK(vkCreateImageView(V.dev,&av,NULL,&target));
        for(unsigned mode=0;mode<3;mode++){
            tex_t t={0};view_t v={0};VkComponentMapping identity={0};
            if(mode==1){t.set_swz=1;t.swz=4|(0<<3)|(5<<6)|(1<<9);}
            if(mode==2){t.set_swz=1;t.swz=0;v.set_swizzle=1;v.swz[0]=4;v.swz[1]=0;v.swz[2]=5;v.swz[3]=1;}
            VkComponentMapping map=sample_aspect_swizzle(&identity,&t,&v,VK_VIEW_SAMPLE,VK_IMAGE_ASPECT_STENCIL_BIT);
            VkImageViewUsageCreateInfo su={VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,NULL,VK_IMAGE_USAGE_SAMPLED_BIT};
            VkImageViewCreateInfo sv={VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,&su,0,src.img,VK_IMAGE_VIEW_TYPE_2D,fmt,
                map,{VK_IMAGE_ASPECT_STENCIL_BIT,0,1,0,1}};
            VkImageView sample;CHECK(vkCreateImageView(V.dev,&sv,NULL,&sample));
            VkDescriptorImageInfo di={sampler,sample,VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet wr={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,ds,0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&di};
            vkUpdateDescriptorSets(V.dev,1,&wr,0,NULL);
            for(unsigned i=0;i<16;i++)mapped[i]=(uint8_t)(i*17);
            CHECK(vkResetCommandBuffer(cb,0));
            VkCommandBufferBeginInfo begin={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,NULL,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            CHECK(vkBeginCommandBuffer(cb,&begin));
            if(!mode){
                VkImageMemoryBarrier b={VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,NULL,0,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL,VK_QUEUE_FAMILY_IGNORED,VK_QUEUE_FAMILY_IGNORED,
                    src.img,{both,0,1,0,1}};
                vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,NULL,0,NULL,1,&b);
                direct_prepare(&dst);
            }
            VkBufferImageCopy upload={0,0,0,{VK_IMAGE_ASPECT_STENCIL_BIT,0,0,1},{0,0,0},{4,4,1}};
            vkCmdCopyBufferToImage(cb,host,src.img,VK_IMAGE_LAYOUT_GENERAL,1,&upload);
            memory_barrier();
            VkRenderingAttachmentInfo ca={VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,NULL,target,VK_IMAGE_LAYOUT_GENERAL,
                VK_RESOLVE_MODE_NONE,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED,VK_ATTACHMENT_LOAD_OP_DONT_CARE,VK_ATTACHMENT_STORE_OP_STORE};
            VkRect2D area={{0,0},{4,4}};VkViewport vp={0,0,4,4,0,1};
            VkRenderingInfo ri={VK_STRUCTURE_TYPE_RENDERING_INFO,NULL,0,area,1,0,1,&ca,NULL,NULL};
            vkCmdBeginRendering(cb,&ri);vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,p);
            vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&ds,0,NULL);
            vkCmdSetViewport(cb,0,1,&vp);vkCmdSetScissor(cb,0,1,&area);vkCmdDraw(cb,3,1,0,0);vkCmdEndRendering(cb);
            memory_barrier();
            VkBufferImageCopy read={64,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0,0,0},{4,4,1}};
            vkCmdCopyImageToBuffer(cb,dst.img,VK_IMAGE_LAYOUT_GENERAL,host,1,&read);
            memory_barrier();CHECK(vkEndCommandBuffer(cb));
            VkSubmitInfo sub={VK_STRUCTURE_TYPE_SUBMIT_INFO,NULL,0,NULL,NULL,1,&cb};
            CHECK(vkQueueSubmit(queue,1,&sub,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
            for(unsigned i=0;i<16;i++){
                unsigned value=i*17;
                const uint8_t *pixel=mapped+64+4*i;
                assert(pixel[0]==value&&pixel[1]==(mode?0:value)&&pixel[2]==value&&pixel[3]==(mode?1:value));
            }
            vkDestroyImageView(V.dev,sample,NULL);
        }
        vkDestroyImageView(V.dev,target,NULL);direct_drop(&dst);direct_drop(&src);
    }
    vkDestroyPipeline(V.dev,p,NULL);
    puts("sampled D24S8 and D32FS8: default, texture and view override stencil bytes PASS");
}
int main(void) {
    VkApplicationInfo app={VK_STRUCTURE_TYPE_APPLICATION_INFO,NULL,"nx2androidX physical raster",1,NULL,0,VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici={VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,NULL,0,&app};
    VkInstance instance;CHECK(vkCreateInstance(&ici,NULL,&instance));
    uint32_t n=1;VkResult r=vkEnumeratePhysicalDevices(instance,&n,&V.pd);assert((r==VK_SUCCESS||r==VK_INCOMPLETE)&&n);
    vkGetPhysicalDeviceProperties(V.pd,&V.props);vkGetPhysicalDeviceMemoryProperties(V.pd,&V.mem);
    VkPhysicalDeviceDynamicRenderingFeatures dr={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceFeatures2 feat={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&dr};vkGetPhysicalDeviceFeatures2(V.pd,&feat);assert(dr.dynamicRendering);
    vkGetPhysicalDeviceQueueFamilyProperties(V.pd,&n,NULL);VkQueueFamilyProperties *q=calloc(n,sizeof *q);assert(q);
    vkGetPhysicalDeviceQueueFamilyProperties(V.pd,&n,q);unsigned qf=0;while(qf<n&&!(q[qf].queueFlags&VK_QUEUE_GRAPHICS_BIT))qf++;assert(qf<n);free(q);
    float pr=1;VkDeviceQueueCreateInfo qi={VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,NULL,0,qf,1,&pr};
    assert(feat.features.occlusionQueryPrecise);
    VkPhysicalDeviceFeatures enabled={.occlusionQueryPrecise=VK_TRUE,.geometryShader=feat.features.geometryShader};
    V.has_gs=enabled.geometryShader;
    VkDeviceCreateInfo dev={VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,&dr,0,1,&qi};
    dev.pEnabledFeatures=&enabled;
    CHECK(vkCreateDevice(V.pd,&dev,NULL,&V.dev));vkGetDeviceQueue(V.dev,qf,0,&queue);
    setup(qf);run(1384,780,100);run(1384,780,75);run(1384,780,50);
    for (unsigned pct=75;pct<=200;pct+=5) {
        run(1280,720,pct);
        run(1920,1080,pct);
    }
    mutable_scene_compare();work_compare();scene_compare();slope_compare();direct_compare();scoped_clear_compare();scoped_depth_compare();stencil_compare();
    vkDestroyPipeline(V.dev,depth_prepass,NULL);vkDestroyPipeline(V.dev,producer,NULL);vkDestroyPipeline(V.dev,consumer,NULL);vkDestroyPipelineLayout(V.dev,layout,NULL);
    vkDestroyDescriptorPool(V.dev,pool,NULL);vkDestroyDescriptorSetLayout(V.dev,dsl,NULL);vkDestroySampler(V.dev,sampler,NULL);
    vkUnmapMemory(V.dev,hostmem);vkDestroyBuffer(V.dev,host,NULL);vkFreeMemory(V.dev,hostmem,NULL);vkDestroyCommandPool(V.dev,cmdpool,NULL);
    vkDestroyDevice(V.dev,NULL);vkDestroyInstance(instance,NULL);
    return 0;
}
