// One offscreen draw using the probe's immutable latent views and model.
// Each pixel requests one filtered triplet. No decoded pyramid is allocated.
#pragma once
#include "gfx_vk_tsnc_filter.h"
#include "tsnc_sample_vert.spv.h"
#include "tsnc_sample_frag.spv.h"

enum { TSNC_QUERIES=64, TSNC_OUTPUT_BYTES=TSNC_QUERIES*3*4*sizeof(float) };
static void tsnc_queries(nx_tsnc_query *q,unsigned levels) {
    // Binary fractions make texel and wrap boundaries reproducible on NPOTs.
    static const float uv[][2]={{0,0},{1,1},{-0.125f,1.25f},{0.5f,0.5f},
        {0.03125f,0.9375f},{1.875f,-1.5f},{0.375f,0.625f},{0.6875f,0.09375f}};
    for (unsigned i=0;i<TSNC_QUERIES;i++) {
        unsigned flags=(i&3u)|((i%3)<<2)|(((i/3)%3)<<4)|(((i/8)%8)<<6);
        float lod=(float)((i/4)%levels)+(float)((i+i/4)%4)*0.25f;
        if (!i) lod=-2.f;
        if (i==TSNC_QUERIES-1) lod=levels+1.f;
        q[i]=(nx_tsnc_query){uv[(i+i/8)%8][0],uv[(i+i/8)%8][1],lod,(float)flags};
    }
}

static int tsnc_filter_compare(const nx_tsnc_bundle *b,const nx_tsnc_query *q,const float *maps) {
    float worst=0;
    unsigned at=0,reported=0;
    for (unsigned i=0;i<TSNC_QUERIES;i++) {
        float ref[9];
        if (!nx_tsnc_filter(b,q[i],ref)) return 0;
        for (unsigned m=0;m<3;m++) {
            const float *pixel=maps+(m*TSNC_QUERIES+i)*4;
            if (pixel[3]!=1.f) return 0;
            for (unsigned c=0;c<3;c++) {
                float err=fabsf(pixel[c]-ref[3*m+c]);
                if (!isfinite(err)) return 0;
                if (err>0.02f && reported++<12)
                    VKLOG("[tsnc] query=%u uv=(%g,%g) lod=%g flags=%u map=%u channel=%u gpu=%g ref=%g",
                          i,q[i].u,q[i].v,q[i].lod,(unsigned)q[i].flags,m,c,pixel[c],ref[3*m+c]);
                if (err>worst) { worst=err; at=i; }
            }
        }
    }
    // The independent reference includes implementation-specific BC1
    // rounding amplified by the network and by sRGB conversion.
    int ok=worst<=0.02f;
    VKLOG("[tsnc] fragment %s queries=%u maps=3 max_abs=%g query=%u",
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
        .format=fmt,.extent={TSNC_QUERIES,1,1},.mipLevels=1,.arrayLayers=3,.samples=VK_SAMPLE_COUNT_1_BIT,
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
    VkFramebufferCreateInfo fc={VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,NULL,0,d->pass,3,d->views,TSNC_QUERIES,1,1};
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
    VkViewport viewport={0,0,TSNC_QUERIES,1,0,1};
    VkRect2D rect={{0,0},{TSNC_QUERIES,1}};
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
        .renderPass=d->pass,.framebuffer=d->fb,.renderArea={{0,0},{TSNC_QUERIES,1}}};
    vkCmdBeginRenderPass(cb,&begin,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,d->pipe);
    vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&set,0,NULL);
    vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_FRAGMENT_BIT|VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof first,&first);
    vkCmdDraw(cb,3,1,0,0);
    vkCmdEndRenderPass(cb);
    VkBufferImageCopy region={.bufferOffset=output,.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,3},
        .imageExtent={TSNC_QUERIES,1,1}};
    vkCmdCopyImageToBuffer(cb,d->target,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,buf,1,&region);
}
