// One offscreen draw using the probe's immutable latent views and model.
// Each pixel requests one filtered triplet. No decoded pyramid is allocated.
#pragma once
#include "gfx_vk_tsnc_sampler.h"
#include "tsnc_sample_vert.spv.h"
#include "tsnc_sample_frag.spv.h"

enum { TSNC_WIDTH=16, TSNC_HEIGHT=16, TSNC_QUERIES=TSNC_WIDTH*TSNC_HEIGHT, TSNC_OUTPUT_BYTES=TSNC_QUERIES*3*4*sizeof(float) };
static int tsnc_queries(nx_tsnc_request *requests,const nx_tsnc_bundle *bundle) {
    unsigned levels=bundle->latent[0].count;
    // Binary fractions make texel and wrap boundaries reproducible on NPOTs.
    static const float uv[][2]={{0,0},{1,1},{-0.125f,1.25f},{0.5f,0.5f},
        {0.03125f,0.9375f},{1.875f,-1.5f},{0.375f,0.625f},{0.6875f,0.09375f}};
    static const VkSamplerAddressMode wrap[]={VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_REPEAT,VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
    // Adjacent 2x2 pixels share an affine UV plane so real derivatives can
    // be checked against the same analytic gradients on the CPU.
    static const float grad[][4]={
        {0,0,0,0},{1,0,0,0},{0,0,0,-3},{-2,1,1,2},
        {4,3,-1,1},{0,-8,2,0},{1,1,-16,0},{2,-2,8,4}};
    for (unsigned n=0;n<TSNC_QUERIES;n++) {
        unsigned mode=n>=192 ? NX_TSNC_LOD : n/64,x=n%TSNC_WIDTH,y=(n/TSNC_WIDTH)%4;
        unsigned i=mode==NX_TSNC_IMPLICIT ? (y/2)*(TSNC_WIDTH/2)+x/2 : n%64;
        VkSamplerCreateInfo s={.sType=VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .minFilter=i&1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
            .magFilter=(mode ? !(i&1) : (i&1)) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
            .mipmapMode=i&2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU=wrap[i%3],.addressModeV=wrap[(i/3)%3],
            .mipLodBias=mode ? ((int)(i%5)-2)*0.25f : 0,
            .minLod=mode && i%7==1 ? 1.25f : 0,.maxLod=mode && i%5==3 ? 1.75f : 16};
        const VkSamplerCreateInfo maps[]={s,s,s};
        const float *g=grad[i%8],*origin=uv[(i+i/8)%8];
        float lod=(float)((i/4)%levels)+(float)((i+i/4)%4)*0.25f;
        if (!i) lod=-2.f;
        if (i==63) lod=levels+1.f;
        nx_tsnc_request *r=requests+n;
        *r=(nx_tsnc_request){.q={origin[0],origin[1],lod,0},.mode=(float)mode,
            .dudx=g[0]/32,.dvdx=g[1]/32,.dudy=g[2]/32,.dvdy=g[3]/32};
        if (mode==NX_TSNC_IMPLICIT) {
            r->q.u+=(x&1)*r->dudx+(y&1)*r->dudy;
            r->q.v+=(x&1)*r->dvdx+(y&1)*r->dvdy;
        }
        unsigned srgb=0;
        for (unsigned m=0;m<3;m++) {
            VkImageViewCreateInfo view={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .viewType=VK_IMAGE_VIEW_TYPE_2D,
                .format=((i/8)>>m)&1 ? VK_FORMAT_BC1_RGB_SRGB_BLOCK : VK_FORMAT_BC1_RGB_UNORM_BLOCK,
                .subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,levels,0,1}};
            if (n>=192) {
                // Observed material views: RG11, RGGG, RRRR and sRGB color.
                static const VkComponentMapping sw[]={
                    {VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_G,VK_COMPONENT_SWIZZLE_ONE,VK_COMPONENT_SWIZZLE_ONE},
                    {VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_G,VK_COMPONENT_SWIZZLE_G,VK_COMPONENT_SWIZZLE_G},
                    {VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_R},
                    {VK_COMPONENT_SWIZZLE_B,VK_COMPONENT_SWIZZLE_G,VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_ZERO},
                    {0,0,0,0}};
                static const VkFormat formats[]={VK_FORMAT_BC5_UNORM_BLOCK,VK_FORMAT_BC5_UNORM_BLOCK,
                    VK_FORMAT_BC4_UNORM_BLOCK,VK_FORMAT_BC1_RGBA_SRGB_BLOCK,VK_FORMAT_BC4_UNORM_BLOCK};
                unsigned j=(i+m)%5;
                view.components=sw[j];
                view.format=formats[j];
            }
            uint32_t mapping;
            unsigned gamma;
            if (!nx_tsnc_view(&view,bundle,NULL,&mapping,&gamma)) return 0;
            r->mapping[m]=(float)mapping;
            srgb|=gamma<<m;
        }
        if (!nx_tsnc_sampler(maps,srgb,r)) return 0;
    }
    return 1;
}

