// The farthest depth of a multisampled scene (render/vk_far_depth.cpp): the tile of the depth pre-pass keeps the
// farthest sample of each pixel, so what only some samples cover is not called hidden.
#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>

#include <glm/glm.hpp>
#include <volk.h>

#include "platform/paths.h"
#include "platform/window.h"
#include "render/culling.h"
#include "render/depth_tiles.h"
#include "render/depth_tiles_pass.h"
#include "render/pipeline_objects.h"
#include "render/vk_context.h"
#include "render/vk_util.h"
#include "scratch_dir.h"

using namespace hailstone;

// Opt in with HAILSTONE_TEST_SHADER_DIR pointing at the built client's shaders. No game files or server needed.
TEST_CASE("Vulkan renderer: farthest depth keeps the farthest sample of every pixel"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    const std::filesystem::path shaders(std::getenv("HAILSTONE_TEST_SHADER_DIR"));
    test::ScratchDir data("far_depth");
    struct ResetPaths {
        ~ResetPaths() { platform::set_data_dir_for_tests({}); }
    } reset;
    platform::set_data_dir_for_tests(data.path());
    platform::WindowDesc desc;
    desc.hidden = true;
    desc.width = 320;
    desc.height = 240;
    platform::Window window(desc);
    render::VkContext vk(window, true);
    render::SceneOptions options;
    options.msaa = 4;
    options.shadow_size = 512;
    options.light_shadows = 0;
    options.modern_lighting = true;
    options.depth_prepass = true;
    vk.set_scene_options(options, shaders);
    REQUIRE_FALSE(vk.scene_motion());

    constexpr std::uint32_t kHoledTileX = 1, kHoledTileY = 1;
    constexpr std::uint32_t kCoveredTileX = 3, kCoveredTileY = 1;
    // Reverse Z: 0.0 is farther than 0.6. A box at 0.3 behind each tile's surface.
    const auto box_in_tile = [](std::uint32_t tx, std::uint32_t ty) {
        const float x = static_cast<float>(tx * render::DepthTiles::kTile);
        const float y = static_cast<float>(ty * render::DepthTiles::kTile);
        return render::Box{{x + 4.0f, y + 4.0f, 0.299f}, {x + 5.0f, y + 5.0f, 0.301f}};
    };

    for (const std::uint32_t requested : {4u, 2u}) {
        CAPTURE(requested);
        const VkSampleCountFlagBits want = requested == 4u ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_2_BIT;
        if (!(vk.caps().msaa_counts & want)) continue;
        options.msaa = requested;
        vk.set_scene_options(options, shaders);
        if (vk.scene_samples() == VK_SAMPLE_COUNT_1_BIT || !vk.caps().farthest_depth_resolve) continue;
        REQUIRE(vk.scene_samples() == want);
        REQUIRE(vk.depth_proves_every_sample());
        CHECK(vk.depth_proof_samples() == VK_SAMPLE_COUNT_1_BIT);

        const VkDevice device = vk.device();
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        render::vk_check(vkCreatePipelineLayout(device, &layout_info, nullptr, &layout), "far depth layout");
        render::PipelineShader vertex(device, shaders / "post.vert.spv");
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
        stage.module = vertex;
        stage.pName = "main";
        VkPipelineVertexInputStateCreateInfo vertex_input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport_state{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport_state.viewportCount = 1;
        viewport_state.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.lineWidth = 1.0f;
        // One far sample a pixel: sample 1 is drawn at 0.0, sample 0 (and the rest at 4 samples) stays at 0.6.
        const VkSampleMask sample_mask = 0x2u;
        VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        multisample.rasterizationSamples = vk.scene_samples();
        multisample.pSampleMask = &sample_mask;
        VkPipelineDepthStencilStateCreateInfo depth_state{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth_state.depthTestEnable = VK_TRUE;
        depth_state.depthWriteEnable = VK_TRUE;
        depth_state.depthCompareOp = VK_COMPARE_OP_ALWAYS;
        VkPipelineColorBlendAttachmentState blend_attachment{};
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &blend_attachment;
        const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamic_states;
        VkPipelineRenderingCreateInfo rendering = vk.scene_rendering();
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.pNext = &rendering;
        info.stageCount = 1;
        info.pStages = &stage;
        info.pVertexInputState = &vertex_input;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport_state;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pDepthStencilState = &depth_state;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = layout;
        VkPipeline pipeline = VK_NULL_HANDLE;
        render::vk_check(render::make_pipeline(device, vk.pipeline_cache(), info, &pipeline, "far depth draw"),
                         "far depth draw pipeline");

        render::DepthTilesPass pass(vk, shaders);
        render::DepthTiles tiles;
        std::uint64_t number = 0;
        VkExtent2D extent{};
        glm::mat4 view(1.0f);
        auto result = render::DepthTilesPass::Result::Waiting;
        for (unsigned i = 0; i <= render::VkContext::kFramesInFlight; ++i) {
            REQUIRE(window.poll_events());
            auto frame = vk.begin_frame_commands();
            REQUIRE(frame);
            if (i) {
                result = pass.collect(*frame, number, tiles);
                CHECK((result == render::DepthTilesPass::Result::Taken) == (i == render::VkContext::kFramesInFlight));
            }
            vk.begin_scene(*frame, glm::vec4(0));
            if (i == 0) {
                extent = frame->extent;
                number = vk.frames_begun();
                const float width = static_cast<float>(extent.width);
                const float height = static_cast<float>(extent.height);
                // Pixel coordinates from the top left, and depth as it is: reverse Z.
                view = glm::mat4(1.0f);
                view[0][0] = 2.0f / width;
                view[3][0] = -1.0f;
                view[1][1] = -2.0f / height;
                view[3][1] = 1.0f;
                VkClearAttachment clear{};
                clear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                clear.clearValue.depthStencil.depth = 0.6f;
                const VkClearRect rect{{{0, 0}, frame->extent}, 0, 1};
                vkCmdClearAttachments(frame->cmd, 1, &clear, 1, &rect);
                vkCmdBindPipeline(frame->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                const VkRect2D scissor{
                    {static_cast<std::int32_t>(kHoledTileX * render::DepthTiles::kTile),
                     static_cast<std::int32_t>(kHoledTileY * render::DepthTiles::kTile)},
                    {render::DepthTiles::kTile, render::DepthTiles::kTile}};
                vkCmdSetScissor(frame->cmd, 0, 1, &scissor);
                vkCmdDraw(frame->cmd, 3, 1, 0, 0);
                REQUIRE(vk.after_zone_depth(*frame, [&](VkDescriptorImageInfo depth) {
                    pass.record(*frame, depth, view);
                }));
            }
            REQUIRE(vk.end_frame(*frame).submitted);
        }
        REQUIRE(result == render::DepthTilesPass::Result::Taken);
        tiles.finish();
        CHECK(tiles.view_proj() == view);
        const std::size_t across = render::DepthTiles::across(extent.width);
        const auto values = tiles.tiles();
        CHECK(values[std::size_t{kHoledTileY} * across + kHoledTileX] == doctest::Approx(0.0f));
        CHECK(values[std::size_t{kCoveredTileY} * across + kCoveredTileX] == doctest::Approx(0.6f));
        // Reverse Z: the box at 0.3 is behind the covered tile's 0.6 only, never behind the holed tile's far sample.
        const render::Box holed = box_in_tile(kHoledTileX, kHoledTileY);
        const render::Box covered = box_in_tile(kCoveredTileX, kCoveredTileY);
        CHECK_FALSE(tiles.hides(holed));
        CHECK(tiles.hides(covered));
        CHECK(vk.wait_idle());
        vkDestroyPipeline(device, pipeline, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
    }
}
