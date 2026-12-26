#include <doctest/doctest.h>

#include <bit>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/vec2.hpp>

#include "assets/model.h"
#include "render/material_state.h"
#include "render/zone_renderer.h"

using namespace hailstone;

// The zone shaders' alpha coverage, compiled as C++ with GLM's float operations (shaders/sample_coverage.glsl).
namespace sample_coverage_test {
using glm::vec2;
using glm::clamp;
using glm::dot;
using glm::floor;
using glm::fract;
using glm::uint;
#include "../shaders/sample_coverage.glsl"
} // namespace sample_coverage_test

// The depth pre-pass draws the opaque pass's materials and takes its alpha from the texture, or 1
// (shaders/zone_depth.frag). The effects whose alpha zone.frag computes another way must stay out of that pass.
TEST_CASE("depth pre-pass: the effects with an alpha of their own are not in the opaque pass") {
    using assets::EqgShader;
    for (EqgShader shader : {EqgShader::Water, EqgShader::LavaH, EqgShader::WaterFall, EqgShader::WldDetail}) {
        assets::Material m;
        m.eqg_shader = shader;
        CHECK(render::material_state(m).pass != 0);
    }
}

TEST_CASE("depth pre-pass: the effects it draws are in the opaque pass") {
    using assets::EqgShader;
    for (EqgShader shader : {EqgShader::None, EqgShader::Chroma, EqgShader::Terrain, EqgShader::Lava, EqgShader::Lava2}) {
        assets::Material m;
        m.eqg_shader = shader;
        CHECK(render::material_state(m).pass == 0);
    }
}