static int tsnc_filter_compare(const nx_tsnc_bundle *b,const nx_tsnc_request *requests,const float *maps) {
    float worst=0;
    unsigned at=0,reported=0;
    for (unsigned i=0;i<TSNC_QUERIES;i++) {
        float ref[9];
        nx_tsnc_query q;
        if (!nx_tsnc_resolve(b,requests+i,&q) || !nx_tsnc_filter(b,q,ref)) return 0;
        for (unsigned m=0;m<3;m++) {
            const float *pixel=maps+(m*TSNC_QUERIES+i)*4;
            unsigned mapping=(unsigned)requests[i].mapping[m];
            for (unsigned c=0;c<4;c++) {
                unsigned src=(mapping>>(3*c))&7u;
                float expected=src<3 ? ref[3*m+src] : (float)(src==4);
                float err=fabsf(pixel[c]-expected);
                if (src>=3 && err!=0.f) return 0;
                if (!isfinite(err)) return 0;
                if (err>0.02f && reported++<12)
                    VKLOG("[tsnc] query=%u uv=(%g,%g) lod=%g flags=%u map=%u channel=%u gpu=%g ref=%g",
                          i,q.u,q.v,q.lod,(unsigned)q.flags,m,c,pixel[c],expected);
                if (err>worst) { worst=err; at=i; }
            }
        }
    }
    // The independent reference includes implementation-specific BC1
    // rounding amplified by the network and by sRGB conversion.
    int ok=worst<=0.02f;
    VKLOG("[tsnc] fragment %s queries=%u maps=3 grad=64 implicit=64 views=64 max_abs=%g query=%u",
          ok ? "pass" : "[RED] mismatch",TSNC_QUERIES,worst,at);
    return ok;
}

typedef struct {
    VkDeviceMemory memory;
    VkImage target;
    VkImageView views[3];
    VkRenderPass pass;
    VkFramebuffer fb;
    VkPipeline pipe;
    VkShaderModule modules[2];
} tsnc_draw;

static void tsnc_draw_destroy(VkDevice dev,tsnc_draw *d) {
    if (d->pipe) vkDestroyPipeline(dev,d->pipe,NULL);
    for (unsigned i=0;i<2;i++) if (d->modules[i]) vkDestroyShaderModule(dev,d->modules[i],NULL);
    if (d->fb) vkDestroyFramebuffer(dev,d->fb,NULL);
    if (d->pass) vkDestroyRenderPass(dev,d->pass,NULL);
    for (unsigned i=0;i<3;i++) if (d->views[i]) vkDestroyImageView(dev,d->views[i],NULL);
    if (d->target) vkDestroyImage(dev,d->target,NULL);
    if (d->memory) vkFreeMemory(dev,d->memory,NULL);
}

