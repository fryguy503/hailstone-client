#include <doctest/doctest.h>

#include <cstdint>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "metal_shaders.h"

using namespace hailstone::render::metal;

namespace {

const ShaderInfo& shader_named(std::string_view name) {
    for (const auto& shader : shaders)
        if (shader.name == name) return shader;
    throw std::runtime_error("Missing Metal shader " + std::string(name));
}

const ShaderBinding& descriptor(std::string_view name, std::uint32_t set, std::uint32_t binding) {
    const auto& shader = shader_named(name);
    for (const auto& entry : shader.bindings)
        if (entry.set == set && entry.binding == binding) return entry;
    throw std::runtime_error("Missing descriptor in " + std::string(name));
}

} // namespace

TEST_CASE("Metal resolves SPIR-V modules, including the pinned ImGui backend's embedded bytecode") {
    for (const auto& shader : shaders) {
        CAPTURE(shader.name);
        CHECK(find_shader(shader.hash) == &shader);
        CHECK(shader.x * shader.y * shader.z > 0);
        CHECK(shader.x * shader.y * shader.z <= 1024);
    }
    CHECK(find_shader(0) == nullptr);
    const auto& vertex = shader_named("hs_imgui_vert");
    CHECK(find_shader(2342193825005243850ull) == &vertex);
    CHECK(vertex.push == 18);
    CHECK(vertex.bindings.empty());
    CHECK(find_shader(1272930792925882564ull) == &shader_named("hs_imgui_frag"));
    CHECK(descriptor("hs_imgui_frag", 0, 0).index == 0);
    CHECK(descriptor("hs_imgui_frag", 1, 0).index == 0);
}

TEST_CASE("Metal keeps bindless pairs in a single argument buffer and small arrays in direct slots") {
    const auto check_array = [](std::string_view name, std::uint32_t binding) {
        CAPTURE(name);
        const auto& array = descriptor(name, 0, binding);
        CHECK(array.argument);
        CHECK(array.index == 0);
        CHECK(array.count == 16384);
        CHECK(array.sampler == array.count);
    };
    check_array("hs_zone_frag", 0);
    check_array("hs_zone_light_frag", 0);
    check_array("hs_motion_zone_frag", 0);
    check_array("hs_actor_frag", 3);
    check_array("hs_actor_preview_frag", 3);
    const auto& sky = descriptor("hs_sky_frag", 0, 0);
    CHECK_FALSE(sky.argument);
    CHECK(sky.count == 12);
    const auto& rain = descriptor("hs_precipitation_frag", 0, 0);
    CHECK_FALSE(rain.argument);
    CHECK(rain.count == 16);
    CHECK(rain.sampler == 0);
    CHECK(descriptor("hs_smaa_weights_ultra_frag", 0, 0).count == 1);
}

TEST_CASE("Metal's zone selection supplies the draw buffer for indirect command encoding") {
    const auto& selection = shader_named("hs_zone_visibility_comp");
    CHECK(selection.x * selection.y * selection.z == 64);
    CHECK(selection.push != UINT32_MAX);
    const auto& commands = descriptor(selection.name, 0, 3);
    CHECK_FALSE(commands.argument);
    CHECK(commands.count == 1);
}

// Only Metal's library takes them: the installed SPIR-V, whose hash finds them, stays in 32 bits.
TEST_CASE("Metal's colour shaders are the 16-bit builds") {
    for (const auto* name : {"hs_post_frag", "hs_post_fused_frag", "hs_bloom_down_comp", "hs_bloom_up_comp",
                             "hs_fsr_easu_frag", "hs_fsr_rcas_frag", "hs_tile_zone_frag", "hs_tile_zone_light_frag",
                             "hs_motion_zone_frag", "hs_tile_object_frag", "hs_object_solid_frag", "hs_actor_frag"}) {
        CAPTURE(name);
        CHECK(shader_named(name).half);
    }
    for (const auto* name : {"hs_zone_vert", "hs_zone_depth_frag", "hs_atmosphere_frag", "hs_imgui_frag"}) {
        CAPTURE(name);
        CHECK_FALSE(shader_named(name).half);
    }
}