namespace {

std::string read_shader(const char* name) {
    std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/shaders/") + name, std::ios::binary);
    REQUIRE(in);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The calls in a shader's code (not its comments) to a helper that decides a discard: the *_discard helpers
// (lighting.glsl reveal_discard), the alpha test (coverage.glsl alpha_test) and a level of detail's sample mask
// (coverage.glsl lod_fade_samples).
std::set<std::string> discard_helpers(const std::string& source) {
    const std::string code = std::regex_replace(source, std::regex(R"(//[^\n]*)"), "");
    std::set<std::string> found;
    const std::regex call(R"(\b(\w+_discard|alpha_test|lod_fade_samples)\s*\()");
    for (auto it = std::sregex_iterator(code.begin(), code.end(), call); it != std::sregex_iterator(); ++it)
        found.insert((*it)[1].str());
    return found;
}

std::string strip_comments(const std::string& source) {
    return std::regex_replace(source, std::regex(R"(//[^\n]*)"), "");
}

// Every `gl_SampleMask[0] = ...;` statement in a shader's code, whitespace collapsed.
std::vector<std::string> sample_mask_writes(const std::string& source) {
    const std::string code = strip_comments(source);
    std::vector<std::string> found;
    const std::regex write(R"(gl_SampleMask\[0\]\s*=\s*([^;]*);)");
    for (auto it = std::sregex_iterator(code.begin(), code.end(), write); it != std::sregex_iterator(); ++it)
        found.push_back(std::regex_replace((*it)[1].str(), std::regex(R"(\s+)"), " "));
    return found;
}

} // namespace

TEST_CASE("Modern lighting: shadow helpers take the selected entry without copying uniform arrays") {
    // An array parameter makes SPIRV-Cross materialize all entries in thread
    // storage, even when the pixel is outside the selected lamp's reach.
    const auto grid = strip_comments(read_shader("light_grid.glsl"));
    const auto code = strip_comments(read_shader("lighting.glsl")) + grid;
    const std::regex array_parameter(R"(\b(?:mat4|vec4)\s+\w+\s*\[\s*(?:4|8)\s*\]\s*[,)])");
    CHECK_FALSE(std::regex_search(code, array_parameter));
    CHECK(grid.find("shadow_view_proj[cascade]") != std::string::npos);
    CHECK(grid.find("point_shadow_slot[entry].xy") != std::string::npos);
    CHECK(grid.find("point_shadow_light[entry].w") != std::string::npos);
}

TEST_CASE("terrain reactive brightness follows the overlay alpha without changing scene color or additive draws") {
    const auto code = strip_comments(read_shader("zone.frag"));
    const auto color = code.find("o_color = vec4(color, out_alpha);");
    const auto coverage = code.find("visible = mode == 1u ? vec4(color * out_alpha, out_alpha) : o_color;");
    const auto reactive = code.find("o_reactive = reactive_of(visible)");
    REQUIRE(reactive != std::string::npos);
    CHECK(color < coverage);
    CHECK(coverage < reactive);
}

// The colour pass over the pre-pass tests depth equal and writes none: a pixel zone.frag discards that the depth
// shader keeps would hide what is behind it (the isometric camera's cut walls: a hole of clear colour).
TEST_CASE("depth pre-pass: the depth shader discards where zone.frag does") {
    const auto colour = discard_helpers(read_shader("zone.frag"));
    const auto depth = discard_helpers(read_shader("zone_depth.frag"));
    CHECK(colour.count("reveal_discard") == 1);
    // A level of detail's fade: the same samples in both (coverage.glsl lod_fade_samples).
    CHECK(colour.count("lod_fade_samples") == 1);
    for (const auto& helper : colour) {
        INFO("zone.frag calls " << helper << ", zone_depth.frag does not");
        CHECK(depth.count(helper) == 1);
    }
}

// Under MSAA the colour pass over the pre-pass tests depth equal: the two must cover the same samples of an
// alpha-tested edge or a level of detail's fade, so both write one mask, the same, after the alpha test.
TEST_CASE("depth pre-pass: zone.frag and zone_depth.frag write the same sample mask") {
    for (const char* name : {"zone.frag", "zone_depth.frag"}) {
        INFO(name);
        const std::string code = strip_comments(read_shader(name));
        const auto writes = sample_mask_writes(code);
        REQUIRE(writes.size() == 1);
        CHECK(writes[0] == "lod_samples & alpha_coverage_samples(out_alpha, gl_FragCoord.xy)");
        const auto test = code.find("alpha_test(");
        REQUIRE(test != std::string::npos);
        CHECK(test < code.find("gl_SampleMask[0]"));
    }
}

// The zone's light pass (render/zone_light_pass.h) draws zone.frag over the pre-pass with depth test equal, at a
// coarse shading rate: it must write the light at every pixel the colour pass over it reads, so it discards nothing
// (the pre-pass already made the cuts), and it must not write a sample mask at all, which holds RADV's rate at 1 x 1.
TEST_CASE("depth pre-pass: the light pass's zone.frag discards nothing before it writes the light") {
    const std::string code = strip_comments(read_shader("zone.frag"));
    const auto main_at = code.find("void main()");
    const auto light_out = code.find("if (kLightOnly) {", main_at);
    REQUIRE(main_at != std::string::npos);
    REQUIRE(light_out != std::string::npos);
    const std::string before = code.substr(main_at, light_out - main_at);
    const std::regex guarded(R"(if\s*\(([^;]*?)\)\s*discard;)");
    std::size_t discards = 0;
    for (auto at = before.find("discard;"); at != std::string::npos; at = before.find("discard;", at + 1)) ++discards;
    std::size_t checked = 0;
    for (auto it = std::sregex_iterator(before.begin(), before.end(), guarded); it != std::sregex_iterator(); ++it) {
        INFO((*it)[0].str());
        CHECK(std::regex_search((*it)[1].str(), std::regex(R"(^\s*!kLightOnly\s*&&)")));
        ++checked;
    }
    CHECK(discards == checked);
    CHECK(discards > 0);
}

TEST_CASE("depth pre-pass: the solid and light passes cannot discard pixels or mask samples") {
    // zone.frag as the light pass's build sees it: each `#ifndef HAILSTONE_ZONE_LIGHT` block left out (a block of
    // its own, with no #if, #else or #elif inside); no sample mask may be left anywhere.
    std::string light = strip_comments(read_shader("zone.frag"));
    REQUIRE(light.find("gl_SampleMask") != std::string::npos);
    const std::string guard = "#ifndef HAILSTONE_ZONE_LIGHT";
    std::size_t blocks = 0;
    for (auto at = light.find(guard); at != std::string::npos; at = light.find(guard, at)) {
        const auto end = light.find("#endif", at);
        REQUIRE(end != std::string::npos);
        const std::string inside = light.substr(at + guard.size(), end - at - guard.size());
        CHECK(inside.find("#if") == std::string::npos);
        CHECK(inside.find("#el") == std::string::npos);
        light.erase(at, end - at);
        ++blocks;
    }
    CHECK(blocks > 0);
    CHECK(light.find("gl_SampleMask") == std::string::npos);
    CHECK(light.find("discard;") == std::string::npos);
    CHECK(light.find("alpha_test(alpha, pc.params.x, pc.params.y, out_alpha)") != std::string::npos);
    CHECK(light.find("o_color = vec4(color, out_alpha)") != std::string::npos);
    std::ifstream in(HAILSTONE_SOURCE_DIR "/CMakeLists.txt", std::ios::binary);
    REQUIRE(in);
    const std::string cmake{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    CHECK(cmake.find("zone_light.frag shaders/zone.frag -DHAILSTONE_ZONE_LIGHT=1") != std::string::npos);
}

// Fixed-function alpha-to-coverage with discard lost zone geometry on Radeon RX 9070 XT, so no scene pipeline turns it
// on: the opaque shaders write their alpha test's coverage as gl_SampleMask themselves, in every variant.
TEST_CASE("sample coverage: no pipeline uses fixed-function alpha-to-coverage") {
    for (const char* name : {"zone_renderer.cpp", "actor_renderer.cpp", "object_renderer.cpp", "flora_renderer.cpp",
                             "vk_context.cpp"}) {
        INFO(name);
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/src/render/") + name, std::ios::binary);
        REQUIRE(in);
        const std::string code = strip_comments({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
        const std::regex set(R"(alphaToCoverageEnable\s*=\s*([^;]*);)");
        for (auto it = std::sregex_iterator(code.begin(), code.end(), set); it != std::sregex_iterator(); ++it)
            CHECK((*it)[1].str() == "VK_FALSE");
    }
    for (const char* name : {"actor.frag", "object.frag"}) {
        INFO(name);
        const std::string code = strip_comments(read_shader(name));
        const auto writes = sample_mask_writes(code);
        REQUIRE(writes.size() == 1);
        CHECK(writes[0].find("alpha_coverage_samples(out_alpha, gl_FragCoord.xy)") != std::string::npos);
        const auto write = code.find("gl_SampleMask[0]");
        CHECK(code.find("alpha_test(") < write);
        // Not inside a variant's #if: the scene's shader writes it too. Only the variant for parts without an alpha
        // test leaves it out (tests/tile_memory_test.cpp).
        const auto opened = code.rfind("#if", write);
        const auto closed = code.rfind("#endif", write);
        CHECK((opened == std::string::npos || (closed != std::string::npos && closed > opened) ||
               code.compare(opened, 23, "#ifndef HAILSTONE_SOLID") == 0));
    }
}

TEST_CASE("sample coverage: an alpha covers its share of the samples") {
    using sample_coverage_test::coverage_sample_mask;
    for (int count : {2, 4, 8}) {
        INFO("samples " << count);
        const auto all = static_cast<unsigned>((1 << count) - 1);
        for (float alpha : {0.0f, 0.1f, 0.25f, 0.5f, 0.6f, 0.75f, 0.9f, 1.0f}) {
            INFO("alpha " << alpha);
            const float want = alpha * static_cast<float>(count);
            double sum = 0.0;
            int pixels = 0;
            for (int y = 0; y < 64; ++y) {
                for (int x = 0; x < 64; ++x) {
                    const glm::vec2 frag(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
                    const auto mask = static_cast<unsigned>(coverage_sample_mask(alpha, frag, count));
                    REQUIRE((mask & ~all) == 0u);
                    const int bits = std::popcount(mask);
                    // Rounded by the pixel's noise: the share below or above, never further.
                    CHECK(static_cast<float>(bits) >= std::floor(want) - 1e-4f);
                    CHECK(static_cast<float>(bits) <= std::ceil(want) + 1e-4f);
                    if (alpha == 0.0f) CHECK(mask == 0u);
                    if (alpha == 1.0f) CHECK(mask == all);
                    sum += bits;
                    ++pixels;
                }
            }
            // Over many pixels the samples average to the alpha.
            CHECK(std::abs(sum / pixels - static_cast<double>(want)) < 0.15);
        }
    }
    // Out-of-range alpha clamps to none or all.
    CHECK(coverage_sample_mask(-0.5f, glm::vec2(3.5f, 7.5f), 4) == 0);
    CHECK(coverage_sample_mask(1.5f, glm::vec2(3.5f, 7.5f), 4) == 15);
}

// A faded-out lawn blade has zero height (shaders/lawn.vert blade_at): its rise must not divide by it, or 0/0 sends
// a NaN to gl_Position and the previous frame's position.
TEST_CASE("lawn: a zero-height blade does not divide by its height") {
    const std::string code = strip_comments(read_shader("lawn.vert"));
    CHECK(code.find("(height * height)") == std::string::npos);
    const std::regex guarded(R"(if\s*\(\s*height\s*>\s*0\.0\s*\)\s*bend_fraction\s*=\s*reach\s*/\s*height\s*;)");
    CHECK(std::regex_search(code, guarded));
    // No other division by the height.
    const std::regex divide(R"(/\s*height\b)");
    CHECK(std::distance(std::sregex_iterator(code.begin(), code.end(), divide), std::sregex_iterator()) == 1);
}

// The lamps' shadows on the grass and the plants: one place a blade or plant, its root, so its vertices agree, and the
// Direct3D 12 build, which has no light shadow cubes, never names the map.
TEST_CASE("plants: the lamps' shadow is looked up at the root, and left out without the cubes") {
    const std::regex off(R"(#ifndef HAILSTONE_NO_LAMP_SHADOWS[\s\S]*?#endif)");
    for (const auto& plant : {std::pair{"lawn.vert", "root"}, std::pair{"flora.vert", "foot"}}) {
        const char* name = plant.first;
        const char* root = plant.second;
        CAPTURE(name);
        const std::string code = strip_comments(read_shader(name));
        const std::regex lookup(std::string(R"(plant_shadowed_light\(c, point_map,[^;]*)") +
                                R"(lighting\.lights\[i\],\s*)" + root + R"(,\s*shadow_share\);)");
        CHECK(std::regex_search(code, lookup));
        CHECK(std::regex_replace(code, off, "").find("point_map") == std::string::npos);
    }
}

// display.depth_prepass is switched in the game (the Options window, ZoneRenderer::set_depth_prepass) from one frame
// to the next: a zone builds the pre-pass's pipelines whether it is on or not, and draws it only when it is.
TEST_CASE("depth pre-pass: drawn when switched on, its pipelines built, in the modern lighting") {
    using render::ZoneRenderer;
    CHECK(ZoneRenderer::prepass_draws(true, true, true));
    CHECK_FALSE(ZoneRenderer::prepass_draws(false, true, true));  // switched off
    CHECK_FALSE(ZoneRenderer::prepass_draws(true, false, true));  // a neighbour zone, or no zone_depth.frag.spv
    CHECK_FALSE(ZoneRenderer::prepass_draws(true, true, false));  // the classic lighting has nothing to save
}

// Over the pre-pass the zone's colour pass writes no depth, so it may follow the opaque objects and characters; not
// where WLD details blend over the background, which write no depth either.
TEST_CASE("depth pre-pass: the zone is coloured after the opaque objects only over the pre-pass") {
    using render::ZoneRenderer;
    CHECK(ZoneRenderer::colour_after_opaque(true, false));
    CHECK_FALSE(ZoneRenderer::colour_after_opaque(false, false)); // no pre-pass: the zone writes its own depth
    CHECK_FALSE(ZoneRenderer::colour_after_opaque(true, true));   // details over the background
    CHECK_FALSE(ZoneRenderer::colour_after_opaque(false, true));
}

// Where WLD details blend over the background, it goes under them: after the pre-pass where one ran, else first.
TEST_CASE("depth pre-pass: the background follows the pre-pass only where details blend over it") {
    using render::ZoneRenderer;
    CHECK(ZoneRenderer::background_after_prepass(true, true));
    CHECK_FALSE(ZoneRenderer::background_after_prepass(false, true));  // no pre-pass: drawn first
    CHECK_FALSE(ZoneRenderer::background_after_prepass(true, false));  // after the opaque zone, as before
    CHECK_FALSE(ZoneRenderer::background_after_prepass(false, false));
}

TEST_CASE("depth pre-pass: both UI packs' Options windows offer the switch") {
    for (const char* pack : {"modern", "gamepad"}) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/") + pack + "/options.lua", std::ios::binary);
        REQUIRE(in);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        INFO(pack);
        CHECK(text.find("\"depth_prepass\"") != std::string::npos);
    }
}

TEST_CASE("depth pre-pass: only a draw whose pixel shader decides nothing goes without one") {
    using R = render::ZoneRenderer;
    CHECK(R::depth_is_solid(0.0f, false, false));
    CHECK(R::depth_is_solid(-1.0f, false, false));
    CHECK(R::depth_is_solid(std::numeric_limits<float>::quiet_NaN(), false, false));
    CHECK_FALSE(R::depth_is_solid(0.5f, false, false));
    CHECK_FALSE(R::depth_is_solid(0.0f, true, false));
    CHECK_FALSE(R::depth_is_solid(0.0f, false, true));
}

// A new way for zone_depth.frag to drop or mask a pixel must also be weighed in ZoneRenderer::depth_is_solid.
TEST_CASE("depth pre-pass: the ways the depth shader drops or masks a pixel are the known three") {
    const std::string source = read_shader("zone_depth.frag");
    CHECK(discard_helpers(source) == std::set<std::string>{"reveal_discard", "lod_fade_samples", "alpha_test"});
    const std::string code = strip_comments(source);
    std::size_t discards = 0;
    for (auto at = code.find("discard;"); at != std::string::npos; at = code.find("discard;", at + 1)) ++discards;
    CHECK(discards == 3);
    CHECK(sample_mask_writes(source).size() == 1);
}

// A new way for zone.vert to move a vertex with time must also be weighed in ZoneRenderer::list_unsteady_chunks: the
// hidden characters are tested against a depth of an earlier frame.
TEST_CASE("depth pre-pass: the ways the zone's vertices move by themselves are the known three") {
    const std::string code = strip_comments(read_shader("zone.vert"));
    const std::regex call(R"((\w+)\([^()]*scene\.time\b)");
    std::set<std::string> movers;
    std::size_t calls = 0, uses = 0;
    for (auto it = std::sregex_iterator(code.begin(), code.end(), call); it != std::sregex_iterator(); ++it, ++calls)
        movers.insert((*it)[1].str());
    for (auto at = code.find("scene.time"); at != std::string::npos; at = code.find("scene.time", at + 1)) ++uses;
    // wind_normal turns a flag's normal with wind_offset's ripple; it moves nothing.
    CHECK(movers == std::set<std::string>{"scenery_position", "wind_normal", "wind_offset"});
    CHECK(calls == uses);
    // The third: an animated object's rows, written each frame (animate_instances).
    CHECK(code.find("instance_point(motion_point(in_position, motion, 0)") != std::string::npos);
    CHECK(code.find("gl_Position = scene_clip(scene.view_proj, vec4(p, 1.0));") != std::string::npos);
}

TEST_CASE("depth pre-pass: a solid draw's sample mask is every sample, as with no pixel shader") {
    for (int count : {1, 2, 4, 8}) {
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                const glm::vec2 frag(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
                CHECK(sample_coverage_test::coverage_sample_mask(1.0f, frag, count) == (1 << count) - 1);
            }
    }
}
