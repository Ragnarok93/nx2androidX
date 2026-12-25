// Compare actual passing samples of a full-screen triangle, including the
// pass-local path. The portable oracle is coverage, not elapsed device time.
// The policy header's frame-budget function shares a name with the
// allocator's byte-budget typedef. Keep the two production headers intact.
#define nx_rs_budget nx_rs_work_frame_budget
#include "gfx_vk_resolution_live.h"
#undef nx_rs_budget

static uint64_t work_draw(VkQueryPool queries,vkimg_t native[2],vk_rs_variant *owners[2],
                          unsigned pct,unsigned fps,VkPipeline pipe,int depth,int first) {
    const unsigned W=native[0].w,H=native[0].h;
    rs_scene_frame(pct,++g_set_epoch);
    CHECK(vkResetCommandBuffer(cb,0));
    VkCommandBufferBeginInfo begin={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(cb,&begin));
    vkCmdResetQueryPool(cb,queries,0,1);
    if (first) { prepare(owners[0]);prepare(owners[1]); }
    memset(P_att,0,sizeof P_att);
    memset(P_ca,0,sizeof P_ca);
    P_da=(VkRenderingAttachmentInfo){0};
    for (int i=0;i<=depth;i++) {
        unsigned slot=i?8:0;
        P_att[slot].im=&native[i];
        P_att[slot].w=W;P_att[slot].h=H;
        P_att[slot].layers=1;P_att[slot].fmt=native[i].fmt;
        VkRenderingAttachmentInfo *a=i?&P_da:&P_ca[0];
        *a=(VkRenderingAttachmentInfo){.sType=VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView=owners[i]->view,.imageLayout=VK_IMAGE_LAYOUT_GENERAL,
            .loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR,.storeOp=VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue.color={{0,0,1,1}}};
    }
    // Producer uses depth EQUAL. A mismatch causes both query and readback
    // failures, even if the render area and reported target look correct.
    if (depth) P_da.clearValue.depthStencil.depth=.25f;
    P_ri=(VkRenderingInfo){.sType=VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea.extent={W,H},.layerCount=1,.colorAttachmentCount=1,
        .pColorAttachments=P_ca,.pDepthAttachment=depth?&P_da:NULL};
    g_rs_pass_scaled=0;
    assert(nx_rs_raster_init(&g_rs_raster,W,H,W,H));
    assert(rs_scene_begin(cb)==(pct!=100));
    assert(g_rs_pass_scaled==(pct!=100));
    const unsigned w=P_ri.renderArea.extent.width,h=P_ri.renderArea.extent.height;
    assert(abs((int)(w*100)-(int)(W*pct))<=100);
    assert(abs((int)(h*100)-(int)(H*pct))<=100);
    S.pass_w=W;S.pass_h=H;S.sc_set=1;S.sc=(p_scissor){0,0,W,H};
    nx_rs_viewport logical={0,0,W,H};
    nx_rs_scale_viewport(&g_rs_raster,&logical);
    VkViewport viewport={logical.x,logical.y,logical.w,logical.h,0,1};
    VkRect2D sc=scissor_rect();
    assert(!sc.offset.x && !sc.offset.y && sc.extent.width==w && sc.extent.height==h);
    const float params[]={g_rs_raster.scale,W*.5f};
    vkCmdBeginRendering(cb,&P_ri);
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pipe);
    vkCmdSetViewport(cb,0,1,&viewport);
    vkCmdSetScissor(cb,0,1,&sc);
    vkCmdPushConstants(cb,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof params,params);
    vkCmdBeginQuery(cb,queries,0,VK_QUERY_CONTROL_PRECISE_BIT);
    vkCmdDraw(cb,3,1,0,0);
    vkCmdEndQuery(cb,queries,0);
    vkCmdEndRendering(cb);
    native[0].content_seq++;native[1].content_seq++;
    if (rs_scene_active) rs_scene_end(cb,depth?257u:1u);
    memory_barrier();
    VkBufferImageCopy copy={0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0},{W,H,1}};
    vkCmdCopyImageToBuffer(cb,native[0].img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
    memory_barrier();
    CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo sub={VK_STRUCTURE_TYPE_SUBMIT_INFO,NULL,0,NULL,NULL,1,&cb};
    CHECK(vkQueueSubmit(queue,1,&sub,VK_NULL_HANDLE));
    CHECK(vkQueueWaitIdle(queue));
    uint64_t passed=0;
    CHECK(vkGetQueryPoolResults(V.dev,queries,0,1,sizeof passed,&passed,sizeof passed,
                                VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));
    assert(passed==(uint64_t)w*h);
    if (pct==75) assert(passed*100<=(uint64_t)W*H*57);
    if (pct==125) assert(passed*100>=(uint64_t)W*H*155);
    // Check the full guest-size output. Nearest writeback may round the
    // red/green boundary by one pixel at odd physical widths.
    for (unsigned y=0;y<H;y++) for (unsigned x=0;x<W;x++) {
        const uint8_t *p=mapped+4*(y*W+x);
        assert(p[2]==0 && p[3]==255 && p[0]+p[1]==255);
        if (x+1<W/2) assert(p[0]==255);
        if (x>=W/2+1) assert(p[1]==255);
    }
    printf("work %ux%u depth=%d fps=%u requested=%u%% physical=%ux%u passing=%llu native=%llu\n",
        W,H,depth,fps,pct,w,h,(unsigned long long)passed,(unsigned long long)W*H);
    return passed;
}

