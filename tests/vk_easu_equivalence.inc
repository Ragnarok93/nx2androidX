// Always run with --gsr2, without the optional exported guest modules.
#include "guest_grid_vert.spv.h"
#include "guest_staged_frag.spv.h"
#ifndef GUEST_ENLARGEMENT_PROBE
#include "guest_spatial_frag.spv.h"
#include "guest_temporal_frag.spv.h"
#endif

static VkPipeline easu_equivalence_pipeline(VkPipelineLayout layout, const uint32_t *code,
        size_t bytes, int fused) {
    VkShaderModule vertex, fragment;
    VkShaderModuleCreateInfo vs = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0,
        sizeof guest_grid_vert_spv, guest_grid_vert_spv};
    VkShaderModuleCreateInfo fs = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, bytes, code};
    CHECK(vkCreateShaderModule(V.dev, &vs, NULL, &vertex));
    CHECK(vkCreateShaderModule(V.dev, &fs, NULL, &fragment));
    int mode = SP_FSR1;
    VkSpecializationMapEntry entry = {0, 0, sizeof mode};
    VkSpecializationInfo specialization = {1, &entry, sizeof mode, &mode};
    VkPipeline pipeline;
    CHECK(recon_fragment_pipeline(layout, vertex, fragment, VK_FORMAT_R8G8B8A8_UNORM,
        fused ? &specialization : NULL, &pipeline));
    vkDestroyShaderModule(V.dev, fragment, NULL);
    vkDestroyShaderModule(V.dev, vertex, NULL);
    return pipeline;
}

static float easu_grid_transform[4]={1,1,0,0};

// Same fragment descriptor contract as the runtime, with an empty vertex set.
static void easu_equivalence_draw(VkPipeline pipeline, VkPipelineLayout layout,
        const VkDescriptorSet sets[2], const spatial_image *target, VkExtent2D extent,
        unsigned coverage, float gain) {
    const VkClearColorValue sentinel = {{1,0,1,1}};
    vkCmdClearColorImage(test_cb, target->texture.img, VK_IMAGE_LAYOUT_GENERAL, &sentinel, 1, &temporal_color);
    vk_img_barrier_all(test_cb);
    VkRenderingAttachmentInfo color = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL,
        target->view, VK_IMAGE_LAYOUT_GENERAL, 0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo rendering = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0,
        {{0,0},extent}, 1, 0, 1, &color};
    vkCmdBeginRendering(test_cb, &rendering);
    vkCmdBindPipeline(test_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(test_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 2, sets, 0, NULL);
    float params[] = {(float)extent.width, (float)extent.height, gain};
    vkCmdPushConstants(test_cb, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof params, params);
    vkCmdPushConstants(test_cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 16, sizeof easu_grid_transform, easu_grid_transform);
    VkViewport vp = {0,0,(float)extent.width,(float)extent.height,0,1};
    VkRect2D scissor = {{0,0},{coverage,extent.height}};
    vkCmdSetViewport(test_cb,0,1,&vp);
    vkCmdSetScissor(test_cb,0,1,&scissor);
    vkCmdDraw(test_cb,3,1,0,0);
    vkCmdEndRendering(test_cb);
    vk_img_barrier_all(test_cb);
    VkBufferImageCopy copy = {0,0,0,{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1},{0},
        {extent.width,extent.height,1}};
    vkCmdCopyImageToBuffer(test_cb,target->texture.img,VK_IMAGE_LAYOUT_GENERAL,pixels,1,&copy);
    complete();
}