// Metal refuses a specialization constant's value of the wrong type: with one, the shader's pipelines are not made.
TEST_CASE("Metal knows which of a shader's specialization constants are ints") {
    const auto ints = [](std::string_view name) { return shader_named(name).ints; };
    constexpr std::uint32_t samples = 1u << 1, ground_rings = 1u << 4, scene_pass = 1u << 6;
    // kScenePass (ao_share.glsl) is an int even when the actor's kLampSum and kClearGroundMark are bools.
    for (const auto* name : {"hs_zone_frag", "hs_motion_zone_frag", "hs_object_frag", "hs_motion_object_frag",
                             "hs_actor_frag", "hs_actor_preview_frag", "hs_motion_actor_frag"}) {
        CAPTURE(name);
        CHECK(ints(name) == (samples | scene_pass));
    }
    for (const auto* name : {"hs_tile_zone_frag", "hs_tile_object_frag", "hs_motion_tile_zone_frag",
                             "hs_motion_tile_object_frag"}) {
        CAPTURE(name);
        CHECK(ints(name) == (samples | ground_rings | scene_pass));
    }
    // glslc -O can remove unused constants. The solid builds never write a sample mask.
    for (const auto* name : {"hs_zone_light_frag", "hs_actor_solid_frag", "hs_motion_actor_solid_frag"}) {
        CAPTURE(name);
        CHECK((ints(name) & ~samples) == scene_pass);
    }
    for (const auto* name : {"hs_tile_zone_light_frag", "hs_object_solid_frag", "hs_motion_tile_zone_light_frag",
                             "hs_motion_object_solid_frag"}) {
        CAPTURE(name);
        CHECK((ints(name) & ~samples) == (ground_rings | scene_pass));
    }
    // The plants include ao_share.glsl but never read kScenePass. Flora takes the sample count from frame.params.
    CHECK((ints("hs_flora_frag") & ~(samples | scene_pass)) == 0);
    CHECK((ints("hs_lawn_frag") & ~scene_pass) == 0);
    CHECK(ints("hs_zone_depth_frag") == samples);
    CHECK(ints("hs_atmosphere_frag") == 0);
    CHECK(ints("hs_zone_vert") == 0);
}

TEST_CASE("Metal shades the ground from depth and supplies that map to ambient occlusion") {
    CHECK(shader_named("hs_ground_shade_vert").push == 18);
    CHECK(shader_named("hs_ground_shade_vert").bindings.empty());
    CHECK(shader_named("hs_ground_shade_frag").push == 18);
    CHECK(descriptor("hs_ground_shade_frag", 0, 0).count == 1);
    CHECK(descriptor("hs_ao_frag", 0, 2).count == 1);
}

TEST_CASE("Metal solid scenery needs neither of the scene copies used by water") {
    for (std::uint32_t binding : {1u, 2u}) {
        CHECK_NOTHROW(descriptor("hs_zone_frag", 2, binding));
        CHECK_THROWS_AS(descriptor("hs_zone_light_frag", 2, binding), std::runtime_error);
        CHECK_THROWS_AS(descriptor("hs_motion_tile_zone_light_frag", 2, binding), std::runtime_error);
    }
}

TEST_CASE("Metal temporal tile shaders keep the ring block and the solid pipelines' texture arrays") {
    for (const auto* name : {"hs_motion_tile_zone_frag", "hs_motion_tile_zone_light_frag", "hs_motion_tile_object_frag",
                             "hs_motion_object_solid_frag", "hs_motion_actor_solid_frag"}) {
        CAPTURE(name);
        const auto& shader = shader_named(name);
        CHECK(shader.half);
        const std::string_view stage(name);
        const bool actor = stage.find("actor") != std::string_view::npos;
        const bool zone = stage.find("zone") != std::string_view::npos;
        CHECK(descriptor(name, 0, zone ? 0u : actor ? 3u : 2u).argument);
        if (!actor) CHECK_NOTHROW(descriptor(name, zone ? 2u : 1u, 5));
    }
}

TEST_CASE("Metal has the solid and layered variants its tile memory path loads") {
    for (const auto* name : {"hs_actor_solid_frag", "hs_object_solid_frag"}) {
        CAPTURE(name);
        CHECK(descriptor(name, 0, std::string_view(name) == "hs_actor_solid_frag" ? 3 : 2).argument);
    }
    for (const auto* name : {"hs_zone_point_shadow_layer_vert", "hs_actor_point_shadow_layer_vert",
                             "hs_object_point_shadow_layer_vert"}) {
        CAPTURE(name);
        CHECK(shader_named(name).push == 18);
    }
}

TEST_CASE("Metal keeps the ground layer buffer and both plant vertex shadow maps") {
    for (const auto* name : {"hs_zone_frag", "hs_zone_light_frag", "hs_motion_zone_frag"}) {
        CAPTURE(name);
        CHECK_NOTHROW(descriptor(name, 3, 2));
    }
    for (const auto* name : {"hs_flora_vert", "hs_lawn_vert"}) {
        CAPTURE(name);
        const auto& map = descriptor(name, 1, 4);
        CHECK(map.count == 1);
        CHECK_FALSE(map.argument);
        CHECK(map.sampler != UINT32_MAX);
    }
}

TEST_CASE("Metal reserves independent push and buffer length slots and preserves compute threadgroup shapes") {
    const auto& actor = shader_named("hs_motion_actor_vert");
    CHECK(actor.push == 18);
    CHECK(actor.sizes == 19);
    const auto& tiles = shader_named("hs_depth_tiles_comp");
    CHECK(tiles.x == 8);
    CHECK(tiles.y == 8);
    CHECK(tiles.z == 1);
    const auto& clouds = shader_named("hs_cloud_noise_comp");
    CHECK(clouds.x == 4);
    CHECK(clouds.y == 4);
    CHECK(clouds.z == 4);
    const auto& fsr = shader_named("hs_fsr3_prepare_inputs");
    CHECK(fsr.x == 8);
    CHECK(fsr.y == 8);
    CHECK(fsr.z == 1);
}
