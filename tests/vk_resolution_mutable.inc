// Exercise mutable UNORM storage as an sRGB attachment, including an
// independent depth/stencil LOAD and writeback at a changed physical size.
static void mutable_scene_case(VkFormat z,int force_compute) {
    const unsigned W=640,H=360;
    int packed=z==VK_FORMAT_D24_UNORM_S8_UINT;
    const char *name=packed?"D24/S8":"D32F/S8";
    VkImageFormatProperties props;
    int has_z=
        vkGetPhysicalDeviceImageFormatProperties(V.pd,z,VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL,0x27,0,&props)==VK_SUCCESS &&
        (props.sampleCounts&VK_SAMPLE_COUNT_1_BIT) && props.maxExtent.width>=W*5/4 && props.maxExtent.height>=H*5/4;
    if (!has_z && force_compute) {
        printf("mutable %s attachment unsupported\n",name);
        return;
    }
    if (!rs_scene_use_blit(VK_FORMAT_R8G8B8A8_UNORM)) {
        puts("mutable sRGB transfer unsupported");return;
    }
    no_blit_format=force_compute?z:VK_FORMAT_UNDEFINED;
    int compute=has_z && !rs_scene_use_blit(z);
    if (force_compute) assert(compute);
    scene_transfer_pool_begin();
    vkimg_t images[2]={
        {.usage=0x17,.fmt=VK_FORMAT_R8G8B8A8_UNORM,.nvn_format=NVN_FORMAT_RGBA8,
         .aspect=VK_IMAGE_ASPECT_COLOR_BIT,.cflags=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
         .fixed_fmt=1,.fmt2=VK_FORMAT_R8G8B8A8_SRGB},
        {.usage=0x27,.fmt=z,.nvn_format=packed?NVN_FORMAT_DEPTH24_STENCIL8:NVN_FORMAT_DEPTH32F_STENCIL8,
         .aspect=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT}
    };
    vk_rs_variant *owners[2]={0};
    for(int i=0;i<=has_z;i++){
        vkimg_t *im=images+i;
        im->target=NVN_TEXTURE_TARGET_2D;
        im->w=W;im->h=H;im->levels=im->layers=im->d=im->samples=1;
        owners[i]=vk_rs_scene_view(im,W,H,i?z:im->fmt2);
        assert(owners[i]);
        im->img=owners[i]->image;
        im->mem=owners[i]->memory;
        im->layout=VK_IMAGE_LAYOUT_GENERAL;
    }
    for(int pass=0;pass<2;pass++){
        unsigned pct=pass?125:75;
        rs_scene_frame(pct,++g_set_epoch);
        CHECK(vkResetCommandBuffer(cb,0));
        VkCommandBufferBeginInfo begin={VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        CHECK(vkBeginCommandBuffer(cb,&begin));
        memset(P_att,0,sizeof P_att);
        memset(P_ca,0,sizeof P_ca);
        P_sa=P_da=(VkRenderingAttachmentInfo){0};
        for(int i=0;i<=has_z;i++){
            if(!pass) prepare(owners[i]);
            unsigned slot=i?8:0;
            P_att[slot].im=images+i;
            P_att[slot].fmt=i?z:images[i].fmt2;
            P_att[slot].w=W;P_att[slot].h=H;P_att[slot].layers=1;
            VkRenderingAttachmentInfo *a=i?&P_da:&P_ca[0];
            *a=(VkRenderingAttachmentInfo){.sType=VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                .imageView=owners[i]->view,.imageLayout=VK_IMAGE_LAYOUT_GENERAL,
                .loadOp=pass?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_CLEAR,
                .storeOp=VK_ATTACHMENT_STORE_OP_STORE,.clearValue.color={{.5f,0,1,1}}};
            if(i){
                P_da.clearValue.depthStencil=(VkClearDepthStencilValue){.625f,0x7b};
                P_sa=P_da;
            }
        }
        P_ri=(VkRenderingInfo){.sType=VK_STRUCTURE_TYPE_RENDERING_INFO,.renderArea.extent={W,H},
            .layerCount=1,.colorAttachmentCount=1,.pColorAttachments=P_ca,
            .pDepthAttachment=has_z?&P_da:NULL,.pStencilAttachment=has_z?&P_sa:NULL};
        g_rs_pass_scaled=0;
        assert(rs_scene_begin(cb,images[1].aspect) && P_ca[0].imageView!=owners[0]->view);
        if (has_z) assert(P_da.imageView!=owners[1]->view && P_da.imageView==P_sa.imageView);
        if (pass && has_z) {
            assert(rs_scene_seeded==images[1].aspect);
            assert(P_da.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR && P_da.clearValue.depthStencil.depth==.625f);
            assert(P_sa.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR && P_sa.clearValue.depthStencil.stencil==0x7b);
        }
        if (compute) assert(g_dsc.p && g_dsc.set && g_dsc.set_epoch==g_set_epoch);
        vkCmdBeginRendering(cb,&P_ri);
        if (pass && has_z) {
            VkClearAttachment c={.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT,.clearValue.depthStencil={0,0x35}};
            VkClearRect rect={{{0,0},{W*pct/200,H*pct/100}},0,1};
            vkCmdClearAttachments(cb,1,&c,1,&rect);
        }
        vkCmdEndRendering(cb);
        images[0].content_seq++;
        unsigned writes=has_z?rs_scene_publish_ds(images+1,pass?VK_IMAGE_ASPECT_STENCIL_BIT:0):0;
        if (has_z) assert(writes==(pass?VK_IMAGE_ASPECT_STENCIL_BIT:images[1].aspect));
        rs_scene_end(cb,1,writes);
        memory_barrier();
        VkBufferImageCopy copy={0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0},{W,H,1}};
        vkCmdCopyImageToBuffer(cb,images[0].img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
        if(has_z){
            copy.bufferOffset=W*H*4;copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdCopyImageToBuffer(cb,images[1].img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
            copy.bufferOffset=W*H*8;copy.imageSubresource.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT;
            vkCmdCopyImageToBuffer(cb,images[1].img,VK_IMAGE_LAYOUT_GENERAL,host,1,&copy);
        }
        memory_barrier();CHECK(vkEndCommandBuffer(cb));
        VkSubmitInfo sub={VK_STRUCTURE_TYPE_SUBMIT_INFO,NULL,0,NULL,NULL,1,&cb};
        CHECK(vkQueueSubmit(queue,1,&sub,VK_NULL_HANDLE));CHECK(vkQueueWaitIdle(queue));
        for(unsigned i=0;i<W*H;i++){
            assert(abs((int)mapped[i*4]-188)<=1 && mapped[i*4+1]==0 && mapped[i*4+2]==255 && mapped[i*4+3]==255);
            if(has_z){
                if (packed) {
                    // Vulkan's X8_D24 buffer representation, allowing one
                    // UNORM rounding step. Compare all 24 defined bits.
                    uint32_t word=((uint32_t *)mapped)[W*H+i]&0xffffffu;
                    assert(word>=0x9fffffu && word<=0xa00000u);
                } else assert(((float *)mapped)[W*H+i]==.625f);
                assert(mapped[8*W*H+i]==(pass && i%W<W/2?0x35:0x7b));
            }
        }
    }
    rs_scene_frame(100,++g_set_epoch);
    for(int i=0;i<=has_z;i++)vk_rs_variant_destroy(owners[i]);
    assert(!atomic_load(&g_rs_budget.bytes));
    scene_transfer_pool_end();
    no_blit_format=VK_FORMAT_UNDEFINED;
    printf("mutable sRGB 75%% -> 125%% PASS, %s %s\n",name,
           !has_z?"unavailable":compute?"compute PASS":"blit PASS");
}
static void mutable_scene_compare(void) {
    mutable_scene_case(VK_FORMAT_D32_SFLOAT_S8_UINT,0);
    // Force the production image -> buffer -> compute -> image route
    // even when the implementation advertises both blit capabilities.
    mutable_scene_case(VK_FORMAT_D32_SFLOAT_S8_UINT,1);
    mutable_scene_case(VK_FORMAT_D24_UNORM_S8_UINT,1);
}