static void check_easu_equivalence(void) {
    CHECK(vkQueueWaitIdle(V.q));
    spatial_drop_images();
    g_sfmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkDescriptorSetLayoutBinding bindings[] = {
        {1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT},
        {2,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT},
    };
    VkDescriptorSetLayoutBinding sample_bindings[] = {
        {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT},
        {1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT},
    };
    VkDescriptorSetLayoutCreateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayout layouts[3];
    CHECK(vkCreateDescriptorSetLayout(V.dev,&info,NULL,&layouts[0]));
    info.bindingCount=2; info.pBindings=bindings;
    CHECK(vkCreateDescriptorSetLayout(V.dev,&info,NULL,&layouts[1]));
    info.bindingCount=2; info.pBindings=sample_bindings;
    CHECK(vkCreateDescriptorSetLayout(V.dev,&info,NULL,&layouts[2]));
    VkPushConstantRange pc[] = {{VK_SHADER_STAGE_FRAGMENT_BIT,0,3*sizeof(float)},
        {VK_SHADER_STAGE_VERTEX_BIT,16,4*sizeof(float)}};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,NULL,0,3,layouts,2,pc};
    VkPipelineLayout layout;
    CHECK(vkCreatePipelineLayout(V.dev,&li,NULL,&layout));
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,5},{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1}};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,NULL,0,3,2,sizes};
    VkDescriptorPool pool;
    CHECK(vkCreateDescriptorPool(V.dev,&pi,NULL,&pool));
    VkDescriptorSetLayout alloc_layouts[] = {layouts[1],layouts[2],layouts[2]};
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,NULL,pool,3,alloc_layouts};
    VkDescriptorSet sets[3];
    CHECK(vkAllocateDescriptorSets(V.dev,&ai,sets));
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,NULL,0,VK_FILTER_LINEAR,VK_FILTER_LINEAR,
        VK_SAMPLER_MIPMAP_MODE_NEAREST,VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    VkSampler sampler;
    CHECK(vkCreateSampler(V.dev,&si,NULL,&sampler));
    VkPipeline fused = easu_equivalence_pipeline(layout,guest_spatial_frag_spv,sizeof guest_spatial_frag_spv,1);
    VkPipeline staged = easu_equivalence_pipeline(layout,guest_staged_frag_spv,sizeof guest_staged_frag_spv,0);
    vk_replay_easu_pass *pass=vk_replay_easu_pass_create();
    assert(pass);
    const VkDeviceSize ubo_offset=4096;
    assert(ubo_offset % V.props.limits.minUniformBufferOffsetAlignment == 0);
    VkDescriptorBufferInfo ubo={pixels,ubo_offset,8*sizeof(float)};
    VkWriteDescriptorSet uniform={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,sets[0],2,0,1,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,NULL,&ubo};
    vkUpdateDescriptorSets(V.dev,1,&uniform,0,NULL);
    uint64_t ticket=1, done=0;
    unsigned global_max=0, comparisons=0;
    // Include non-power-of-two, non-square grids and odd source extents.
    const unsigned inputs[]={16,17,20,23};
    const VkExtent2D extents[]={{32,32},{31,29},{27,32}};
    for(unsigned e=0;e<sizeof extents/sizeof extents[0];e++) {
    const VkExtent2D extent=extents[e];
    for(unsigned k=0;k<sizeof inputs/sizeof inputs[0];k++) {
        unsigned n=inputs[k];
        spatial_image src=source_image(n);
        assert(spatial_image_ready(SP_OUTPUT,extent.width,extent.height,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,g_sfmt));
        spatial_image *dst=&g_spatial.image[SP_OUTPUT];
        begin();
        barrier(test_cb,dst->texture.img,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL);
        complete();
        VkDescriptorImageInfo source={sampler,src.view,VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[]={
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,sets[0],1,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&source},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,sets[1],0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&source},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,sets[2],0,0,1,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&source},
        };
        vkUpdateDescriptorSets(V.dev,3,writes,0,NULL);
        float constants[]={n,n,1.0f/n,1.0f/n,0.5f/n,0.5f/n,1.0f-0.5f/n,1.0f-0.5f/n};
        memcpy(mapped+ubo_offset,constants,sizeof constants);
        const float gains[]={0.25f,0.5f,1.0f};
        VkDescriptorSet fused_sets[]={sets[0],sets[1]}, staged_sets[]={sets[0],sets[2]};
        for(unsigned g=0;g<3;g++) {
            uint8_t reference[32*32*4];
            size_t image_bytes=(size_t)extent.width*extent.height*4;
            unsigned coverage=g==1?extent.width-1:extent.width;
            begin();
            easu_equivalence_draw(fused,layout,fused_sets,dst,extent,coverage,gains[g]);
            memcpy(reference,mapped,image_bytes);
            begin();
            unsigned slot;
            vk_gsr2_output output;
            assert(vk_replay_easu_pass_record(pass,test_cb,src.view,(VkExtent2D){n,n},extent,
                2*1024*1024,ticket,done,0,&slot,&output));
            VkDescriptorImageInfo result={sampler,output.view,output.layout};
            VkWriteDescriptorSet write={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,NULL,sets[2],1,0,1,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,&result};
            vkUpdateDescriptorSets(V.dev,1,&write,0,NULL);
            easu_equivalence_draw(staged,layout,staged_sets,dst,extent,coverage,gains[g]);
            assert(vk_replay_easu_pass_finish(pass,slot,1,ticket));
            done=ticket++;
            unsigned max_error=0;
            const uint8_t sentinel[]={255,0,255,255};
            for(unsigned y=0;y<extent.height;y++) for(unsigned x=0;x<extent.width;x++) {
                unsigned i=4*(y*extent.width+x);
                if(x>=coverage) {
                    assert(!memcmp(reference+i,sentinel,4)&&!memcmp(mapped+i,sentinel,4));
                    continue;
                }
                assert(reference[i+3]==0&&mapped[i+3]==0);
                for(unsigned c=0;c<3;c++) {
                    unsigned error=(unsigned)abs((int)mapped[i+c]-reference[i+c]);
                    if(error>max_error) max_error=error;
                }
            }
            fprintf(stderr,"staged guest FSR %ux%u -> %ux%u gain %.2f max RGB error %u\n",n,n,extent.width,extent.height,gains[g],max_error);
            assert(max_error<=2);
            if(max_error>global_max) global_max=max_error;
            ++comparisons;
            if(e==0 && k==0 && g==0) {
                // Deliberately violate the same-source contract in this test
                // only: an unmistakable constant intermediate proves that
                // canonical fragments actually read it, not just fused taps.
                spatial_image poison=source_image(32);
                VkDescriptorImageInfo different={sampler,poison.view,VK_IMAGE_LAYOUT_GENERAL};
                write.pImageInfo=&different;
                vkUpdateDescriptorSets(V.dev,1,&write,0,NULL);
                const VkClearColorValue constant={{0.25f,0.5f,0.75f,0.0f}};
                begin();
                vkCmdClearColorImage(test_cb,poison.texture.img,VK_IMAGE_LAYOUT_GENERAL,&constant,1,&temporal_color);
                vk_img_barrier_all(test_cb);
                easu_equivalence_draw(staged,layout,staged_sets,dst,extent,coverage,gains[g]);
                for(unsigned i=0;i<32*32;i++) {
                    assert(abs((int)mapped[i*4]-64)<=1);
                    assert(abs((int)mapped[i*4+1]-128)<=1);
                    assert(abs((int)mapped[i*4+2]-191)<=1);
                    assert(mapped[i*4+3]==0);
                }
                // Off-grid UV phase must ignore the different intermediate.
                easu_grid_transform[2]=0.25f/extent.width;
                easu_grid_transform[3]=0.25f/extent.height;
                begin();
                easu_equivalence_draw(fused,layout,fused_sets,dst,extent,coverage,gains[g]);
                memcpy(reference,mapped,image_bytes);
                begin();
                easu_equivalence_draw(staged,layout,staged_sets,dst,extent,coverage,gains[g]);
                assert(!memcmp(reference,mapped,image_bytes));
                easu_grid_transform[2]=easu_grid_transform[3]=0;
                write.pImageInfo=&result;
                vkUpdateDescriptorSets(V.dev,1,&write,0,NULL);
                spatial_image_drop(&poison);
                puts("Staged EASU canonical reads and off-grid fused fallback independently verified");
            }
            // Both production shaders must preserve native smoothstep on a
            // cropped source. The retired result stays alive until next acquire.
            constants[4]=0.2f;
            memcpy(mapped+ubo_offset,constants,sizeof constants);
            begin();
            easu_equivalence_draw(fused,layout,fused_sets,dst,extent,coverage,gains[g]);
            memcpy(reference,mapped,image_bytes);
            begin();
            easu_equivalence_draw(staged,layout,staged_sets,dst,extent,coverage,gains[g]);
            assert(!memcmp(reference,mapped,image_bytes));
            constants[4]=0.5f/n;
            memcpy(mapped+ubo_offset,constants,sizeof constants);
            // Both axes shifted by a quarter pixel: retain the fused
            // reconstruction, not the native smoothstep phase fallback.
            easu_grid_transform[2]=0.25f/extent.width;
            easu_grid_transform[3]=0.25f/extent.height;
            begin();
            easu_equivalence_draw(fused,layout,fused_sets,dst,extent,coverage,gains[g]);
            memcpy(reference,mapped,image_bytes);
            begin();
            easu_equivalence_draw(staged,layout,staged_sets,dst,extent,coverage,gains[g]);
            assert(!memcmp(reference,mapped,image_bytes));
            easu_grid_transform[2]=easu_grid_transform[3]=0;
            // Invalid intermediate extent must retain the complete fused path.
            write.pImageInfo=&source;
            vkUpdateDescriptorSets(V.dev,1,&write,0,NULL);
            begin();
            easu_equivalence_draw(fused,layout,fused_sets,dst,extent,coverage,gains[g]);
            memcpy(reference,mapped,image_bytes);
            begin();
            easu_equivalence_draw(staged,layout,staged_sets,dst,extent,coverage,gains[g]);
            assert(!memcmp(reference,mapped,image_bytes));
        }
        spatial_image_drop(&src);
        spatial_drop_images();
    }
    }
    assert(vk_replay_easu_pass_destroy(pass,done));
    vkDestroyPipeline(V.dev,fused,NULL);
    vkDestroyPipeline(V.dev,staged,NULL);
    vkDestroyDescriptorPool(V.dev,pool,NULL);
    vkDestroyPipelineLayout(V.dev,layout,NULL);
    for(unsigned i=0;i<3;i++) vkDestroyDescriptorSetLayout(V.dev,layouts[i],NULL);
    vkDestroySampler(V.dev,sampler,NULL);
    printf("Guest fused/staged EASU RCAS: %u comparisons, max RGB error %u; crop, phase, extent and coverage PASS\n",comparisons,global_max);
}
