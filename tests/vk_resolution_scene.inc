// Reproduce an open virtual-pool scene with no provable guest address,
// sparse MRT slots, and repeated LOAD passes. Keep the same native images
// while the user moves the slider. No wait occurs between passes.
static VkRenderingAttachmentInfo P_ca[8],P_da,P_sa;
static void vk_rs_variant_retire(vk_rs_variant *v) {vk_rs_variant_destroy(v);} // frame waits below
#define VKLOG(...) fprintf(stderr,__VA_ARGS__)
static uint64_t g_set_epoch;
static void compute_bind_invalidate(void) {}
static void vk_defer_free_buffer(VkBuffer b,VkDeviceMemory m) {
    vkDestroyBuffer(V.dev,b,NULL);vkFreeMemory(V.dev,m,NULL);
}
#include "rs_word_copy.inc"
#undef VKLOG
#include "gfx_vk_resolution_scene.inc"
static void scene_transfer_pool_begin(void) {
    VkDescriptorPoolSize size={VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,128};
    VkDescriptorPoolCreateInfo pi={VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,NULL,0,64,1,&size};
    CHECK(vkCreateDescriptorPool(V.dev,&pi,NULL,&direct_pool));
}
static void scene_transfer_pool_end(void) {
    vkDestroyDescriptorPool(V.dev,direct_pool,NULL);
    if (g_dsc.p) {
        vkDestroyPipeline(V.dev,g_dsc.p,NULL);
        vkDestroyPipelineLayout(V.dev,g_dsc.pl,NULL);
        vkDestroyDescriptorSetLayout(V.dev,g_dsc.dl,NULL);
        for (int i=0;i<2;i++) vk_defer_free_buffer(g_dsc.b[i],g_dsc.m[i]);
        memset(&g_dsc,0,sizeof g_dsc);
    }
}
static void scene_compare(void) {
    scene_transfer_pool_begin();
    const unsigned W=1152,H=648;
    const unsigned ids[]={0,1,3,5,7,8};
    const int nvn[]={NVN_FORMAT_RGBA8,NVN_FORMAT_RGBA8_SRGB,NVN_FORMAT_RGBA8,
        NVN_FORMAT_R11G11B10F,NVN_FORMAT_R32F,NVN_FORMAT_DEPTH32F};
    const VkFormat formats[]={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_SRGB,
        VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_B10G11R11_UFLOAT_PACK32,VK_FORMAT_R32_SFLOAT,VK_FORMAT_D32_SFLOAT};
    vkimg_t native[9]={0};
    vk_rs_variant *owner[9]={0};
    memset(P_att,0,sizeof P_att);
    for (unsigned n=0;n<6;n++) {
        unsigned i=ids[n];
        vkimg_t *im=&native[i];
        im->w=W;im->h=H;im->d=im->layers=im->levels=im->samples=1;
        im->pool=1;im->target=NVN_TEXTURE_TARGET_2D;
        im->nvn_format=nvn[n];
        assert(vk_fmt(nvn[n])->vk==formats[n]);
        im->fmt=formats[n];im->aspect=i==8?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT;
        im->usage=i==8?0x27:0x17;
        owner[i]=vk_rs_scene_variant(im,W,H);
        assert(owner[i]);
        im->img=owner[i]->image;im->mem=owner[i]->memory;
        im->layout=VK_IMAGE_LAYOUT_GENERAL;
        P_att[i].im=im;P_att[i].fmt=im->fmt;P_att[i].layers=1;
    }
    // Walk every slider stop, jump from maximum to minimum, then restore.
    for (unsigned t=0;t<28;t++) {
        unsigned pct=t<26?75+t*5:t==26?75:100;
        g_set_epoch++;rs_scene_frame(pct,t+1);
        CHECK(vkResetCommandBuffer(cb,0));
        VkCommandBufferBeginInfo begin={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        CHECK(vkBeginCommandBuffer(cb,&begin));
        if (!t) for (unsigned i=0;i<9;i++) if (owner[i]) prepare(owner[i]);
        for (unsigned pass=0;pass<3;pass++) {
            for (unsigned i=0;i<9;i++) {
                P_att[i].w=W;P_att[i].h=H;
                VkRenderingAttachmentInfo *a=i==8?&P_da:&P_ca[i];
                *a=(VkRenderingAttachmentInfo){.sType=VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                    .imageView=owner[i]?owner[i]->view:VK_NULL_HANDLE,.imageLayout=VK_IMAGE_LAYOUT_GENERAL,
                    .loadOp=pass?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_CLEAR,
                    .storeOp=VK_ATTACHMENT_STORE_OP_STORE,.clearValue.color={{0,0,1,1}}};
            }
            P_da.clearValue.depthStencil.depth=.625f;
            P_ri=(VkRenderingInfo){.sType=VK_STRUCTURE_TYPE_RENDERING_INFO,.renderArea.extent={W,H},
                .layerCount=1,.colorAttachmentCount=8,.pColorAttachments=P_ca,.pDepthAttachment=&P_da};
            g_rs_pass_scaled=0;
            if (!pass) {
                native[5].samples=4;
                assert(!rs_scene_begin(cb) && P_ca[0].imageView==owner[0]->view);
                native[5].samples=1;
            }
            assert(rs_scene_begin(cb)==(pct!=100));
            if (pass) {
                uint64_t key=pass==1?UINT64_C(0x119f184b373462f4):UINT64_C(0x2ddf627033c66410);
                assert(terrain_feedback_key(key)==key && !terrain_feedback_key(1));
                if (pct==100) {
                    P_ca[7].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;
                    assert(!terrain_feedback_begin(cb) && P_ca[1].imageView==owner[1]->view);
                    P_ca[7].loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
                    assert(terrain_feedback_begin(cb));
                    assert(P_ca[0].imageView==owner[0]->view && P_da.imageView==owner[8]->view);
                }
                for (unsigned i=1;i<=7;i+=2) if (i!=5)
                    assert(P_ca[i].imageView!=owner[i]->view);
            }
            unsigned w=P_ri.renderArea.extent.width,h=P_ri.renderArea.extent.height;
            assert(w==(W*pct+50)/100 && h==(H*pct+50)/100);
            // Both axes round to the nearest physical pixel.
            assert(abs((int)(w*100)-(int)(W*pct))*2<=5*W);
            if (pct%25==0) assert(w==W*pct/100 && h==H*pct/100);
            assert(g_rs_pass_scaled==(pct!=100));
            vkCmdBeginRendering(cb,&P_ri);
            if (pass==1) {
                VkClearAttachment clears[]={
                    {.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT,.colorAttachment=0,.clearValue.color={{1,0,0,1}}},
                    {.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT,.colorAttachment=3,.clearValue.color={{0,1,0,1}}},
                    {.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT,.colorAttachment=7,.clearValue.color={{.75f,0,0,1}}},
                    {.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT,.clearValue.depthStencil={.25f,0}}};
                VkClearRect rect={{{0,0},{w/2,h}},0,1};
                vkCmdClearAttachments(cb,4,clears,1,&rect);
            }
            vkCmdEndRendering(cb);
            if (pass) {
                // The first blend still sees blue after drawing green. The
                // second blend sees green, published at the pass boundary.
                memory_barrier();
                VkBufferImageCopy before={(2+pass)*W*H*4,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0},{W,H,1}};
                vkCmdCopyImageToBuffer(cb,native[3].img,VK_IMAGE_LAYOUT_GENERAL,host,1,&before);
                memory_barrier();
            }
            for (unsigned i=0;i<9;i++) native[i].content_seq++;
            if (rs_scene_active) rs_scene_end(cb,pass==1?0x189:pass?0:0x1ab);
            memory_barrier();
        }
        VkBufferImageCopy copy={0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0},{W,H,1}};
        vkCmdCopyImageToBuffer(cb,native[0].img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
        copy.bufferOffset=2*W*H*4;
        vkCmdCopyImageToBuffer(cb,native[5].img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
        copy.bufferOffset=5*W*H*4;
        vkCmdCopyImageToBuffer(cb,native[7].img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
        copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;copy.bufferOffset=W*H*4;
        vkCmdCopyImageToBuffer(cb,native[8].img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
        memory_barrier();CHECK(vkEndCommandBuffer(cb));
        VkSubmitInfo sub={VK_STRUCTURE_TYPE_SUBMIT_INFO,NULL,0,NULL,NULL,1,&cb};
        CHECK(vkQueueSubmit(queue,1,&sub,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
        for (unsigned i=0;i<W*H;i++) {
            unsigned pw=(W*pct+50)/100;
            int left=((2*(i%W)+1)*pw)/(2*W)<pw/2;
            assert(mapped[i*4]==(left?255:0) && mapped[i*4+2]==(left?0:255));
            assert(((uint32_t *)mapped)[2*W*H+i]==0x78000000u); // blue 1.0 in B10G11R11
            assert(((uint32_t *)mapped)[3*W*H+i]==0xffff0000u);
            assert(((uint32_t *)mapped)[4*W*H+i]==(left?0xff00ff00u:0xffff0000u));
            assert(((float *)mapped)[5*W*H+i]==(left?.75f:0.f));
            assert(((float *)mapped)[W*H+i]==(left?.25f:.625f));
        }
        printf("scene %u%%: virtual pool MRT + depth, terrain feedback, native readback PASS\n",pct);
    }
    rs_scene_frame(100,32);
    for (unsigned i=0;i<9;i++) if (owner[i]) vk_rs_variant_destroy(owner[i]);
    assert(!atomic_load(&g_rs_budget.bytes));
    scene_transfer_pool_end();
}