static void work_compare(void) {
    VkQueryPoolCreateInfo info={.sType=VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType=VK_QUERY_TYPE_OCCLUSION,.queryCount=1};
    VkQueryPool queries;CHECK(vkCreateQueryPool(V.dev,&info,NULL,&queries));
    VkDescriptorPoolSize size={VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,128};
    VkDescriptorPoolCreateInfo pi={VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,NULL,0,64,1,&size};
    CHECK(vkCreateDescriptorPool(V.dev,&pi,NULL,&direct_pool));
    VkPipeline color=pipeline(0,producer_frag,sizeof producer_frag);
    const unsigned extents[][2]={{1280,720},{1366,768}};
    for (unsigned n=0;n<2;n++) {
        const unsigned W=extents[n][0],H=extents[n][1];
        vkimg_t native[2];
        vk_rs_variant *owners[2];
        for (int i=0;i<2;i++) {
            // Use dedicated images but leave the logical cache owner native.
            owners[i]=physical(&native[i],i?depthfmt:colorfmt,
                i?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT,W,H,W,H);
            native[i].rs_backing=NULL;
            native[i].layout=VK_IMAGE_LAYOUT_GENERAL;
        }
        const unsigned steps[]={100,75,125,100};
        for (unsigned k=0;k<4;k++) {
            uint64_t measured=work_draw(queries,native,owners,steps[k],0,
                n?color:producer,!n,k==0);
            if (!n && steps[k]==75) assert(measured==960u*540);
        }
        if (!n) {
            const unsigned targets[]={30,40,60};
            const unsigned config=nx_rs_live_pack((nx_rs_live_config){NX_RS_ADAPTIVE,75,100});
            nx_rs_live_policy policy={0};
            uint64_t frame=16;
            for (unsigned i=0;i<3;i++) {
                unsigned fps=targets[i],pct=0;
                assert(nx_rs_live_update(&policy,config,fps,frame,0,0,0,&pct) && pct==100);
                uint64_t previous=(uint64_t)W*H;
                // Synthetic timings drive the production controller. Each
                // changed request must change the GPU's raster coverage.
                for (int recovery=0;recovery<2;recovery++) {
                    unsigned goal=recovery?100:75;
                    for (unsigned j=0;j<1200 && pct!=goal;j++) {
                        frame++;
                        if (!nx_rs_live_update(&policy,config,fps,frame,frame-8,
                                               recovery?8000:50000,4000,&pct)) continue;
                        assert(pct>=75 && pct<=100 && pct%5==0);
                        uint64_t measured=work_draw(queries,native,owners,pct,fps,producer,1,0);
                        assert(recovery?measured>previous:measured<previous);
                        previous=measured;
                    }
                    assert(pct==goal);
                }
                frame++;
            }
        }
        rs_scene_frame(100,++g_set_epoch);
        for (int i=0;i<2;i++) vk_rs_variant_destroy(owners[i]);
        assert(!atomic_load(&g_rs_budget.bytes));
    }
    vkDestroyPipeline(V.dev,color,NULL);
    vkDestroyQueryPool(V.dev,queries,NULL);
    vkDestroyDescriptorPool(V.dev,direct_pool,NULL);
    if (g_dsc.p) {
        vkDestroyPipeline(V.dev,g_dsc.p,NULL);
        vkDestroyPipelineLayout(V.dev,g_dsc.pl,NULL);
        vkDestroyDescriptorSetLayout(V.dev,g_dsc.dl,NULL);
        for (int i=0;i<2;i++) vk_defer_free_buffer(g_dsc.b[i],g_dsc.m[i]);
        memset(&g_dsc,0,sizeof g_dsc);
    }
}