static VkResult tsnc_draw_create(VkDevice dev,VkPipelineLayout layout,tsnc_draw *d) {
#define DRAW_CREATE(dst,call) do { VkResult r_=(call); if (r_!=VK_SUCCESS) { \
    (dst)=VK_NULL_HANDLE; return r_; } } while(0)
    const VkFormat fmt=VK_FORMAT_R32G32B32A32_SFLOAT;
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(V.pd,fmt,&props);
    VkFormatFeatureFlags needed=VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    if ((props.optimalTilingFeatures&needed)!=needed) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    VkImageCreateInfo ic={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,
        .format=fmt,.extent={TSNC_WIDTH,TSNC_HEIGHT,1},.mipLevels=1,.arrayLayers=3,.samples=VK_SAMPLE_COUNT_1_BIT,
        .usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    DRAW_CREATE(d->target,vkCreateImage(dev,&ic,NULL,&d->target));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev,d->target,&req);
    DRAW_CREATE(d->memory,tsnc_alloc(req,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,&d->memory));
    VkResult status=vkBindImageMemory(dev,d->target,d->memory,0);
    if (status!=VK_SUCCESS) return status;
    VkAttachmentDescription colors[3];
    VkAttachmentReference refs[3];
    VkPipelineColorBlendAttachmentState blend[3];
    for (unsigned i=0;i<3;i++) {
        VkImageViewCreateInfo vi={.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=d->target,
            .viewType=VK_IMAGE_VIEW_TYPE_2D,.format=fmt,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,i,1}};
        DRAW_CREATE(d->views[i],vkCreateImageView(dev,&vi,NULL,&d->views[i]));
        colors[i]=(VkAttachmentDescription){.format=fmt,.samples=VK_SAMPLE_COUNT_1_BIT,
            .loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE,.storeOp=VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE,.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .finalLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
        refs[i]=(VkAttachmentReference){i,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        blend[i]=(VkPipelineColorBlendAttachmentState){.colorWriteMask=15};
    }
    VkSubpassDescription sub={.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount=3,.pColorAttachments=refs};
    VkSubpassDependency dep={0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT,0};
    VkRenderPassCreateInfo rc={VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,NULL,0,3,colors,1,&sub,1,&dep};
    DRAW_CREATE(d->pass,vkCreateRenderPass(dev,&rc,NULL,&d->pass));
    VkFramebufferCreateInfo fc={VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,NULL,0,d->pass,3,d->views,TSNC_WIDTH,TSNC_HEIGHT,1};
    DRAW_CREATE(d->fb,vkCreateFramebuffer(dev,&fc,NULL,&d->fb));
    VkPipelineShaderStageCreateInfo stages[2];
    for (unsigned i=0;i<2;i++) {
        VkShaderModuleCreateInfo mc={VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,NULL,0,
            i?sizeof(tsnc_sample_frag_spv):sizeof(tsnc_sample_vert_spv),i?tsnc_sample_frag_spv:tsnc_sample_vert_spv};
        DRAW_CREATE(d->modules[i],vkCreateShaderModule(dev,&mc,NULL,&d->modules[i]));
        stages[i]=(VkPipelineShaderStageCreateInfo){.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage=i?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_VERTEX_BIT,.module=d->modules[i],.pName="main"};
    }
    VkPipelineVertexInputStateCreateInfo vertex={.sType=VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia={.sType=VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport viewport={0,0,TSNC_WIDTH,TSNC_HEIGHT,0,1};
    VkRect2D rect={{0,0},{TSNC_WIDTH,TSNC_HEIGHT}};
    VkPipelineViewportStateCreateInfo vp={VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,NULL,0,1,&viewport,1,&rect};
    VkPipelineRasterizationStateCreateInfo raster={.sType=VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode=VK_POLYGON_MODE_FILL,.lineWidth=1};
    VkPipelineMultisampleStateCreateInfo ms={.sType=VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples=VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendStateCreateInfo cb={.sType=VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount=3,.pAttachments=blend};
    VkGraphicsPipelineCreateInfo info={.sType=VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount=2,.pStages=stages,.pVertexInputState=&vertex,.pInputAssemblyState=&ia,
        .pViewportState=&vp,.pRasterizationState=&raster,.pMultisampleState=&ms,.pColorBlendState=&cb,
        .layout=layout,.renderPass=d->pass};
    DRAW_CREATE(d->pipe,vkCreateGraphicsPipelines(dev,VK_NULL_HANDLE,1,&info,NULL,&d->pipe));
#undef DRAW_CREATE
    return VK_SUCCESS;
}

static void tsnc_draw_record(const tsnc_draw *d,VkCommandBuffer cb,VkPipelineLayout layout,
                             VkDescriptorSet set,VkBuffer buf,VkDeviceSize output,uint32_t first) {
    VkMemoryBarrier ready={VK_STRUCTURE_TYPE_MEMORY_BARRIER,NULL,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0,1,&ready,0,NULL,0,NULL);
    VkRenderPassBeginInfo begin={.sType=VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass=d->pass,.framebuffer=d->fb,.renderArea={{0,0},{TSNC_WIDTH,TSNC_HEIGHT}}};
    vkCmdBeginRenderPass(cb,&begin,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,d->pipe);
    vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,0,NULL);
    const uint32_t args[]={first,TSNC_WIDTH};
    vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_FRAGMENT_BIT|VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof args,args);
    vkCmdDraw(cb,3,1,0,0);
    vkCmdEndRenderPass(cb);
    VkBufferImageCopy region={.bufferOffset=output,.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,3},
        .imageExtent={TSNC_WIDTH,TSNC_HEIGHT,1}};
    vkCmdCopyImageToBuffer(cb,d->target,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,buf,1,&region);
}
