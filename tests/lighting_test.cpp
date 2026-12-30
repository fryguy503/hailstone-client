// game/light_list.h and render/scene_lighting.h: the enhanced lighting mode's lights and the block the shaders read.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include <glm/common.hpp>
#include <glm/trigonometric.hpp>
#include <glm/geometric.hpp>
#include <glm/integer.hpp>
#include <glm/packing.hpp>
#include <glm/vec2.hpp>

#include "app/light_tweaks.h"
#include "assets/model.h"
#include "game/fog.h"
#include "game/inventory.h"
#include "assets/spell_effects.h"
#include "game/light_list.h"
#include "game/world_state.h"
#include "game/particles.h"
#include "game/scene_light.h"
#include "game/sky_clock.h"
#include "game/weather.h"
#include "render/daylight_fill.h"
#include "render/ambient_probe.h"
#include "render/actor_surface.h"
#include "render/atmosphere.h"
#include "render/object_renderer.h"
#include "render/particle_renderer.h"
#include "render/scene_lighting.h"
#include "render/vk_context.h"
#include "render/weather_renderer.h"
#include "render/zone_surface.h"

using namespace hailstone;

TEST_CASE("Dropped EQG equipment keeps archive-qualified native maps and the held surface channels") {
    assets::Material m;
    m.frames = {"metal.dds"};
    m.item_archive = std::make_shared<const std::string>("one.eqg");
    auto& e = m.effect;
    e.normal_map = "metal_n.dds";
    e.packed_normal = e.glow = e.reflective = true;
    e.textures = {"pearl.dds"};
    e.shininess = 53.0f;
    e.gloss = 0.25f;
    e.env_strength = 1.4f;
    CHECK(render::object_normal_name(m) == "metal_n.dds");
    CHECK(render::object_environment_name(m) == "pearl.dds");
    CHECK(render::object_surface_key(m, false) == "one.eqg:metal_n.dds#data");
    CHECK(render::object_surface_key(m, true) == "one.eqg:pearl.dds#env");
    m.item_archive = std::make_shared<const std::string>("two.eqg");
    CHECK(render::object_surface_key(m, true) == "two.eqg:pearl.dds#env");
    for (const auto shader : {assets::EqgShader::None, assets::EqgShader::Alpha, assets::EqgShader::Chroma}) {
        m.eqg_shader = shader;
        const auto held = render::actor_surface(e, 7, 11);
        const auto object = render::object_surface(m, 7, 11);
        CHECK(object.normal == held.slots.x);
        CHECK((object.flags >> 16) == held.slots.y);
        CHECK(((object.flags >> 4) & 15u) == held.slots.z);
        CHECK((object.flags & 15u) == 0); // placement, fog and unlit flags stay independent
        CHECK(((object.flags >> 8) & 255u) == 255u); // the held shader clamps strength at one
        CHECK(glm::unpackHalf2x16(std::bit_cast<std::uint32_t>(object.shine)) == glm::vec2(held.params));
    }
    const auto missing_normal = render::object_surface(m, 0, 11);
    CHECK(missing_normal.normal == 0);
    CHECK(((missing_normal.flags >> 4) & 15u) == render::kActorSurfaceReflective);
    const auto missing_environment = render::object_surface(m, 7, 0);
    CHECK((missing_environment.flags >> 8) == 0);
    CHECK((missing_environment.flags & (render::kActorSurfaceGlow << 4)) != 0);
    CHECK(render::object_surface(m, 0, 0).flags == 0);
    CHECK(render::object_surface(m, 65536, 65536).flags == 0);
    e.env_strength = std::numeric_limits<float>::infinity();
    CHECK(render::object_environment_name(m).empty());
    e.env_strength = 0.5f;
    CHECK(((render::object_surface(m, 7, 11).flags >> 8) & 255u) == 128);
    e.textures[0] = e.normal_map;
    CHECK(render::object_surface_key(m, false) != render::object_surface_key(m, true));
    for (auto shader : {assets::EqgShader::AddAlpha, assets::EqgShader::Water, assets::EqgShader::Lava2}) {
        m.eqg_shader = shader;
        CHECK(render::object_surface_key(m, false).empty());
        CHECK(render::object_surface_key(m, true).empty());
        CHECK(render::object_surface(m, 7, 11).flags == 0);
    }
}

TEST_CASE("Object colour passes split depth writers from glass and glows without drawing a part twice") {
    using render::ObjectPhase;
    for (int pass = 0; pass < 3; ++pass) {
        CHECK(render::object_pass_in_phase(pass, ObjectPhase::All));
        CHECK(render::object_pass_in_phase(pass, ObjectPhase::Opaque) == (pass == 0));
        CHECK(render::object_pass_in_phase(pass, ObjectPhase::Translucent) == (pass != 0));
    }
}

TEST_CASE("actor packed surface channels require a loaded map and retain authored gloss and glow") {
    assets::EffectParams effect;
    effect.packed_normal = effect.glow = true;
    const auto missing = render::actor_surface(effect, 0, 0);
    CHECK(missing.slots.z == 0);
    const auto loaded = render::actor_surface(effect, 7, 0);
    CHECK(loaded.slots.x == 7);
    CHECK(loaded.slots.z == (render::kActorSurfacePackedNormal | render::kActorSurfaceGlow |
                             render::kActorSurfaceSpecular));
    effect.packed_normal = effect.glow = false;
    CHECK(render::actor_surface(effect, 7, 0).slots.z == 0);
}

TEST_CASE("Classic lighting releases shadow budgets and restores the player's Modern choices") {
    render::SceneOptions saved;
    saved.light_shadows = 5;
    saved.shadow_size = 1024;
    saved.modern_lighting = false;
    saved.ao_half = false; // the full-size AO: the targets below are the AO's at the scene's size
    const auto classic = render::lighting_budgets(saved);
    CHECK(classic.light_shadows == 0);
    CHECK(classic.shadow_size == 0);
    CHECK(render::scene_target_use(classic) == render::SceneTargetUse{false, false, false, false, false});
    saved.modern_lighting = true;
    const auto modern = render::lighting_budgets(saved);
    CHECK(modern.light_shadows == 5);
    CHECK(modern.shadow_size == 1024);
    CHECK(render::scene_target_use(modern) == render::SceneTargetUse{true, true, true, false, false});
    saved.ambient_occlusion = false;
    saved.bloom = 0.0f;
    CHECK(render::scene_target_use(saved) == render::SceneTargetUse{true, false, false, false, false});
}

TEST_CASE("Half-size AO is on by default, in the modern lighting with the AO") {
    const render::SceneOptions defaults;
    CHECK(defaults.ao_half);
    CHECK(render::scene_target_use(defaults).ao_half == (defaults.modern_lighting && defaults.ambient_occlusion));
    render::SceneOptions modern;
    modern.modern_lighting = true;
    modern.ambient_occlusion = true;
    CHECK(render::scene_target_use(modern) == render::SceneTargetUse{true, true, modern.bloom > 0.0f, true, false});
}

TEST_CASE("Half-size AO counts as a change of targets only while the AO is in use") {
    render::SceneOptions options;
    options.ao_half = true;
    options.ambient_occlusion = false;
    CHECK_FALSE(render::scene_target_use(options).ao_half);
    options.ambient_occlusion = true;
    options.modern_lighting = false;
    CHECK_FALSE(render::scene_target_use(options).ao_half);
    options.modern_lighting = true;
    CHECK(render::scene_target_use(options).ao_half);

    render::SceneOptions full = options;
    full.ao_half = false;
    CHECK_FALSE(render::scene_target_use(full).ao_half);
    CHECK(render::scene_target_use(full) != render::scene_target_use(options));
}

TEST_CASE("The zone light pass's target counts as a change of targets only where the pass can run") {
    render::SceneOptions options;
    options.modern_lighting = true;
    options.depth_prepass = true;
    options.upscaler = render::Upscaler::Fsr1;
    CHECK_FALSE(render::scene_target_use(options).zone_light); // off by default
    options.zone_light = render::ZoneLightRate::Quad;
    CHECK(render::scene_target_use(options).zone_light);
    render::SceneOptions combined = options;
    combined.msaa = 1;
    combined.smaa = render::kDefaultSmaaPreset;
    CHECK(render::smaa_running(combined.smaa, combined.msaa, combined.upscaler) == combined.smaa);
    CHECK(render::scene_target_use(combined).zone_light);
    render::SceneOptions off = options;
    off.zone_light = render::ZoneLightRate::Off;
    CHECK(render::scene_target_use(off) != render::scene_target_use(options));
    // A rate for another rate keeps the target.
    render::SceneOptions wide = options;
    wide.zone_light = render::ZoneLightRate::Wide;
    CHECK(render::scene_target_use(wide) == render::scene_target_use(options));
    render::SceneOptions no_prepass = options;
    no_prepass.depth_prepass = false;
    CHECK_FALSE(render::scene_target_use(no_prepass).zone_light);
    render::SceneOptions classic = options;
    classic.modern_lighting = false;
    CHECK_FALSE(render::scene_target_use(classic).zone_light);
    // Every upscaler keeps the target: the pass runs at the render size under the temporal ones too.
    for (render::Upscaler upscaler : {render::Upscaler::Taa, render::Upscaler::Fsr3, render::Upscaler::External}) {
        render::SceneOptions temporal = options;
        temporal.upscaler = upscaler;
        INFO(std::string(render::upscaler_name(upscaler)));
        CHECK(render::scene_target_use(temporal).zone_light);
        CHECK(render::scene_target_use(temporal) == render::scene_target_use(options));
    }
}

TEST_CASE("The calm distance is part of the scene's options and left out after a lost device") {
    const render::SceneOptions options;
    CHECK(options.far_steady);
    render::SceneOptions off = options;
    off.far_steady = false;
    CHECK_FALSE(off == options); // a change the history starts again for
    render::SceneOptions lost = options;
    lost.limit_after_device_loss();
    CHECK_FALSE(lost.far_steady);
}

namespace carried_even_test {
using glm::smoothstep;
#include "../shaders/carried_even.glsl"
} // namespace carried_even_test

TEST_CASE("A carried light lights the character carrying it evenly, then by its facing further out") {
    using namespace carried_even_test;
    // Inside the carrier (the light 4 units over its place, the head within a few units): the facing counts for nothing.
    CHECK(carried_light_evenness(0.0f) == 1.0f);
    CHECK(carried_light_evenness(kCarriedEvenNear) == 1.0f);
    // Out past kCarriedEvenFar (another character a few steps away): the light's facing as for any other light.
    CHECK(carried_light_evenness(kCarriedEvenFar) == 0.0f);
    CHECK(carried_light_evenness(40.0f) == 0.0f);
    // Between, it eases without a step.
    const float mid = carried_light_evenness((kCarriedEvenNear + kCarriedEvenFar) * 0.5f);
    CHECK(mid == doctest::Approx(0.5f));
    CHECK(carried_light_evenness(9.0f) > carried_light_evenness(10.0f));
    // The character shader uses it on the carried lights alone.
    std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/shaders/actor.frag"), std::ios::binary);
    REQUIRE(in);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    CHECK(text.find("#include \"carried_even.glsl\"") != std::string::npos);
    CHECK(text.find("float even = float(i) + 0.5 < lighting.carried.x") != std::string::npos);
    CHECK(text.find("? lighting.carried.w * carried_light_evenness(") != std::string::npos);
    // 15 % of the way to even by default, for every view the scene lighting is made for (/debug_light_carriedlight
    // changes it).
    const render::SceneLighting lit = render::make_scene_lighting({}, {}, 0, render::LightingMode::Modern, {});
    CHECK(lit.carried.w == render::kCarriedLightEven);
    CHECK(render::kCarriedLightEven == 0.15f);
}

TEST_CASE("Half-size AO: both UI packs' Options windows offer the switch") {
    for (const char* pack : {"modern", "gamepad"}) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/") + pack + "/options.lua", std::ios::binary);
        REQUIRE(in);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        INFO(pack);
        CHECK(text.find("\"ao_half\"") != std::string::npos);
    }
}

TEST_CASE("actor armor surfaces: defaults keep the old path; optional maps and material highlights stay distinct") {
    assets::EffectParams effect;
    CHECK_FALSE(render::has_actor_surface(effect));
    const auto plain = render::actor_surface(effect, 0, 0);
    CHECK(plain.slots == glm::uvec4(0));
    CHECK(plain.params == glm::vec4(40.0f, 0.2f, 0.0f, 0.0f));

    effect.normal_map = "armor_n.dds";
    effect.specular = true;
    effect.reflective = true;
    effect.shininess = 80.0f;
    effect.gloss = 0.4f;
    effect.env_strength = 0.8f;
    REQUIRE(render::has_actor_surface(effect));
    const auto mapped = render::actor_surface(effect, 7, 11);
    CHECK(mapped.params == glm::vec4(80.0f, 0.4f, 0.8f, 0.0f));
    CHECK(mapped.slots.x == 7);
    CHECK(mapped.slots.y == 11);
    CHECK(mapped.slots.z == (render::kActorSurfaceSpecular | render::kActorSurfaceReflective));
    // A missing cube suppresses reflection without dropping the authored highlight or inventing a sky texture.
    const auto missing = render::actor_surface(effect, 0, 0);
    CHECK(missing.slots.x == 0); // the shader then uses the pack's normal, when present
    CHECK(missing.slots.z == render::kActorSurfaceSpecular);
    effect.reflective = false;
    CHECK(render::actor_surface(effect, 7, 11).slots.z == render::kActorSurfaceSpecular);
}

namespace actor_uv_test {
using glm::pow;
using glm::clamp;
using glm::dot;
using glm::vec2;
using glm::vec3;
using render::ActorSurface;
#include "../shaders/actor_surface.glsl"
} // namespace actor_uv_test

TEST_CASE("Actor material hints leave unlabelled surfaces alone and scatter only coloured sunlight") {
    using namespace actor_uv_test;
    using render::ActorMaterial;
    using render::actor_material;
    CHECK(actor_material("hero_PLATE02.dds") == ActorMaterial::Metal);
    CHECK(actor_material("fur-2") == ActorMaterial::Fur);
    CHECK(actor_material("red_leather") == ActorMaterial::Leather);
    CHECK(actor_material("robe01.bmp") == ActorMaterial::Cloth);
    CHECK(actor_material("face") == ActorMaterial::Skin);
    CHECK(actor_material("BEACH0001.bmp") == ActorMaterial::Fur);
    CHECK(actor_material("beach_sand.bmp") == ActorMaterial::Plain);
    CHECK(actor_material("humch0301.bmp") == ActorMaterial::Metal);
    CHECK(actor_material("huflg0101.bmp") == ActorMaterial::Leather);
    CHECK(actor_material("orcch0301.bmp") == ActorMaterial::Plain);
    CHECK(actor_material("chair_surface") == ActorMaterial::Plain);
    ActorSurface s;
    const vec3 red(1, 0, 0);
    CHECK(actor_material_light(s, red, 1, 1) == vec3(0));
    for (auto kind : {ActorMaterial::Cloth, ActorMaterial::Skin, ActorMaterial::Fur}) {
        s.slots.z = static_cast<unsigned>(kind) << 11;
        const auto scattered = actor_material_light(s, red, 0.4f, 0.7f);
        CHECK(scattered.x > 0);
        CHECK(scattered.y == 0);
        CHECK(scattered.z == 0);
        CHECK(actor_material_light(s, red, -1, 1) == vec3(0));
    }
    s.slots.z = static_cast<unsigned>(ActorMaterial::Leather) << 11;
    auto leather = actor_material_light(s, red, 1, 1);
    s.slots.z = static_cast<unsigned>(ActorMaterial::Metal) << 11;
    CHECK(actor_material_light(s, red, 1, 1).x > leather.x);
    CHECK(actor_material_light(s, red, 1, 0) == vec3(0));
}

TEST_CASE("Actor sky reflections leave unmarked silhouettes matte and respect material gloss") {
    using namespace actor_uv_test;
    ActorSurface surface;
    for (float facing : {-0.1f, 0.0f, 0.5f, 1.0f})
        CHECK(actor_sky_weight(surface, surface.params.y, 1.0f, facing) == 0.0f);
    const float mapped = actor_sky_weight(surface, 0.0f, 0.5f, 0.0f);
    CHECK(mapped > 0.0f);
    CHECK(mapped <= 0.071f);
    CHECK(actor_sky_weight(surface, 0.0f, 0.9f, 0.0f) < mapped);
    surface.slots.z = render::kActorSurfaceSpecular;
    CHECK(actor_sky_weight(surface, 0.0f, 0.5f, 0.0f) == 0.0f);
    CHECK(actor_sky_weight(surface, 1.0f, 1.0f, 0.0f) > mapped);
    CHECK(actor_sky_weight(surface, 1.0f, 1.0f, 1.0f) == doctest::Approx(0.04));
    surface.slots.z |= render::kActorSurfaceReflective;
    CHECK(actor_sky_weight(surface, 1.0f, 0.5f, 0.0f) == 0.0f);
}

TEST_CASE("actor cutouts: the shadow takes the animated colour coordinates and the waterfall's alpha track") {
    using namespace actor_uv_test;
    ActorSurface surface;
    const vec2 uv(0.25f, 0.5f);
    CHECK(actor_alpha_uv(surface, uv, 2.0f) == uv);
    surface.slots.z = render::kActorSurfaceAnimated;
    const glm::mat3 transform({0, 1, 0}, {-1, 0, 0}, {1, 0, 1});
    render::set_actor_surface_look(surface, glm::vec4(0.5f), transform);
    CHECK(actor_color_uv(surface, uv, 2.0f) == vec2(0.5f, 0.25f));
    CHECK(actor_alpha_uv(surface, uv, 2.0f) == actor_color_uv(surface, uv, 2.0f));
    surface.slots.z = render::kActorSurfaceWaterFall;
    surface.slide = {0.25f, 0.0f, 0.0f, -0.125f};
    CHECK(actor_color_uv(surface, uv, 2.0f) == vec2(0.75f, 0.5f));
    CHECK(actor_alpha_uv(surface, uv, 2.0f) == vec2(0.25f, 0.25f));
}

TEST_CASE("actor armor surfaces: malformed scalars and a full frame cannot produce invalid shader indexes") {
    assets::EffectParams effect;
    effect.shininess = std::numeric_limits<float>::quiet_NaN();
    effect.gloss = std::numeric_limits<float>::infinity();
    effect.env_strength = -1.0f;
    const auto bounded = render::actor_surface(effect, 0, 0);
    CHECK(bounded.params == glm::vec4(40.0f, 0.2f, 0.0f, 0.0f));
    effect.shininess = 0.0f;
    effect.gloss = -4.0f;
    effect.env_strength = std::numeric_limits<float>::max();
    CHECK(render::actor_surface(effect, 0, 0).params == glm::vec4(1.0f, 0.0f, 16.0f, 0.0f));
    CHECK(render::actor_surface_range(1, 3) == 1);
    CHECK(render::actor_surface_range(render::kMaxActorSurfaces - 1, 1) == render::kMaxActorSurfaces - 1);
    CHECK_FALSE(render::actor_surface_range(render::kMaxActorSurfaces - 1, 2));
    CHECK_FALSE(render::actor_surface_range(0, 1)); // zero belongs to the old material path
    CHECK_FALSE(render::actor_surface_range(render::kMaxActorSurfaces, 0));
    CHECK_FALSE(render::actor_surface_range(1, std::numeric_limits<std::size_t>::max()));
    // Every permitted table index survives the unused push-constant float word without rounding or denormals.
    const auto last = render::kMaxActorSurfaces - 1;
    CHECK(static_cast<std::uint32_t>(static_cast<float>(last)) == last);
}

// The shader's own kernel, compiled as C++ with GLM's float operations (shaders/ao_kernel.glsl).
namespace ao_kernel_test {
using glm::cos;
using glm::sin;
using glm::vec3;
using glm::dot;
using glm::min;
using glm::max;
using glm::clamp;
using glm::inversesqrt;
using glm::abs;
using glm::smoothstep;
using glm::sqrt;
#include "../shaders/ao_kernel.glsl"
}

// The AO depth mips' layout, compiled as C++ with GLM's integer operations (shaders/ao_depth_mips.glsl).
namespace ao_depth_mips_test {
using glm::clamp;
using glm::findMSB;
using glm::ivec2;
using glm::min;
using glm::vec2;
#include "../shaders/ao_depth_mips.glsl"
}

namespace shadow_filter_test {
using glm::vec2;
using glm::floor;
#include "../shaders/shadow_filter.glsl"

// A hardware-filtered depth comparison on a `size` x `size` map, as the shadow sampler does it: the four texels
// round `uv` compared (lit where `ref` <= their depth), weighed bilinearly; outside the map the border is lit.
float compare_bilinear(const std::vector<float>& map, int size, glm::vec2 uv, float ref) {
    const glm::vec2 s = uv * static_cast<float>(size) - 0.5f;
    const glm::vec2 base = glm::floor(s), f = s - base;
    auto lit = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= size || y >= size) return 1.0f;
        return ref <= map[static_cast<std::size_t>(y * size + x)] ? 1.0f : 0.0f;
    };
    const int x = static_cast<int>(base.x), y = static_cast<int>(base.y);
    return (1 - f.x) * (1 - f.y) * lit(x, y) + f.x * (1 - f.y) * lit(x + 1, y) + (1 - f.x) * f.y * lit(x, y + 1) +
           f.x * f.y * lit(x + 1, y + 1);
}
} // namespace shadow_filter_test

TEST_CASE("shadow filter: four lookups give the 3 x 3 grid's average") {
    using namespace shadow_filter_test;
    constexpr int kSize = 16;
    const float inv = 1.0f / static_cast<float>(kSize);
    // A map with edges every way: a hashed depth per texel.
    std::vector<float> map(kSize * kSize);
    for (int i = 0; i < kSize * kSize; ++i) map[static_cast<std::size_t>(i)] = static_cast<float>((i * 7919) % 101) / 100.0f;
    int checked = 0;
    for (int yi = 0; yi < 41; ++yi)
        for (int xi = 0; xi < 41; ++xi)
            for (float ref : {0.2f, 0.5f, 0.85f}) {
                // Across the whole map and past its edges, at places between texel centres.
                const glm::vec2 uv(-0.05f + 1.1f * static_cast<float>(xi) / 40.0f + 0.0013f,
                                   -0.05f + 1.1f * static_cast<float>(yi) / 40.0f + 0.0007f);
                float nine = 0.0f;
                for (int y = -1; y <= 1; ++y)
                    for (int x = -1; x <= 1; ++x)
                        nine += compare_bilinear(map, kSize, uv + glm::vec2(x, y) * inv, ref);
                nine /= 9.0f;
                const ShadowTaps t = shadow_taps(uv, inv);
                CHECK(t.near_w.x + t.far_w.x == doctest::Approx(3.0f));
                const float four = (t.near_w.x * t.near_w.y * compare_bilinear(map, kSize, t.near_uv, ref) +
                                    t.far_w.x * t.near_w.y * compare_bilinear(map, kSize, {t.far_uv.x, t.near_uv.y}, ref) +
                                    t.near_w.x * t.far_w.y * compare_bilinear(map, kSize, {t.near_uv.x, t.far_uv.y}, ref) +
                                    t.far_w.x * t.far_w.y * compare_bilinear(map, kSize, t.far_uv, ref)) /
                                   9.0f;
                CHECK(four == doctest::Approx(nine).epsilon(1e-4));
                ++checked;
            }
    CHECK(checked == 41 * 41 * 3);
}

// render/shadows.h kShadowReadMargin: the four lookups lie within one filter step (`inv` times the soft edge's
// scale) of the point, whatever its place between texel centres.
TEST_CASE("shadow filter: the four lookups lie within one filter step of the point") {
    using namespace shadow_filter_test;
    constexpr int kSize = 64;
    constexpr int kSteps = 50;
    for (float scale : {0.72f, 1.0f, 2.3f}) {
        const float step = scale / static_cast<float>(kSize);
        for (int i = 0; i <= kSteps; ++i) {
            const float u = 0.3f + step * static_cast<float>(i) / static_cast<float>(kSteps);
            const ShadowTaps t = shadow_taps(glm::vec2(u, 0.5f), step);
            CHECK(std::abs(t.near_uv.x - u) <= step * 1.0001f);
            CHECK(std::abs(t.far_uv.x - u) <= step * 1.0001f);
        }
    }
}

// The classic lighting's maths, the shaders' own (shaders/classic_light.glsl), compiled as C++.
namespace classic_light_test {
using glm::vec3;
using glm::dot;
using glm::max;
using glm::clamp;
using glm::exp;
using glm::pow;
#include "../shaders/classic_light.glsl"
}

TEST_CASE("classic_region_light: the vs_1_1 region light, saturated, the sun weighed by the vertex alpha") {
    using classic_light_test::classic_region_light;
    const glm::vec3 c(0.2f), ambient(0.1f), special(0.05f), bounce(0.0f), sun(0.5f);
    const glm::vec3 dn(0.0f, 0.0f, -1.0f); // the light's way: down
    const glm::vec3 up(0.0f, 0.0f, 1.0f), side(1.0f, 0.0f, 0.0f), none(0.0f);
    CHECK(classic_region_light(c, 1.0f, up, ambient, special, bounce, sun, dn).x == doctest::Approx(0.85f));
    CHECK(classic_region_light(c, 1.0f, side, ambient, special, bounce, sun, dn).x == doctest::Approx(0.35f));
    // A mesh without normals takes no sun (the smooth path's zero normal).
    CHECK(classic_region_light(c, 1.0f, none, ambient, special, bounce, sun, dn).x == doctest::Approx(0.35f));
    // Indoors (alpha 0) neither the ambient nor the sun.
    CHECK(classic_region_light(c, 0.0f, up, ambient, special, bounce, sun, dn).x == doctest::Approx(0.25f));
    CHECK(classic_region_light(glm::vec3(0.9f), 1.0f, up, ambient, special, bounce, sun, dn).x == 1.0f);
}

TEST_CASE("soft_highlights: display values to 0.8 as they were, the rest rolled off below white") {
    using classic_light_test::soft_highlight;
    auto display = [](float linear) { return std::pow(linear, 1.0f / 2.2f); };
    auto linear = [](float d) { return std::pow(d, 2.2f); };
    for (float d : {0.0f, 0.1f, 0.5f, 0.79f}) CHECK(soft_highlight(linear(d)) == linear(d));
    CHECK(display(soft_highlight(linear(1.0f))) == doctest::Approx(0.926f).epsilon(0.002));
    CHECK(display(soft_highlight(linear(1.5f))) == doctest::Approx(0.994f).epsilon(0.002));
    // Continuous at the knee, rising, and never past white.
    CHECK(soft_highlight(linear(0.8001f)) == doctest::Approx(linear(0.8001f)).epsilon(1e-4));
    float last = 0.0f;
    for (float d = 0.0f; d < 4.0f; d += 0.01f) {
        float out = soft_highlight(linear(d));
        CHECK(out >= last);
        CHECK(out <= 1.0f);
        last = out;
    }
}

TEST_CASE("automatic_tonemap: AgX modern, soft for the smooth classic lighting, none for the original's") {
    CHECK(render::automatic_tonemap(render::LightingMode::Modern) == render::Tonemap::AgX);
    CHECK(render::automatic_tonemap(render::LightingMode::SmoothClassic) == render::Tonemap::Soft);
    CHECK(render::automatic_tonemap(render::LightingMode::Classic) == render::Tonemap::None);
    CHECK(render::parse_tonemap("soft") == render::Tonemap::Soft);
}

namespace zone_surface_test {
using uint = std::uint32_t;
using glm::ivec2;
using glm::vec2;
using glm::min;
using glm::max;
using glm::abs;
using glm::smoothstep;
using glm::vec3;
using glm::vec4;
using glm::clamp;
using glm::mix;
#include "../shaders/zone_surface.glsl"
}

TEST_CASE("terrain detail: shared corners preserve tile seams and anisotropic footprints") {
    using namespace zone_surface_test;
    unsigned turns = 0;
    const vec2 uv(0.125f, 0.375f), dx(0.25f, 0.125f), dy(-0.125f, 0.5f);
    for (int i = -32; i <= 32; ++i) {
        const auto frame = terrain_transform({i, -5});
        const auto offset = vec2(frame.z, frame.w);
        auto at = [&](vec2 p) { return terrain_turn(frame, p) + offset; };
        CHECK(glm::fract(at(uv)) == glm::fract(at(uv + vec2(64, -64))));
        CHECK(at(uv + dx) - at(uv) == terrain_turn(frame, dx));
        CHECK(at(uv + dy) - at(uv) == terrain_turn(frame, dy));
        CHECK(glm::dot(terrain_turn(frame, dx), terrain_turn(frame, dy)) == glm::dot(dx, dy));
        turns |= frame.x > 0 ? 1u : frame.x < 0 ? 2u : frame.y > 0 ? 4u : 8u;
    }
    CHECK(turns == 15u);
}

TEST_CASE("masonry detail sharpens transitions without overshooting the local brightness range") {
    using zone_surface_test::masonry_gain;
    CHECK(masonry_gain(0, glm::vec4(0)) == 0);
    CHECK(masonry_gain(0.3f, glm::vec4(0.3f)) == 0);
    CHECK(masonry_gain(0.7f, glm::vec4(0.4f)) == 0);
    CHECK(masonry_gain(0.1f, glm::vec4(0.4f)) == 0);
    CHECK(masonry_gain(0.2f, {0, 1, 0, 0}) == 0);
    const glm::vec4 ring(0.1f, 0.2f, 0.3f, 0.4f);
    CHECK(masonry_gain(0.15f, ring) < 0);
    CHECK(masonry_gain(0.35f, ring) > 0);
    for (int i = 10; i <= 40; ++i) {
        const float y = static_cast<float>(i) / 100.0f;
        const float gain = masonry_gain(y, ring);
        CHECK(std::abs(gain) <= 0.21f);
        CHECK(y * (1 + gain) >= 0.1f);
        CHECK(y * (1 + gain) <= 0.4f);
    }
}

TEST_CASE("timber detail keeps flat colours and strong painted edges intact") {
    using zone_surface_test::timber_contrast;
    CHECK(timber_contrast(0, 0) == 0);
    CHECK(timber_contrast(0.7f, 0.7f) == 0);
    CHECK(timber_contrast(1, 0) == 0);
    CHECK(timber_contrast(0, 1) == 0);
    CHECK(timber_contrast(0.12f, 0.1f) > 0);
    CHECK(timber_contrast(0.08f, 0.1f) < 0);
    CHECK(timber_contrast(0.14f, 0.1f) <= 0.13f);
}

TEST_CASE("EQG packed surfaces: glow and gloss channels never reverse the tangent normal") {
    using namespace zone_surface_test;
    const glm::vec4 dark(0.5f, 0.5f, 0.0f, 0.15f), bright(0.5f, 0.5f, 1.0f, 1.0f);
    const auto n = zone_surface_normal(dark, true);
    CHECK(n == zone_surface_normal(bright, true));
    CHECK(n.x == 0.0f);
    CHECK(n.y == 0.0f);
    CHECK(n.z > 0.0f); // a black glow mask still faces out of the surface
    CHECK(zone_surface_normal(glm::vec4(1, 0.5f, 0, 0), true).x > 0.0f);
    CHECK(zone_surface_normal(glm::vec4(0.5f, 1, 0, 0), true).y > 0.0f);
    // Ordinary RGB normal maps retain their full three-channel interpretation.
    CHECK(zone_surface_normal(glm::vec4(0.5f, 0.5f, 1, 0), false) == glm::vec3(0, 0, 1));
    CHECK(zone_surface_normal(dark, false).z < 0.0f);
    // The native packed shader takes its gloss directly from the map's alpha, clamped here to 1.
    CHECK(zone_surface_gloss(dark, true, 0.2f) == dark.a);
    CHECK(zone_surface_gloss(bright, true, 0.2f) == 1.0f);
    CHECK(zone_surface_gloss(glm::vec4(0.5f, 0.5f, 0.0f, 2.0f), true, 0.2f) == 1.0f);
    CHECK(zone_surface_gloss(bright, false, 0.2f) == 0.2f);
}

TEST_CASE("Actor MPL coverage modulates each diffuse channel without replacing material opacity") {
    using namespace zone_surface_test;
    CHECK(glm::length(surface_coverage_color({0.2f, 0.8f, 0.5f}, {0.8f, 1.0f, 0.0f}) -
                      glm::vec3(0.32f, 1.0f, 0.0f)) < 1e-6f);
    CHECK(surface_coverage_color({0.2f, 0.8f, 0.5f}, glm::vec3(0.5f)) == glm::vec3(0.2f, 0.8f, 0.5f));
}

TEST_CASE("Actor lava retains its primary-alpha blend and bump-lit secondary") {
    using namespace zone_surface_test;
    const glm::vec3 primary(0.2f, 0.3f, 0.4f), secondary(0.1f, 0.5f, 0.8f);
    CHECK(surface_lava_color(primary, secondary, 1.0f, 1.0f) == primary);
    CHECK(surface_lava_color(primary, secondary, 0.0f, 0.0f) == secondary);
    CHECK(surface_lava_color(primary, secondary, 0.0f, 1.0f) == secondary * 2.0f);
    CHECK(glm::length(surface_lava_color(primary, secondary, 0.5f, 0.5f) -
                      (primary + secondary * 1.5f) * 0.5f) < 1e-6f);
}

namespace actor_lava_test {
using glm::vec2;
using glm::vec3;
using glm::vec4;
using glm::abs;
using glm::clamp;
using glm::mix;
#include "../shaders/actor_lava.glsl"
}

TEST_CASE("Actor Lava2 gives the molten diffuse and normal independent UV offsets") {
    using namespace actor_lava_test;
    const vec2 uv(0.25f, 0.5f);
    const vec4 slide(0.125f, 0.25f, -0.25f, 0.125f);
    CHECK(actor_lava2_uvs(uv, slide, 0.0f) == vec4(uv, uv));
    CHECK(actor_lava2_uvs(uv, slide, 2.0f) == vec4(0.5f, 1.0f, -0.25f, 0.75f));
}

TEST_CASE("Actor Lava2 mixes stationary crust with independently lit molten color") {
    using namespace actor_lava_test;
    const vec3 body(0.125f, 0.125f, 0.125f), molten(0.75f, 0.25f, 0.0f);
    CHECK(actor_lava2_color(body, molten, 1.0f, 2.0f) == body);
    CHECK(actor_lava2_color(body, molten, 0.0f, 2.0f) == 2.0f * molten);
    CHECK(actor_lava2_color(body, molten, 0.25f, 1.5f) == 0.25f * body + 1.125f * molten);

    const vec3 flat(0.0f, 0.0f, 1.0f), back_light(0.0f, 0.0f, -1.0f), side_light(1.0f, 0.0f, 0.0f);
    CHECK(glm::length(actor_lava2_normal(vec2(0.5f)) - flat) < 1e-6f);
    CHECK(actor_lava2_light(flat, back_light) > 1.0f);
    CHECK(actor_lava2_light(flat, side_light) > 0.0f);
    CHECK(actor_lava2_light(actor_lava2_normal(vec2(1.0f, 0.5f)), side_light) >
          actor_lava2_light(actor_lava2_normal(vec2(0.0f, 0.5f)), side_light));
}

TEST_CASE("EQG glow: an authored mask emits in darkness, with HDR headroom only in modern lighting") {
    using namespace zone_surface_test;
    const glm::vec3 albedo(0.4f, 0.8f, 1.0f);
    CHECK(zone_surface_glow(albedo, 0.0f, true) == glm::vec3(0));
    CHECK(zone_surface_glow(albedo, -1.0f, true) == glm::vec3(0));
    CHECK(zone_surface_glow(albedo, 1.0f, false) == albedo);
    CHECK(zone_surface_glow(albedo, 0.5f, false) == albedo * 0.5f);
    const auto modern = zone_surface_glow(albedo, 1.0f, true);
    CHECK(modern.r > albedo.r);
    CHECK(modern.b > 1.0f); // enough range for bloom without raising ordinary surfaces
    CHECK(zone_surface_glow(albedo, 2.0f, true) == modern);
    CHECK(zone_emission_gain(false) == 1.0f); // the classic additive ray pass keeps its source intensity
    // The zone's glow takes the additive particles' headroom, the one constant (render/particle_renderer.h).
    CHECK(zone_emission_gain(true) == render::kParticleGlow);
}

TEST_CASE("EQG surface flags: a packed map that did not load gives no packed normal, glow or highlight") {
    namespace zs = render::zone_surface;
    assets::EffectParams packed;
    packed.normal_map = "crystal_n.dds";
    packed.packed_normal = true;
    packed.glow = true;
    const std::uint32_t loaded = zs::eqg_surface_flags(packed, true);
    CHECK((loaded & zs::kNormalMap) != 0u);
    CHECK((loaded & zs::kPackedNormal) != 0u);
    CHECK((loaded & zs::kGlow) != 0u);
    CHECK((loaded & zs::kSpecular) != 0u); // the map's alpha is its gloss
    // CBGG1's name asks for no highlight: with its map missing it is a plain material, and the texture pack's maps
    // (zone_renderer.cpp: cleared by kNormalMap or kSpecular) may still apply.
    CHECK(zs::eqg_surface_flags(packed, false) == 0u);
    // CBSG1's name asks for one whatever its map.
    packed.specular = true;
    CHECK(zs::eqg_surface_flags(packed, false) == zs::kSpecular);
    // An ordinary normal map: no packed channels.
    assets::EffectParams plain;
    plain.normal_map = "wall_n.dds";
    CHECK(zs::eqg_surface_flags(plain, true) == zs::kNormalMap);
    plain.reflective = true;
    CHECK((zs::eqg_surface_flags(plain, true) & zs::kReflective) == 0u); // no strength, no reflection
    plain.env_strength = 1.0f;
    CHECK((zs::eqg_surface_flags(plain, true) & zs::kReflective) != 0u);
}

TEST_CASE("water foam: a foreground silhouette cannot supply the slope of a bank") {
    std::ifstream in(HAILSTONE_SOURCE_DIR "/shaders/zone.frag", std::ios::binary);
    REQUIRE(in);
    const std::string code{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    // The clamped depth alone cannot distinguish the shoreline from an actor above it.
    // Each axis must compare the same pair of pixels for depth and foreground coverage.
    CHECK(code.find("floor_sample = vec2(thick * abs(view.z), float(floor0 < surface))") != std::string::npos);
    CHECK(code.find("dx = dFdxFine(floor_sample)") != std::string::npos);
    CHECK(code.find("dy = dFdyFine(floor_sample)") != std::string::npos);
    CHECK(code.find("slope = vec2(dx.y == 0.0 ? dx.x : 0.0, dy.y == 0.0 ? dy.x : 0.0)") != std::string::npos);
    CHECK(code.find("rise = length(slope) /") != std::string::npos);
}

// Weather covers what is lit, not what glows (shaders/zone.frag): the packed glow and the AddAlpha gain come after
// weathered().
TEST_CASE("EQG glow: zone.frag adds the glow after the weather") {
    std::ifstream in(HAILSTONE_SOURCE_DIR "/shaders/zone.frag", std::ios::binary);
    REQUIRE(in);
    const std::string code{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const auto weather = code.find("color = weathered(");
    const auto glow = code.find("color += zone_surface_glow(");
    const auto gain = code.find("color *= zone_emission_gain(");
    REQUIRE(weather != std::string::npos);
    REQUIRE(glow != std::string::npos);
    REQUIRE(gain != std::string::npos);
    CHECK(weather < glow);
    CHECK(weather < gain);
}

TEST_CASE("additive actors attenuate their texture without adding atmospheric light") {
    std::ifstream in(HAILSTONE_SOURCE_DIR "/shaders/actor.frag", std::ios::binary);
    REQUIRE(in);
    const std::string code{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    // An entirely black additive card (one of the faerie dragon's wing layers) must add zero colour.
    CHECK(code.find("kAdditive ? vec4(0.0) : lighting.haze_color") != std::string::npos);
    CHECK(code.find("kAdditive ? vec4(0.0) : lighting.light") != std::string::npos);
    CHECK(code.find("kAdditive ? vec3(0.0) : actor_view.fog_color.rgb") != std::string::npos);
    CHECK(code.find("color = fogged ? actor_haze(shaded) : shaded") != std::string::npos);
    CHECK(code.find("color = actor_classic_fog(color)") != std::string::npos);
    CHECK(code.find("if (!kAdditive && lighting.weather.x > 0.0)") != std::string::npos);
    const auto shafts = code.find("color += underwater_shafts(");
    REQUIRE(shafts != std::string::npos);
    constexpr char shaft_guard[] = "if (!kAdditive)";
    const auto guard = code.rfind(shaft_guard, shafts);
    REQUIRE(guard != std::string::npos);
    CHECK(code.find_first_not_of(" \t\r\n", guard + sizeof(shaft_guard) - 1) == shafts);
}

TEST_CASE("EQG surface flags: the full-bright view draws AddAlpha surfaces without HDR gain") {
    namespace zs = render::zone_surface;
    const std::uint32_t surface = zs::kAdditiveGlow | zs::kNormalMap;
    CHECK(zs::view_surface_flags(surface, false) == surface);
    CHECK(zs::view_surface_flags(surface, true) == zs::kNormalMap);
}

// The puddles' noise and cover, compiled as C++ the same way (shaders/puddle_cover.glsl).
namespace puddle_cover_test {
using glm::vec2;
using glm::vec3;
using glm::abs;
using glm::dot;
using glm::floor;
using glm::fract;
using glm::min;
using glm::mix;
using glm::smoothstep;
#include "../shaders/puddle_cover.glsl"
}

TEST_CASE("select_lights: dynamic lights first, then the zone's nearest, within range and the cap") {
    std::vector<assets::PointLight> zone{
        {{100, 0, 0}, {1, 0, 0}, 20.0f},  // its sphere is 80 away
        {{30, 0, 0}, {0, 1, 0}, 10.0f},   // 20 away
        {{900, 0, 0}, {0, 0, 1}, 50.0f},  // out of range
        {{5, 0, 0}, {1, 1, 1}, 0.0f},     // no radius
        {{0, 2, 0}, {1, 1, 0}, 5.0f},     // the centre is inside it
    };
    std::vector<game::LightSource> dynamic{{{0, 0, 50}, {1, 1, 1}, 60.0f}, {{0, 0, 10}, {1, 1, 1}, 60.0f}};
    auto out = game::select_lights(zone, dynamic, {0, 0, 0}, 200.0f, 32);
    REQUIRE(out.size() == 5);
    CHECK(out[0].position.z == 10.0f); // the nearer dynamic light first
    CHECK(out[1].position.z == 50.0f);
    CHECK(out[2].color == glm::vec3(1, 1, 0));
    CHECK(out[3].color == glm::vec3(0, 1, 0));
    CHECK(out[4].color == glm::vec3(1, 0, 0));
    auto capped = game::select_lights(zone, dynamic, {0, 0, 0}, 200.0f, 3);
    REQUIRE(capped.size() == 3);
    CHECK(capped[2].color == glm::vec3(1, 1, 0));
    CHECK(game::select_lights({}, {}, {0, 0, 0}, 100.0f, 8).empty());
}

TEST_CASE("carriers leave space for spells and lamps and include spheres touching the visible area") {
    const game::LightSource player{{700, 0, 0}, {1, 1, 1}, 45};
    std::vector<game::LightSource> crowd(160, {{2000, 0, 0}, {1, 1, 1}, 45});
    CHECK(game::select_carried_lights(crowd, {}, {}, 600, 128, 1, 1).empty());
    crowd.front().radius = 1400;
    auto selected = game::select_carried_lights(crowd, player, {}, 600, 128, 1, 1);
    REQUIRE(selected.size() == 2);
    CHECK(selected.front().position == player.position);
    CHECK(selected.back().radius == 1400);
    for (auto& l : crowd) l.position.x = 20;
    CHECK(game::select_carried_lights(crowd, player, {}, 600, 128, 1, 1).size() == 126);
    CHECK(game::select_carried_lights(crowd, player, {}, 600, 128, 22, 99).size() == 98);
    CHECK(game::select_carried_lights(crowd, player, {}, 600, 0, 2, 1).empty());
}

TEST_CASE("select_lights: a lit city's lamps all reach the characters within the lamp light distance") {
    // 100 lamps 5 units apart along a street, each reaching 60: the old cap of 32 took only the first 31 after the
    // carried light; the scene's list now takes them all.
    std::vector<assets::PointLight> street;
    for (int i = 0; i < 100; ++i) street.push_back({{static_cast<float>(i) * 5.0f, 0, 20}, {1, 0.8f, 0.5f}, 60.0f});
    std::vector<game::LightSource> carried{{{0, 0, 4}, {1, 0.65f, 0.35f}, 65.0f}};
    auto all = game::select_lights(street, carried, {0, 0, 0}, render::kLampLightDistance, render::kMaxSceneLights);
    CHECK(all.size() == 101);
    CHECK(all[0].radius == 65.0f); // the carried light first
    // A shorter distance leaves the far lamps out: spheres more than 300 away (lamps past about 360).
    auto near = game::select_lights(street, carried, {0, 0, 0}, 300.0f, render::kMaxSceneLights);
    CHECK(near.size() < all.size());
    for (std::size_t i = 1; i < near.size(); ++i) CHECK(near[i].position.x <= 361.0f);
    CHECK(render::kMinLampLightDistance <= render::kLampLightDistance);
    CHECK(render::kLampLightDistance <= render::kMaxLampLightDistance);
}

TEST_CASE("light tweaks: the presets, Default first, and Custom for sliders matching none") {
    using app::kLightTweakPresets;
    using app::LightTweaks;
    REQUIRE(kLightTweakPresets.size() >= 2);
    // Default is every slider's default: the carried lights the brightest alone, the rest as before.
    CHECK(kLightTweakPresets[0].name == "Default");
    const LightTweaks d = kLightTweakPresets[0].values;
    CHECK(d == LightTweaks{});
    CHECK(d.ambient_light == 100);
    CHECK(d.baked_lamp_light == 100);
    CHECK(d.lamp_light_distance == static_cast<int>(render::kLampLightDistance));
    CHECK(d.carried_light == 100);
    CHECK(d.carried_light_reach == 100);
    CHECK(d.carried_light_stacking == 0);
    CHECK(d.infravision_strength == 100);
    CHECK(d.ultravision_strength == 100);
    // True Dark.
    CHECK(kLightTweakPresets[1].name == "True Dark");
    const LightTweaks o = kLightTweakPresets[1].values;
    CHECK(o == LightTweaks{40, 300, 700, 90, 80, 0, 10, 10});
    // Which the sliders match; one moved off them is Custom (past the presets).
    CHECK(app::light_tweak_preset(d) == 0);
    CHECK(app::light_tweak_preset(o) == 1);
    LightTweaks moved = o;
    moved.ambient_light = 41;
    CHECK(app::light_tweak_preset(moved) == kLightTweakPresets.size());
    // Every preset's values lie in their sliders' ranges.
    for (const auto& p : kLightTweakPresets) {
        const LightTweaks& v = p.values;
        CHECK((v.ambient_light >= 0 && v.ambient_light <= 100));
        CHECK((v.baked_lamp_light >= 0 && v.baked_lamp_light <= static_cast<int>(render::kMaxBakedLamps * 100.0f)));
        CHECK((v.lamp_light_distance >= static_cast<int>(render::kMinLampLightDistance) &&
               v.lamp_light_distance <= static_cast<int>(render::kMaxLampLightDistance)));
        CHECK((v.carried_light >= 0 && v.carried_light <= static_cast<int>(game::kMaxCarriedLight * 100.0f)));
        CHECK((v.carried_light_reach >= static_cast<int>(game::kMinCarriedReach * 100.0f) &&
               v.carried_light_reach <= static_cast<int>(game::kMaxCarriedReach * 100.0f)));
        CHECK((v.carried_light_stacking >= 0 && v.carried_light_stacking <= 100));
        CHECK((v.infravision_strength >= 0 && v.infravision_strength <= 100));
        CHECK((v.ultravision_strength >= 0 && v.ultravision_strength <= 100));
    }
}

TEST_CASE("carried light: the Carried Light and Carried Light Reach controls") {
    const game::LightSource torch = *game::carried_light(2, {1, 2, 3});
    // 1 and 1: as it was.
    auto same = game::scaled_carried_light(torch, 1.0f, 1.0f);
    REQUIRE(same);
    CHECK(same->color == torch.color);
    CHECK(same->radius == torch.radius);
    CHECK(same->position == torch.position);
    // Brighter and shorter.
    auto bright = game::scaled_carried_light(torch, 2.0f, 0.5f);
    REQUIRE(bright);
    CHECK(bright->color.x == doctest::Approx(torch.color.x * 2.0f));
    CHECK(bright->radius == doctest::Approx(torch.radius * 0.5f));
    // Held to the limits.
    auto most = game::scaled_carried_light(torch, 10.0f, 10.0f);
    REQUIRE(most);
    CHECK(most->color.x == doctest::Approx(torch.color.x * game::kMaxCarriedLight));
    CHECK(most->radius == doctest::Approx(torch.radius * game::kMaxCarriedReach));
    CHECK(game::scaled_carried_light(torch, 1.0f, 0.0f)->radius == doctest::Approx(torch.radius * game::kMinCarriedReach));
    // 0 strength: no light at all.
    CHECK_FALSE(game::scaled_carried_light(torch, 0.0f, 1.0f));
}

TEST_CASE("carried light: equipment levels, eligible packs and ties match the server") {
    game::Inventory inv;
    auto put = [&](std::int16_t slot, std::uint8_t type, std::uint8_t kind = 0) {
        net::Item item;
        item.name = "Light";
        item.light = type;
        item.item_class = kind;
        inv.put(net::ItemSlot::possessions(slot), item);
    };
    put(net::kSlotGeneral1, 2);
    put(net::kSlotAmmo, 11);
    put(net::kSlotCursor, 8);
    put(net::kSlotSecondary, 255);
    put(net::kSlotGeneral10, 11, 1);
    CHECK(game::carried_light_value(inv) == 0);
    put(net::kSlotPrimary, 2);
    CHECK(game::carried_light_value(inv) == 2);
    put(net::kSlotPowerSource, 5);
    put(net::kSlotGeneral1, 10);
    CHECK(game::carried_light_value(inv) == 5);
    put(net::kSlotGeneral1, 11);
    CHECK(game::carried_light_value(inv) == 11);
    put(net::kSlotGeneral10, 9);
    CHECK(game::carried_light_value(inv) == 5);
    put(net::kSlotPrimary, 8);
    put(net::kSlotSecondary, 12);
    CHECK(game::carried_light_value(inv) == 8);
    put(net::kSlotPrimary, 10);
    CHECK(game::carried_light_value(inv) == 10);
}

TEST_CASE("carried light: the local body keeps its light while driving an Eye") {
    game::Inventory inv;
    game::Spawn player;
    player.position = {3, 4, 5};
    player.display_valid = true;
    player.display_position = {7, 8, 9};
    const glm::vec3 controlled{100, 300, 40};
    CHECK_FALSE(game::player_carried_light(player, inv, controlled, true));
    net::Item item;
    item.name = "Torch";
    item.light = 2;
    inv.put(net::ItemSlot::possessions(net::kSlotPrimary), item);
    auto riding = game::player_carried_light(player, inv, controlled, false);
    auto remote = game::player_carried_light(player, inv, controlled, true);
    REQUIRE(riding);
    REQUIRE(remote);
    // Heights not set yet: never lower than kCarriedLightInside over the place.
    CHECK(riding->position == glm::vec3(100, 300, 44));
    CHECK(remote->position == glm::vec3(3, 4, 9));
    CHECK(game::carried_light_lift(player) == game::kCarriedLightInside);
    // Just over the head: the eye's height above the spawn's place, plus 3.
    player.heights.avatar_height = 3.0f;
    player.heights.view_height = 6.0f;
    CHECK(game::carried_light_lift(player) == 6.0f);
    riding = game::player_carried_light(player, inv, controlled, false);
    REQUIRE(riding);
    CHECK(riding->position == glm::vec3(100, 300, 46));
    // /debug_light_carriedlight even and old: inside the body again.
    riding = game::player_carried_light(player, inv, controlled, false, game::kCarriedLightInside);
    REQUIRE(riding);
    CHECK(riding->position == glm::vec3(100, 300, 44));
}

TEST_CASE("carried light: the selected inventory item and its look") {
    game::Inventory inv;
    CHECK(game::carried_light_value(inv) == 0);
    net::Item torch;
    torch.name = "Torch";
    torch.light = 2;
    inv.put(net::ItemSlot::possessions(net::kSlotGeneral1), torch);
    net::Item stone;
    stone.name = "Lightstone";
    stone.light = 10;
    inv.put(net::ItemSlot::possessions(net::kSlotRange), stone);
    net::Item banked = stone;
    banked.light = 11;
    inv.put(net::ItemSlot{1, 0, -1, -1, 0, 0}, banked); // the bank does not count
    CHECK(game::carried_light_value(inv) == 10);

    CHECK_FALSE(game::carried_light(0, {}));
    CHECK_FALSE(game::carried_light(200, {}));
    auto t = game::carried_light(2, {1, 2, 3});
    REQUIRE(t);
    CHECK(t->position == glm::vec3(1, 2, 3));
    CHECK(t->radius > 0.0f);
    CHECK(t->color.r > t->color.b); // warm
    CHECK(game::carried_light(11, {})->radius > game::carried_light(1, {})->radius);
}

TEST_CASE("carried light follows the carrier's displayed body, independently of camera control") {
    game::Spawn spawn;
    spawn.light_type = 2;
    spawn.position = {1, 2, 3};
    auto light = game::spawn_carried_light(spawn);
    REQUIRE(light);
    CHECK(light->position == glm::vec3(1, 2, 7));
    CHECK(light->color == game::carried_light(2, {})->color);
    spawn.display_valid = true;
    spawn.display_position = {20, 30, 40};
    light = game::spawn_carried_light(spawn);
    REQUIRE(light);
    CHECK(light->position == glm::vec3(20, 30, 44));
    spawn.light_type = 0;
    CHECK_FALSE(game::spawn_carried_light(spawn));
    spawn.light_type = 255;
    CHECK_FALSE(game::spawn_carried_light(spawn));
}

TEST_CASE("char select key light: on the camera's side, above the model, reaching past it") {
    const glm::vec3 feet(0.0f, 0.0f, 1.0f), camera(20.0f, 0.0f, 8.0f);
    const float height = 7.5f;
    const glm::vec3 chest = feet + glm::vec3(0.0f, 0.0f, height * 0.6f);
    auto l = game::char_select_key_light(feet, height, camera);
    CHECK(l.position.x > 0.0f);            // towards the camera
    CHECK(l.position.y > 0.0f);            // to the camera's left (looking along -x, left is +y)
    CHECK(l.position.z > feet.z + height); // above the head
    CHECK(l.radius > glm::length(l.position - chest) * 1.5f);
    CHECK(l.color.r > l.color.b); // a little warm

    // A camera farther out (a bigger race) moves the light out with it; one straight above still gives a light.
    auto far = game::char_select_key_light(feet, height, {60.0f, 0.0f, 8.0f});
    CHECK(far.position.x > l.position.x);
    CHECK(far.radius > glm::length(far.position - chest));
    auto above = game::char_select_key_light(feet, height, feet + glm::vec3(0.0f, 0.0f, 30.0f));
    CHECK(std::isfinite(above.position.x));
    CHECK(above.radius > 0.0f);
}

TEST_CASE("particle lights: the glowing emitters, merged when close, by their tint and texture") {
    auto def = [](const char* texture, bool additive) {
        assets::EmitterDefinition d;
        d.texture = texture;
        d.additive = additive ? 1u : 0u;
        d.duration = -5.0f;
        d.initial_count = 10;
        d.width = 4.0f;
        d.height_start = 1.0f;
        return d;
    };
    CHECK(game::particle_glows(def("sparkle.dds", true)));
    CHECK_FALSE(game::particle_glows(def("smokec.dds", true)));
    CHECK(game::particle_glows(def("flamesp501.dds", false)));
    CHECK_FALSE(game::particle_glows(def("cloudsp501.dds", false)));
    auto thread = def("", true);
    thread.billboard = game::kTrailStrandBillboard;
    CHECK_FALSE(game::particle_glows(thread));
    game::ParticleSystem guides({thread});
    guides.set_still(1, 0, {game::Particle{}});
    CHECK(game::particle_lights(guides, {}, 8).empty());

    // Record 0 is never used (the EDD's numbers start at 1).
    std::vector<assets::EmitterDefinition> defs = {{}, def("sparkle.dds", true), def("cloudsp501.dds", false),
                                                   def("FLAMEsp501.dds", false)};
    defs[3].color_start = defs[3].color_end = glm::uvec3(255, 128, 0);
    game::ParticleSystem ps(defs);
    game::SpellEmitterRequest r;
    r.emitter = 1;
    r.position = {0, 0, 0};
    ps.create(r);
    r.emitter = 2; // smoke: no light
    r.position = {100, 0, 0};
    ps.create(r);
    r.emitter = 3; // flame, 5 units off: merges with the sparkle
    r.position = {5, 0, 0};
    ps.create(r);
    ps.update(0.01f, {});
    auto tint = [](const std::string& t) { return t == "FLAMEsp501.dds" ? glm::vec3(1.0f, 0.5f, 0.0f) : glm::vec3(1.0f); };
    auto lights = game::particle_lights(ps, tint, 8);
    REQUIRE(lights.size() == 1);
    CHECK(lights[0].position.x > 0.0f);
    CHECK(lights[0].position.x < 5.0f);
    CHECK(lights[0].radius >= 40.0f);
    CHECK(lights[0].color.r > lights[0].color.g); // the flame's orange in it
    CHECK(lights[0].color.b > 0.0f);              // and the sparkle's white
    CHECK(game::particle_lights(ps, tint, 0).empty());
}

TEST_CASE("effect light picker: a picked light keeps its place and lights fade in and out") {
    const glm::vec3 camera(0.0f);
    const game::LightSource a{{100, 0, 0}, {1, 0, 0}, 40.0f};
    auto stronger = [&](float times, glm::vec3 at) { return game::LightSource{at, glm::vec3(0, 0, times), 40.0f}; };
    auto red = [](const std::vector<game::LightSource>& ls) {
        float r = 0.0f;
        for (const auto& l : ls) r += l.color.r;
        return r;
    };
    game::EffectLightPicker picker;
    const std::vector<game::LightSource> alone{a};
    // Fades in over kEffectLightFadeSeconds from its first frame; the same time again fades nothing further.
    CHECK(picker.pick(alone, 1, camera, 0.0).empty());
    CHECK(red(picker.pick(alone, 1, camera, 0.125)) == doctest::Approx(0.5f));
    CHECK(red(picker.pick(alone, 1, camera, 0.125)) == doctest::Approx(0.5f));
    CHECK(red(picker.pick(alone, 1, camera, 0.25)) == doctest::Approx(1.0f));
    // A newcomer 1.4 times as strong (blue, by luma) does not take the one slot; moved 5 units, `a` is still itself.
    const float luma_ratio = 0.2126f / 0.0722f;
    const game::LightSource moved{a.position + glm::vec3(0, 5, 0), a.color, a.radius};
    auto both = std::vector<game::LightSource>{stronger(1.4f * luma_ratio, {0, 100, 0}), moved};
    auto out = picker.pick(both, 1, camera, 0.3);
    REQUIRE(out.size() == 1);
    CHECK(out[0].position == moved.position);
    CHECK(out[0].color.r == doctest::Approx(1.0f));
    // Twice as strong it does: it fades in while `a` fades out where it was, both drawn meanwhile.
    both[0] = stronger(2.0f * luma_ratio, {0, 100, 0});
    out = picker.pick(both, 1, camera, 0.4);
    REQUIRE(out.size() == 2);
    CHECK(out[0].color.b == doctest::Approx(0.4f * 2.0f * luma_ratio));
    CHECK(out[1].color.r == doctest::Approx(0.6f));
    out = picker.pick(both, 1, camera, 0.65);
    REQUIRE(out.size() == 1);
    CHECK(out[0].color.r == 0.0f);
    // A light that is gone fades out where it was last.
    out = picker.pick({}, 1, camera, 0.75);
    REQUIRE(out.size() == 1);
    CHECK(out[0].position == glm::vec3(0, 100, 0));
    CHECK(picker.pick({}, 1, camera, 2.0).empty());
}

TEST_CASE("effect light picker: at most kEffectLightLeavingMax fading lights beside the picked ones") {
    const glm::vec3 camera(0.0f);
    constexpr std::size_t kMax = game::kEffectLightLeavingMax + 4;
    auto row = [&](float y, float strength) {
        std::vector<game::LightSource> out;
        for (std::size_t i = 0; i < kMax; ++i)
            out.push_back({{100.0f + 30.0f * static_cast<float>(i), y, 0.0f}, glm::vec3(strength), 40.0f});
        return out;
    };
    game::EffectLightPicker picker;
    const auto first = row(0.0f, 1.0f);
    picker.pick(first, kMax, camera, 0.0);
    CHECK(picker.pick(first, kMax, camera, 1.0).size() == kMax);
    // A brighter row elsewhere takes every place; the first row fades out, only kEffectLightLeavingMax of it drawn.
    const auto second = row(500.0f, 50.0f);
    std::vector<game::LightSource> both = first;
    both.insert(both.end(), second.begin(), second.end());
    CHECK(picker.pick(both, kMax, camera, 1.1).size() == kMax + game::kEffectLightLeavingMax);
    // With no places at all, nothing is drawn, fading or not.
    CHECK(picker.pick(both, 0, camera, 1.2).empty());
}

TEST_CASE("particle lights: hidden and collapsed sprites contribute no tint, centre, spread or light slot") {
    assets::EmitterDefinition d;
    d.additive = 1;
    d.texture = "spark.dds";
    game::ParticleSystem ps({d});
    game::Particle p;
    p.width = p.height = 3.0f;
    p.position.x = 8000.0f;
    auto hidden = p;
    hidden.position.x = 0.0f;
    hidden.hidden = true;
    auto flat = p;
    flat.ramp_width = 0.0f;
    auto faded = p;
    faded.color.a = 0.0f;
    ps.set_still(1, 0, {hidden, flat, faded});
    CHECK(game::particle_lights(ps, {}, 1).empty());
    auto other = p;
    other.position.x += 4.0f;
    ps.set_still(2, 0, {hidden, p, flat, other, faded});
    // Even far from the camera, the two real sparks still illuminate their surroundings.
    const auto lights = game::particle_lights(ps, {}, 1, glm::vec3(0));
    REQUIRE(lights.size() == 1);
    CHECK(lights[0].position.x == doctest::Approx(8002.0f));
    CHECK(lights[0].radius == doctest::Approx(45.0f));
    CHECK(lights[0].color.r == doctest::Approx(0.4f));

    d.billboard = 1; // Streaks use the width ramp as a divisor with a floor, so this one can still draw.
    game::ParticleSystem streaks({d});
    streaks.set_still(1, 0, {flat});
    CHECK(game::particle_lights(streaks, {}, 1).size() == 1);
    flat.length = 0.0f;
    streaks.set_still(1, 0, {flat});
    CHECK(game::particle_lights(streaks, {}, 1).empty());
}

TEST_CASE("particle lights: an atlas contributes only while uploaded and is looked up once per emitter") {
    assets::EmitterDefinition d;
    d.texture = "spark.dds";
    d.additive = 1;
    game::ParticleSystem ps({d});
    game::Particle a, b;
    b.frame = 8;
    ps.set_still(1, 0, {a, b});
    std::optional<glm::vec3> uploaded;
    int reads = 0;
    auto tint = [&](const std::string& name) {
        CHECK(name == d.texture);
        ++reads;
        return uploaded;
    };
    CHECK(game::particle_lights(ps, tint, 1).empty());
    CHECK(reads == 1);
    uploaded = glm::vec3(1, 0, 0);
    const auto lit = game::particle_lights(ps, tint, 1);
    REQUIRE(lit.size() == 1);
    CHECK(lit.front().color.r > 0.0f);
    CHECK(lit.front().color.b == 0.0f);
    CHECK(reads == 2);
    uploaded.reset(); // A replacement reader starts without the last zone's texture.
    CHECK(game::particle_lights(ps, tint, 1).empty());
    uploaded = glm::vec3(0);
    CHECK(game::particle_lights(ps, tint, 1).empty());
}

TEST_CASE("particle lights: each WLD sprite uses its own current bitmap, ignoring missing frames") {
    assets::EmitterDefinition d;
    d.additive = 1;
    d.texture = "first.bmp";
    d.texture_frames = {d.texture, "second.bmp", "third.bmp"};
    game::ParticleSystem ps({d});
    game::Particle a;
    a.width = a.height = 3.0f;
    auto b = a, missing = a;
    a.frame = 4;
    b.frame = 2;
    b.position.x = 4.0f;
    missing.position.x = 200.0f;
    ps.set_still(1, 0, {missing, a, b, missing});
    int reads = 0;
    auto tint = [&](const std::string& name) -> std::optional<glm::vec3> {
        ++reads;
        if (name == "second.bmp") return glm::vec3(1, 0, 0);
        if (name == "third.bmp") return glm::vec3(0, 0, 1);
        return std::nullopt;
    };
    const auto lights = game::particle_lights(ps, tint, 1);
    REQUIRE(lights.size() == 1);
    CHECK(reads == 3);
    CHECK(lights[0].color.r == doctest::Approx(0.2f));
    CHECK(lights[0].color.g == 0.0f);
    CHECK(lights[0].color.b == doctest::Approx(0.2f));
    CHECK(lights[0].position.x == doctest::Approx(2.0f));
    CHECK(lights[0].radius == doctest::Approx(45.0f));
    b.frame = 3;
    ps.set_still(1, 0, {b});
    CHECK(game::particle_lights(ps, tint, 1).empty());
}

TEST_CASE("particle lights: a merged centre can cross cells and still compete near the camera") {
    assets::EmitterDefinition d;
    d.texture = "sparkle.dds";
    d.additive = 1;
    d.duration = -5;
    d.initial_count = 10;
    d.width = d.height_start = 3;
    auto near = d;
    near.texture = "sparkle2.dds";
    game::ParticleSystem ps({{}, d, near});
    game::SpellEmitterRequest r;
    r.emitter = 1;
    for (int i = 0; i < 64; ++i) {
        r.position = {300.0f + 30.0f * static_cast<float>(i), 0, 0};
        ps.create(r);
    }
    // The third centre is over 12 from the first, but close to the new weighted centre.
    r.emitter = 2;
    for (float x : {-1.0f, 9.0f, 13.0f}) {
        r.position = {x, 0, 0};
        ps.create(r);
    }
    ps.update(0.01f, {});
    auto tint = [](const std::string& name) { return glm::vec3(name == "sparkle2.dds" ? 0.6f : 1.0f); };
    CHECK(game::particle_lights(ps, tint, 100).size() == 65);
    const auto picked = game::particle_lights(ps, tint, 4, glm::vec3(0));
    REQUIRE(picked.size() == 4);
    CHECK(picked.front().position.x > 3.0f);
    CHECK(picked.front().position.x < 13.0f);
    const auto moved = game::particle_lights(ps, tint, 1, glm::vec3(300, 0, 0));
    REQUIRE(moved.size() == 1);
    CHECK(moved.front().position.x >= 300.0f);
}

TEST_CASE("make_scene_lighting: the shader block; classic carries no lights") {
    static_assert(sizeof(render::GpuPointLight) == 32);
    static_assert(sizeof(render::SceneLighting) ==
                  (34 + 2 + 147 + 16 + 226) * 16 + 4 * 64 + (2 * render::kMaxPointShadows + 1) * 16 +
                      render::kMaxSceneLights * 32 + render::kMaxSceneLights / render::kLightReachPerVec4 * 16);
    game::SceneLight scene;
    scene.ambient = {0.1f, 0.2f, 0.3f};
    scene.directional = {0.5f, 0.5f, 0.5f};
    scene.vision_lift = {0.15f, 0.1f, 0.0f};
    std::vector<game::LightSource> lights(render::kMaxSceneLights + 8, game::LightSource{{1, 2, 3}, {0.5f, 0.25f, 1}, 30});
    auto classic = render::make_scene_lighting(scene, lights, 1, render::LightingMode::Classic);
    CHECK(classic.params == glm::vec4(0, 0, 0, 0));
    CHECK(classic.ambient == glm::vec4(0.1f, 0.2f, 0.3f, 0));
    CHECK(classic.vision == glm::vec4(0.15f, 0.1f, 0.0f, 1)); // w: the zone lamps' pools, whole by default
    CHECK(classic.lights[0].position_radius == glm::vec4(0));
    // The smooth classic lighting is the classic one's light (only the zone shader and the tone curve differ).
    auto smooth = render::make_scene_lighting(scene, lights, 1, render::LightingMode::SmoothClassic);
    CHECK(smooth.params == classic.params);
    CHECK(smooth.ambient == classic.ambient);
    CHECK(smooth.lights[0].position_radius == glm::vec4(0));
    render::Daylight sky;
    sky.light = {2, 2, 2};
    sky.baked = 0.25f;
    sky.baked_lamps = 0.5f;
    auto modern = render::make_scene_lighting(scene, lights, 1, render::LightingMode::Modern, sky);
    CHECK(modern.light == glm::vec4(2, 2, 2, 0));
    CHECK(modern.sky.w == 0.25f);    // the baked colour's share (shaders/zone.frag)
    CHECK(modern.ground.w == 0.5f);  // and its lamps'
    CHECK(modern.params.x == 1.0f);
    CHECK(modern.params.y == static_cast<float>(render::kMaxSceneLights)); // cut to the cap
    CHECK(modern.params.z == 1.0f);
    CHECK(modern.lights[31].position_radius == glm::vec4(1, 2, 3, 30));
    CHECK(modern.lights[31].color == glm::vec4(0.5f, 0.25f, 1, 0));
    // Each light's radius squared for the shaders' in-reach test, four a vec4.
    CHECK(modern.light_reach[0] == glm::vec4(900.0f));
    CHECK(modern.light_reach[31].w == 900.0f);
    CHECK(classic.light_reach[0] == glm::vec4(0.0f));
    auto few = render::make_scene_lighting(scene, std::span(lights).first(2), 5, render::LightingMode::Modern);
    CHECK(few.params.y == 2.0f);
    CHECK(few.light_reach[0] == glm::vec4(900.0f, 900.0f, 0.0f, 0.0f)); // none past the last light
    CHECK(few.params.z == 2.0f); // no more dynamic lights than lights
    // The zone's lamps as strong as display.baked_lamp_light makes them; the dynamic lights (here the first) as they
    // are; the zone shader's pools by vision.w.
    sky.lamp_light = 2.5f;
    auto bright = render::make_scene_lighting(scene, lights, 1, render::LightingMode::Modern, sky);
    CHECK(bright.lights[0].color == glm::vec4(0.5f, 0.25f, 1, 0));
    CHECK(bright.lights[1].color == glm::vec4(1.25f, 0.625f, 2.5f, 0));
    CHECK(bright.vision.w == 2.5f);
    // No radius, or a negative one, is no light: out of reach everywhere.
    std::vector<game::LightSource> unlit{game::LightSource{{0, 0, 0}, {1, 1, 1}, 0},
                                         game::LightSource{{0, 0, 0}, {1, 1, 1}, -5},
                                         game::LightSource{{0, 0, 0}, {1, 1, 1}, 2.5f}};
    CHECK(render::make_scene_lighting(scene, unlit, 3, render::LightingMode::Modern).light_reach[0] ==
          glm::vec4(0.0f, 0.0f, 6.25f, 0.0f));
    // The carried lights: none by default, and they add as every light does.
    CHECK(modern.carried == glm::vec4(0, 1, render::kLampLightDistance, render::kCarriedLightEven));
    // The first `carried` of the dynamic lights, never more than the dynamic ones or the lights; the stacking 0..1.
    auto crowd = render::make_scene_lighting(scene, lights, 6, render::LightingMode::Modern, sky, 4, 0.25f);
    CHECK(crowd.carried == glm::vec4(4, 0.25f, render::kLampLightDistance, render::kCarriedLightEven));
    CHECK(render::make_scene_lighting(scene, lights, 2, render::LightingMode::Modern, sky, 4, 0.25f).carried.x == 2.0f);
    CHECK(render::make_scene_lighting(scene, std::span(lights).first(1), 6, render::LightingMode::Modern, sky, 4)
              .carried.x == 1.0f);
    CHECK(render::make_scene_lighting(scene, lights, 6, render::LightingMode::Modern, sky, 4, 5.0f).carried.y == 1.0f);
    CHECK(render::make_scene_lighting(scene, lights, 6, render::LightingMode::Modern, sky, 4, -1.0f).carried.y == 0.0f);
    // The classic lighting carries no lights, so none of them are carried.
    CHECK(render::make_scene_lighting(scene, lights, 6, render::LightingMode::Classic, sky, 4).carried.x == 0.0f);
}

TEST_CASE("lighting modes by name: enhanced is the old name of modern") {
    CHECK(render::parse_lighting_mode("modern") == render::LightingMode::Modern);
    CHECK(render::parse_lighting_mode("enhanced") == render::LightingMode::Modern);
    CHECK(render::parse_lighting_mode("classic") == render::LightingMode::Classic);
    CHECK(render::parse_lighting_mode("smooth") == render::LightingMode::SmoothClassic);
    // Low to high, as the Options window lists them (its choice is the enum's value), and saved by name.
    CHECK(static_cast<int>(render::LightingMode::Classic) == 0);
    CHECK(static_cast<int>(render::LightingMode::SmoothClassic) == 1);
    CHECK(static_cast<int>(render::LightingMode::Modern) == 2);
    for (auto m : {render::LightingMode::Classic, render::LightingMode::SmoothClassic, render::LightingMode::Modern})
        CHECK(render::parse_lighting_mode(render::lighting_mode_name(m)) == m);
    CHECK(!render::parse_lighting_mode("bright"));
}

TEST_CASE("daylight: the sun high in the south at noon, red and low at dusk, the moon by night, none indoors") {
    auto noon = render::daylight(12.0f, true);
    CHECK(noon.to_light.z == doctest::Approx(std::sin(glm::radians(render::kSkyNoonElevation))).epsilon(0.001));
    CHECK(noon.to_light.x < -0.5f); // south (-X; +X is north)
    CHECK(std::abs(noon.to_light.y) < 1e-4f);
    CHECK(noon.light.r > 2.5f);
    CHECK(noon.light.b > 0.7f * noon.light.r); // nearly white
    CHECK(noon.sky.b > noon.sky.r);            // a blue sky

    auto evening = render::daylight(17.5f, true); // 7.5 degrees above the horizon
    CHECK(evening.to_light.z > 0.0f);
    CHECK(evening.to_light.z < 0.2f);
    CHECK(evening.light.r > evening.light.g);
    CHECK(evening.light.g > evening.light.b);
    CHECK(evening.light.r < noon.light.r);

    auto midnight = render::daylight(24.0f, true);
    CHECK(midnight.to_light.z > 0.8f); // the full moon, opposite the sun (a little off its path), high in the south
    CHECK(midnight.to_light.x < 0.0f);
    CHECK(midnight.light.b > midnight.light.r);
    CHECK(midnight.light.b < 0.5f);
    CHECK(midnight.sky.b < 0.2f);

    // The sun's elevation is continuous through the day: morning mirrors afternoon.
    auto morning = render::daylight(9.0f, true);
    auto afternoon = render::daylight(15.0f, true);
    CHECK(morning.to_light.z == doctest::Approx(afternoon.to_light.z).epsilon(0.001));
    CHECK(morning.to_light.y == doctest::Approx(-afternoon.to_light.y).epsilon(0.001));

    auto inside = render::daylight(12.0f, false);
    CHECK(inside.light == glm::vec3(0.0f));
    CHECK(inside.sky.r > 0.0f);
}

TEST_CASE("daylight: the moon through its phases") {
    CHECK(render::moon_lit(0.0f) == doctest::Approx(0.0f));
    CHECK(render::moon_lit(0.25f) == doctest::Approx(0.5f));
    CHECK(render::moon_lit(0.5f) == doctest::Approx(1.0f));

    // New: beside the sun. First quarter: high at sunset (where the sun was at noon), set by morning.
    glm::vec3 noon_sun = render::daylight(12.0f, true).to_sun;
    CHECK(glm::dot(render::moon_direction(12.0f, 0.0f), noon_sun) > 0.99f);
    CHECK(glm::dot(render::moon_direction(12.0f, 0.0f), noon_sun) < 0.9999f); // never right over it
    CHECK(render::moon_direction(18.0f, 0.25f).z > 0.8f);
    CHECK(render::moon_direction(6.0f, 0.25f).z < -0.7f);
    // Full: rises as the sun sets.
    CHECK(std::abs(render::moon_direction(18.0f, 0.5f).z) < 0.06f);
    CHECK(render::moon_direction(18.0f, 0.5f).y * render::daylight(18.0f, true).to_sun.y < 0.0f);

    // The night's light: the full moon's, more than the new moon's (still above nothing) and none with it down.
    auto full = render::daylight(24.0f, true, 0.5f);
    auto quarter = render::daylight(24.0f, true, 0.75f); // last quarter: rising at midnight
    auto down = render::daylight(24.0f, true, 0.1f);     // a young moon: set in the evening
    CHECK(full.moon_lit == doctest::Approx(1.0f));
    CHECK(glm::length(full.light) > glm::length(quarter.light));
    CHECK(down.light == glm::vec3(0.0f));
    CHECK(full.sky.b > down.sky.b); // the sky it lights
    CHECK(down.sky.b > 0.05f);      // the starlight: never black
    // The full moon overhead gives kFullMoon; the waxing gibbous (three quarters lit) a little over half of it.
    CHECK(full.light.b == doctest::Approx(render::kFullMoon.b).epsilon(0.02));
    float lit = render::moon_lit(0.333f);
    CHECK(0.125f + 0.875f * lit * lit < 0.65f);

    // The blood moon: the same strength, red.
    auto blood = render::daylight(24.0f, true, 0.5f, 1.0f);
    CHECK(blood.blood_moon == 1.0f);
    CHECK(blood.light.r > 3.0f * blood.light.g);
    CHECK(blood.sky.r > blood.sky.b * 0.5f);
}

TEST_CASE("sky clock: the blood moon on every third month's full moon; the northern lights some nights") {
    game::SkyClock c;
    c.set(1, 0, 0.0, 15, 3); // the 15th of the 3rd month, as it begins: full
    CHECK(c.blood_moon(0.0) == doctest::Approx(1.0f));
    c.set(1, 0, 0.0, 15, 4); // the 4th month: none
    CHECK(c.blood_moon(0.0) == 0.0f);
    c.set(24, 0, 0.0, 12, 6); // three days before full: none
    CHECK(c.blood_moon(0.0) == 0.0f);
    c.set(1, 0, 0.0, 15, 0); // the month unknown: none
    CHECK(c.blood_moon(0.0) == 0.0f);
    // It fades: a day of game time (72 real minutes) further on it is less.
    c.set(13, 0, 0.0, 15, 12);
    float at = c.blood_moon(0.0), later = c.blood_moon(72.0 * 60.0);
    CHECK(at > 0.5f);
    CHECK(later < at);
    // The northern lights: the same for a night, none on most nights, 0.3..1 on the rest.
    int nights = 0, lit = 0;
    for (int month = 1; month <= 12; ++month)
        for (int day = 1; day <= 28; ++day) {
            c.set(22, 0, 0.0, day, month);
            float a = c.aurora(0.0);
            CHECK(a == c.aurora(3.0 * 60.0 * 3.0)); // three game hours on, the same night
            CHECK((a == 0.0f || (a >= 0.3f && a <= 1.0f)));
            ++nights;
            if (a > 0.0f) ++lit;
        }
    CHECK(lit > nights / 5);
    CHECK(lit < nights * 3 / 5);
}

TEST_CASE("daylight: the zone's baked colour by day, by night and indoors") {
    // By day all of it, as the builders lit it; by night a dim remainder, the lamps' part too (the pools carry them).
    auto noon = render::daylight(12.0f, true);
    CHECK(noon.baked == doctest::Approx(1.0f));
    CHECK(noon.baked_lamps == doctest::Approx(1.0f));
    CHECK(render::daylight(16.0f, true).baked == doctest::Approx(1.0f)); // the sun 24 degrees up
    auto full = render::daylight(24.0f, true, 0.5f);
    auto down = render::daylight(24.0f, true, 0.1f);
    CHECK(full.baked == doctest::Approx(render::kNightBaked + render::kMoonBaked));
    CHECK(down.baked == doctest::Approx(render::kNightBaked)); // the moon down: none of its share
    CHECK(full.baked_lamps == doctest::Approx(render::kNightBakedLamps));
    CHECK(full.baked_lamps < 0.5f);
    // Dusk falls between.
    auto dusk = render::daylight(18.0f, true, 0.5f);
    CHECK(dusk.baked > down.baked);
    CHECK(dusk.baked < 1.0f);
    // Indoors the baked colour is the only light: most of it stays, day or night.
    auto inside = render::daylight(12.0f, false);
    CHECK(inside.baked == doctest::Approx(render::kIndoorBaked));
    CHECK(inside.baked_lamps == doctest::Approx(render::kIndoorBakedLamps));
    CHECK(render::daylight(24.0f, false).baked == inside.baked);
    // A storm dims it a little.
    render::Daylight storm = noon;
    render::apply_storm(storm, 1.0f);
    CHECK(storm.baked < noon.baked);
    CHECK(storm.baked > 0.5f);
}

TEST_CASE("daylight: the ambient and baked lamp light controls darken the night and indoors, not the day") {
    // Indoors at 0: no ambient and none of the baked colour's rest; the lamps' part stays at full lamp light.
    auto inside = render::daylight(12.0f, false, 0.5f, 0.0f, 0.0f);
    CHECK(inside.sky == glm::vec3(0.0f));
    CHECK(inside.ground == glm::vec3(0.0f));
    CHECK(inside.baked == 0.0f);
    CHECK(inside.baked_lamps == doctest::Approx(render::kIndoorBakedLamps));
    // Half way: half of each.
    auto half = render::daylight(12.0f, false, 0.5f, 0.0f, 0.5f, 0.5f);
    CHECK(half.baked == doctest::Approx(render::kIndoorBaked * 0.5f));
    CHECK(half.baked_lamps == doctest::Approx(render::kIndoorBakedLamps * 0.5f));
    CHECK(half.sky.x == doctest::Approx(0.03f));
    CHECK(render::daylight(12.0f, false, 0.5f, 0.0f, 1.0f, 0.0f).baked_lamps == 0.0f);
    // The lamps as real lights follow the same setting at any hour, indoors and out.
    CHECK(render::daylight(12.0f, false).lamp_light == 1.0f);
    CHECK(render::daylight(12.0f, false, 0.5f, 0.0f, 1.0f, 0.4f).lamp_light == doctest::Approx(0.4f));
    CHECK(render::daylight(12.0f, true, 0.5f, 0.0f, 1.0f, 2.0f).lamp_light == doctest::Approx(2.0f));
    CHECK(render::daylight(24.0f, true, 0.5f, 0.0f, 1.0f, 9.0f).lamp_light == doctest::Approx(render::kMaxBakedLamps));
    // Above 1 the lamps light more than baked, up to kMaxBakedLamps.
    CHECK(render::daylight(12.0f, false, 0.5f, 0.0f, 1.0f, 3.0f).baked_lamps ==
          doctest::Approx(render::kIndoorBakedLamps * 3.0f));
    CHECK(render::daylight(12.0f, false, 0.5f, 0.0f, 1.0f, 5.0f).baked_lamps ==
          doctest::Approx(render::kIndoorBakedLamps * render::kMaxBakedLamps));
    CHECK(render::daylight(24.0f, true, 0.1f, 0.0f, 1.0f, 2.0f).baked_lamps ==
          doctest::Approx(render::kNightBakedLamps * 2.0f));
    // By day nothing changes.
    auto noon = render::daylight(12.0f, true);
    auto noon_dark = render::daylight(12.0f, true, 0.5f, 0.0f, 0.0f, 0.0f);
    CHECK(noon_dark.sky.x == doctest::Approx(noon.sky.x));
    CHECK(noon_dark.sky.z == doctest::Approx(noon.sky.z));
    CHECK(noon_dark.light.x == doctest::Approx(noon.light.x));
    CHECK(noon_dark.baked == doctest::Approx(1.0f));
    CHECK(noon_dark.baked_lamps == doctest::Approx(1.0f));
    // A moonless night: no starlight floor, and the rest and the lamps' part gone.
    auto down = render::daylight(24.0f, true, 0.1f);
    auto down_dark = render::daylight(24.0f, true, 0.1f, 0.0f, 0.0f, 0.0f);
    CHECK(down_dark.sky.z < down.sky.z);
    CHECK(down_dark.baked == doctest::Approx(0.0f));
    CHECK(down_dark.baked_lamps == doctest::Approx(0.0f));
    CHECK(render::daylight(24.0f, true, 0.1f, 0.0f, 0.0f).baked_lamps == doctest::Approx(down.baked_lamps));
    // Under the full moon its light and the sky it lights stay.
    auto full = render::daylight(24.0f, true, 0.5f);
    auto full_dark = render::daylight(24.0f, true, 0.5f, 0.0f, 0.0f);
    CHECK(full_dark.light.z == doctest::Approx(full.light.z));
    CHECK(full_dark.sky.z > 0.0f);
    CHECK(full_dark.sky.z < full.sky.z);
    CHECK(full_dark.baked == doctest::Approx(0.0f));
    // The haze: as the ambient indoors and by night, whole by day.
    CHECK(render::haze_ambient_scale(0.8f, false, 0.25f) == doctest::Approx(0.25f));
    CHECK(render::haze_ambient_scale(-0.5f, true, 0.25f) == doctest::Approx(0.25f));
    CHECK(render::haze_ambient_scale(0.8f, true, 0.0f) == doctest::Approx(1.0f));
    CHECK(render::haze_ambient_scale(-0.5f, true, 1.0f) == doctest::Approx(1.0f));
}

TEST_CASE("under water: a blue-green medium lit from above, thick at every height, absorbing") {
    glm::vec3 noon = render::underwater_color(render::daylight(12.0f, true));
    glm::vec3 night = render::underwater_color(render::daylight(24.0f, true));
    CHECK(noon.g > noon.r);
    CHECK(noon.b > noon.r);
    CHECK(noon.g > 0.3f); // display values
    CHECK(night.g < noon.g * 0.5f);
    render::SceneLighting l;
    render::set_underwater(l, {1, 2, 3}, noon);
    CHECK(l.haze.x == doctest::Approx(1.0f / render::kUnderwaterReach));
    CHECK(l.haze.y == 0.0f);
    CHECK(l.haze.z == 2.0f);
    CHECK(l.haze_color.g < noon.g); // linear
    CHECK(l.camera == glm::vec4(1, 2, 3, 1));
}

TEST_CASE("modern view distance and haze") {
    CHECK(render::extended_far_plane(1000.0f, 2.5f) == 2500.0f);
    CHECK(render::extended_far_plane(1000.0f, 0.5f) == 1000.0f); // never nearer than the original
    CHECK(render::extended_far_plane(9000.0f, 3.0f) == render::kMaxViewDistance);
    render::SceneLighting l;
    render::set_haze(l, {1, 2, 3}, 2000.0f, {1.0f, 0.5f, 0.0f});
    CHECK(l.haze.x == doctest::Approx(1.0 / 2000.0));
    CHECK(l.haze.z == 1.0f);
    CHECK(l.haze_color.r == doctest::Approx(1.0));
    CHECK(l.haze_color.g == doctest::Approx(0.214).epsilon(0.01)); // 0.5 in linear
    CHECK(l.camera == glm::vec4(1, 2, 3, 1));
    CHECK(l.haze.w == doctest::Approx(render::kHazeGlow)); // a bright haze glows fully round the sun
}

TEST_CASE("the haze's sun glow follows its own brightness") {
    // A day's fog glows fully; nektulos's 80/90/70 at noon is one.
    CHECK(render::haze_glow(glm::vec3(0.5f)) == doctest::Approx(render::kHazeGlow));
    CHECK(render::haze_glow(glm::vec3(0.080f, 0.103f, 0.061f)) == doctest::Approx(render::kHazeGlow));
    // Its fog at 5:50 (SetFog's hour tables: 19/14/10) is nearly black: the glow is a tenth of it, not a flat sunlit
    // wash in front of a black backdrop.
    render::SceneLighting dawn;
    render::set_haze(dawn, {0, 0, 0}, 400.0f, glm::vec3(0.075f, 0.055f, 0.039f));
    CHECK(dawn.haze.w > 0.0f);
    CHECK(dawn.haze.w < 0.1f * render::kHazeGlow);
    // What it adds at the sun under a 2.8 sun stays within a few times the haze's own colour.
    CHECK(2.8f * dawn.haze.w * 0.25f < 5.0f * dawn.haze_color.r);
    CHECK(render::haze_glow(glm::vec3(0.0f)) == 0.0f);
    // In step with the brightness, never past full.
    CHECK(render::haze_glow(glm::vec3(0.01f)) < render::haze_glow(glm::vec3(0.02f)));
    CHECK(render::haze_glow(glm::vec3(2.0f)) == doctest::Approx(render::kHazeGlow));
    // Under water there is none.
    render::SceneLighting water;
    render::set_underwater(water, {0, 0, 0}, glm::vec3(0.2f, 0.5f, 0.6f));
    CHECK(water.haze.w == 0.0f);
}

TEST_CASE("modern view: drawn further unless in a special region") {
    game::ViewDistance v;
    v.far_plane = 1000.0f;
    v.fog_start = 300.0f;
    v.fog_end = 850.0f;
    auto out = render::modern_view(v, 2.5f, true);
    CHECK(out.view.far_plane == 2500.0f);
    CHECK(out.view.fog_end == 2500.0f);
    CHECK(out.haze_length == 2500.0f);
    auto water = render::modern_view(v, 2.5f, false);
    CHECK(water.view.far_plane == 1000.0f);
    CHECK(water.haze_length == 850.0f);
}

TEST_CASE("modern view: not drawn further, the haze is as thick as the zone's fog with its density") {
    // innothule: no sky (so not extended), fog 10..500 at density 0.1; a region's 0.33 fog is thicker.
    for (float density : {0.1f, 0.33f}) {
        game::ViewDistance v;
        v.far_plane = 512.5f;
        v.fog_start = 10.0f;
        v.fog_end = 500.0f;
        v.fog_density = density;
        const float length = render::modern_view(v, 2.5f, false).haze_length;
        for (float d : {100.0f, 250.0f, 400.0f}) {
            const float x = d / length;
            const float haze = std::exp(-render::kHazeDepth * x * x);
            // The haze starts at the camera, the original's fog at its start: within a few hundredths.
            CHECK(haze == doctest::Approx(game::fog_factor(d, 10, 500, density)).epsilon(0.06));
        }
    }
}

TEST_CASE("modern view: drawn further, the haze still as thick as the zone's fog") {
    // nektulos version 1 (a sky, fog 10..1500 at 0.33) and qeytoqrg (500..2400 at 0.33): drawn 2.5 times further, the
    // haze half clear where the original's fog is.
    struct Zone { float start, end, far; };
    for (Zone z : {Zone{10.0f, 1500.0f, 1500.0f}, Zone{500.0f, 2400.0f, 2400.0f}}) {
        game::ViewDistance v;
        v.far_plane = z.far;
        v.fog_start = z.start;
        v.fog_end = z.end;
        v.fog_density = 0.33f;
        const auto out = render::modern_view(v, 2.5f, true);
        CHECK(out.view.far_plane == doctest::Approx(2.5f * z.far));
        const float half = z.start + std::sqrt(std::log(2.0f)) * (z.end - z.start) / 3.3f;
        CHECK(game::fog_factor(half, static_cast<std::int32_t>(z.start), static_cast<std::int32_t>(z.end), 0.33f) ==
              doctest::Approx(0.5f).epsilon(0.02));
        const float x = half / out.haze_length;
        CHECK(std::exp(-render::kHazeDepth * x * x) == doctest::Approx(0.5f).epsilon(0.001));
        CHECK(out.haze_length < 0.5f * out.view.far_plane); // not the old haze over the whole distance
    }
    // A thin fog's haze reaches no further than the view.
    game::ViewDistance thin;
    thin.far_plane = 1000.0f;
    thin.fog_start = 10.0f;
    thin.fog_end = 1000.0f;
    thin.fog_density = 0.01f;
    CHECK(render::modern_view(thin, 2.5f, true).haze_length == 2500.0f);
}

TEST_CASE("sun shafts: on screen, off screen, behind and set") {
    // Looking along +X with a simple projection: clip = (y-ish, z-ish) / x.
    glm::mat4 vp(0.0f);
    vp[1][0] = -1.0f; // clip.x = -y (screen right is -Y, as the client's camera looking north)
    vp[2][1] = 1.0f;  // clip.y = z
    vp[0][3] = 1.0f;  // clip.w = x
    auto ahead = render::sun_shafts_for(vp, glm::normalize(glm::vec3(1.0f, 0.0f, 0.3f)), glm::vec3(1.0f));
    CHECK(ahead.strength == doctest::Approx(1.0f));
    CHECK(ahead.uv.x == doctest::Approx(0.5f));
    CHECK(ahead.uv.y < 0.5f); // above the middle (the viewport is flipped)
    auto far_side = render::sun_shafts_for(vp, glm::normalize(glm::vec3(1.0f, -3.0f, 0.3f)), glm::vec3(1.0f));
    CHECK(far_side.strength == 0.0f); // three screens' halves to the right
    auto behind = render::sun_shafts_for(vp, glm::normalize(glm::vec3(-1.0f, 0.0f, 0.3f)), glm::vec3(1.0f));
    CHECK(behind.strength == 0.0f);
    auto set = render::sun_shafts_for(vp, glm::normalize(glm::vec3(1.0f, 0.0f, -0.2f)), glm::vec3(1.0f));
    CHECK(set.strength == 0.0f);
    // The shafts' passes run only for a sun that gives some: none behind the camera, far to the side or set.
    CHECK(render::sun_shafts_run(ahead.strength));
    CHECK_FALSE(render::sun_shafts_run(0.0f));
    CHECK_FALSE(render::sun_shafts_run(far_side.strength));
    CHECK_FALSE(render::sun_shafts_run(behind.strength));
    CHECK_FALSE(render::sun_shafts_run(set.strength));
}

TEST_CASE("sun shafts: a quarter of the scene's size on each side, at least one texel") {
    const VkExtent2D big = render::shafts_extent({3840, 2053});
    CHECK(big.width == 960);
    CHECK(big.height == 513);
    const VkExtent2D tiny = render::shafts_extent({3, 1});
    CHECK(tiny.width == 1);
    CHECK(tiny.height == 1);
}

TEST_CASE("render scale: the scene targets' size for the 3D view, kept in 50..100 percent") {
    auto same = [](VkExtent2D a, std::uint32_t w, std::uint32_t h) { return a.width == w && a.height == h; };
    CHECK(same(render::scaled_extent({1920, 1080}, 1.0f), 1920, 1080));
    CHECK(same(render::scaled_extent({1920, 1080}, 0.5f), 960, 540));
    CHECK(same(render::scaled_extent({2560, 1440}, 0.67f), 1715, 965)); // each side rounded
    CHECK(same(render::scaled_extent({1920, 1080}, 0.1f), 634, 356));   // no lower than a third (kMinRenderScale)
    // An upscaler's own limit: 33 % is a little more than three times, so the scene grows to an exact third.
    const auto third = render::scaled_extent({3840, 2160}, 0.33f);
    CHECK(same(third, 1267, 713));
    CHECK(same(render::at_most_upscaled(third, {3840, 2160}, 3.0f), 1280, 720));
    CHECK(same(render::at_most_upscaled({1267, 713}, {3841, 2161}, 3.0f), 1281, 721)); // rounded up
    CHECK(same(render::at_most_upscaled({2560, 1440}, {3840, 2160}, 3.0f), 2560, 1440));
    CHECK(same(render::at_most_upscaled(third, {3840, 2160}, 0.0f), 1267, 713)); // it names none
    CHECK(same(render::scaled_extent({1920, 1080}, 0.33f), 634, 356));  // Ultra Performance
    CHECK(same(render::scaled_extent({1920, 1080}, 2.0f), 1920, 1080)); // never above the view
    CHECK(same(render::scaled_extent({1, 1}, 0.5f), 1, 1));             // at least a pixel
}

TEST_CASE("weather look: a new zone starts it over; the snow lying in one does not follow into the next") {
    game::Weather weather;
    weather.handle_message(1, 10); // snow, the heaviest
    auto steady = [] { return std::int32_t{0x4000}; };
    render::WeatherLook look;
    double t = 0.0;
    for (; t < 200.0; t += 0.1) {
        weather.update(t, true, steady, 86); // the Dreadlands
        look.update(weather, 0.1f, 86);
    }
    CHECK(look.snow > 0.5f);
    CHECK(look.storm > 0.5f);
    // The zone id unknown (0) keeps it: a zone-in has not told it yet.
    look.update(weather, 0.1f, 0);
    CHECK(look.snow > 0.5f);
    // The Bazaar: nothing falls there, and nothing lies there either.
    weather.handle_message(0xff, 0);
    look.update(weather, 0.1f, 151);
    CHECK(look.snow < 0.001f); // a frame's worth: the snow still falling until the weather's next step
    CHECK(look.storm < 0.01f);
    CHECK(look.wet == 0.0f);
    CHECK(look.puddles == 0.0f);
    for (; t < 260.0; t += 0.1) {
        weather.update(t, true, steady, 151);
        look.update(weather, 0.1f, 151);
    }
    CHECK(look.snow == 0.0f);
    CHECK(look.storm == 0.0f);
}

TEST_CASE("puddles stand only on flat ground, and spread as they fill") {
    using puddle_cover_test::puddle_cover;
    // The share of a 400 x 400 unit patch under water (puddle_cover's x) for a surface whose smoothed normal tilts
    // `smooth_deg` and whose triangle tilts `face_deg`.
    auto share = [](float puddles, float smooth_deg, float face_deg) {
        const glm::vec3 n{std::sin(glm::radians(smooth_deg)), 0.0f, std::cos(glm::radians(smooth_deg))};
        const glm::vec3 face{0.0f, std::sin(glm::radians(face_deg)), std::cos(glm::radians(face_deg))};
        double water = 0.0;
        int count = 0;
        for (float y = 0.0f; y < 400.0f; y += 2.0f)
            for (float x = 0.0f; x < 400.0f; x += 2.0f, ++count)
                water += static_cast<double>(puddle_cover(puddles, {x, y, 0.0f}, n, face, 1.0f).x);
        return water / count;
    };
    const double flat = share(1.0f, 0.0f, 0.0f);
    CHECK(flat > 0.1);  // a long storm covers a good part of level ground...
    CHECK(flat < 0.45); // ...not all of it
    CHECK(share(0.3f, 0.0f, 0.0f) < flat * 0.6); // the low spots first
    CHECK(share(1.0f, 3.0f, 3.0f) > flat * 0.8); // ground a few degrees off level still holds water
    CHECK(share(1.0f, 8.0f, 8.0f) < flat * 0.7); // less as it nears the limit
    CHECK(share(1.0f, 12.0f, 0.0f) == 0.0);      // a slope keeps none
    CHECK(share(1.0f, 30.0f, 30.0f) == 0.0);
    // The smoothed normal can read level where the triangle is a slope's (its foot, a rounded crest): still none.
    CHECK(share(1.0f, 0.0f, 15.0f) == 0.0);
    CHECK(share(1.0f, 0.0f, 180.0f) == flat); // a floor wound the other way round is still level
    CHECK(share(0.0f, 0.0f, 0.0f) == 0.0);
    CHECK(puddle_cover(1.0f, {10.0f, 10.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}, 0.0f).x == 0.0f); // under cover
}

TEST_CASE("weather look: rain soaks, then puddles fill and dry slower; the rings only while it falls") {
    game::Weather weather;
    weather.handle_message(0, 10); // rain, the heaviest
    auto steady = [] { return std::int32_t{0x4000}; };
    render::WeatherLook look;
    double t = 0.0;
    auto run = [&](double seconds) {
        for (double end = t + seconds; t < end; t += 0.1) {
            weather.update(t, true, steady);
            look.update(weather, 0.1f);
        }
    };
    run(40.0);
    CHECK(look.wet == doctest::Approx(1.0f).epsilon(0.01));
    CHECK(look.puddles > 0.2f);
    CHECK(look.puddles < 0.6f); // still filling
    CHECK(look.rain == doctest::Approx(1.0f).epsilon(0.01));
    run(80.0);
    CHECK(look.puddles == doctest::Approx(1.0f));
    weather.handle_message(0xff, 0);
    run(130.0);
    CHECK(look.rain == 0.0f);
    CHECK(look.wet == 0.0f);      // the ground dried
    CHECK(look.puddles > 0.3f);   // the puddles not yet
    CHECK(look.needs_cover(0.0f));
    run(120.0);
    CHECK(look.puddles == 0.0f);

    CHECK_FALSE(look.needs_cover(0.0f));
    CHECK(look.needs_cover(0.1f));
    render::SceneLighting l;
    look.snow = 0.25f;
    look.flash = 0.5f;
    look.cloth_run = {12.0f, 13.0f, 14.0f};
    look.cloth = {0.5f, 1.5f, 2.0f, 0.25f};
    render::set_weather(l, look);
    CHECK(l.weather == glm::vec4(look.wet, 0.25f, look.rain, look.puddles));
    CHECK(l.time.z == 0.5f);
    CHECK(l.cloth_run == glm::vec4(12.0f, 13.0f, 14.0f, 0.0f));
    CHECK(l.cloth == glm::vec4(0.5f, 1.5f, 2.0f, 0.25f));
}

TEST_CASE("weather look: a storm hurries the flags without a jump, at the speed set") {
    for (const float speed : {1.0f, 0.5f, 2.0f, 0.0f}) {
        CAPTURE(speed);
        game::Weather weather;
        auto steady = [] { return std::int32_t{0x4000}; };
        render::WeatherLook look;
        look.cloth.flag_speed = look.cloth.banner_speed = speed;
        double t = 0.0;
        glm::vec3 step(0.0f), least(1.0f);
        auto run = [&](double seconds) {
            for (const double end = t + seconds; t < end; t += 0.1) {
                const glm::vec3 before = look.cloth_run;
                weather.update(t, true, steady, 86);
                look.update(weather, 0.1f, 86);
                step = look.cloth_run - before;
                least = glm::min(least, step);
            }
        };
        run(10.0);
        CHECK(look.cloth.flag_speed == speed); // the zone's start keeps the settings
        CHECK(step.x == doctest::Approx(0.1f * speed).epsilon(0.001));
        CHECK(step.y == doctest::Approx(0.1f * speed).epsilon(0.001));
        CHECK(look.cloth_run.z == 0.0f);
        weather.handle_message(0, 10);
        run(120.0);
        // 1.19 seconds more a second at the storm's height, reached little by little and never run back.
        CHECK(least.x >= 0.0f);
        CHECK(least.z >= 0.0f);
        CHECK(step.x == doctest::Approx(0.219f * speed).epsilon(0.02));
        CHECK(step.y == doctest::Approx(0.1f * speed).epsilon(0.001));
        CHECK(step.z == doctest::Approx(0.119f * speed).epsilon(0.02));
        // The zone's block: a frame ago they stood that frame's share further back.
        render::SceneLighting l;
        l.wind = render::wind_at(t, look.storm);
        render::set_weather(l, look);
        l.time.x = 50.0f;
        render::set_clock_before(l, 49.9f);
        CHECK(l.time.y == 49.9f);
        for (glm::length_t k = 0; k < 3; ++k)
            CHECK(l.cloth_run[k] - l.cloth_before[k] == doctest::Approx(step[k]).epsilon(0.02));
        render::set_clock_before(l, 50.0f); // no frame before it
        CHECK(l.cloth_before == l.cloth_run);
    }
}

TEST_CASE("the sky's path: the sun rises in the east, stands south at noon, sets in the west; the pole is north") {
    // World +X is north, -Y east (game/coords.h: the server's heading 0, north, faces world +X).
    glm::vec3 rise = render::daylight(6.0f, true).to_sun, set = render::daylight(18.0f, true).to_sun;
    CHECK(rise.y == doctest::Approx(-1.0f).epsilon(0.001));
    CHECK(set.y == doctest::Approx(1.0f).epsilon(0.001));
    CHECK(std::abs(rise.z) < 1e-4f);
    glm::vec3 pole = render::sky_pole();
    CHECK(pole.x > 0.7f);
    CHECK(pole.z == doctest::Approx(std::cos(glm::radians(render::kSkyNoonElevation))).epsilon(0.001));
    // The sun keeps its angle to the pole through the day (a circle about it).
    for (float h : {3.0f, 9.0f, 12.0f, 15.0f, 21.0f})
        CHECK(glm::dot(render::daylight(h, true).to_sun, pole) == doctest::Approx(0.0f).epsilon(0.001));
}

TEST_CASE("the sky's light follows the modelled sky: blue by day, warmer and dimmer low, none at night") {
    auto noon = render::sky_light(render::daylight(12.0f, true).to_sun);
    CHECK(noon.ambient.b > noon.ambient.r);
    float l = glm::dot(noon.ambient, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    CHECK(l > 0.3f);
    CHECK(l < 0.8f);
    // The horizon is near white by day (ozone), not green.
    CHECK(noon.horizon.g < 1.1f * std::max(noon.horizon.r, noon.horizon.b));
    auto low = render::sky_light(render::daylight(17.6f, true).to_sun);
    CHECK(low.horizon_sun.r > low.horizon_sun.b); // the sky towards a low sun is warm
    CHECK(glm::length(low.ambient) < glm::length(noon.ambient));
    auto night = render::sky_light(render::daylight(0.0f, true).to_sun);
    CHECK(glm::length(night.ambient) < 1e-3f);
    // The daylight's ambient: the model's by day, the night's floor by night.
    CHECK(render::daylight(12.0f, true).sky.b > 0.3f);
    CHECK(render::daylight(0.0f, true, 0.0f).sky.b > 0.05f);
}

TEST_CASE("the haze eases between places; a reset takes the new one at once") {
    render::HazeBlend blend;
    render::HazeTarget a{glm::vec3(0.5f), 4000.0f, 1.0f}, b{glm::vec3(0.1f, 0.0f, 0.0f), 300.0f, 0.0f};
    CHECK(blend.update(a, 0.016f).length == 4000.0f); // the first frame: at once
    float half = blend.update(b, 0.5f).length;
    CHECK(half < 4000.0f);
    CHECK(half > 300.0f);
    for (int i = 0; i < 200; ++i) blend.update(b, 0.016f);
    CHECK(blend.current().length == doctest::Approx(300.0f).epsilon(0.01));
    CHECK(blend.current().extend == 0.0f);
    blend.reset();
    CHECK(blend.update(a, 0.016f).color == glm::vec3(0.5f));
}

TEST_CASE("modern view: part of the way between the original's view and the extended one") {
    game::ViewDistance v;
    v.far_plane = 1000.0f;
    v.fog_start = 100.0f;
    v.fog_end = 900.0f;
    auto none = render::modern_view(v, 4.0f, 0.0f), all = render::modern_view(v, 4.0f, 1.0f),
         half = render::modern_view(v, 4.0f, 0.5f);
    CHECK(none.view.far_plane == 1000.0f);
    CHECK(all.view.far_plane == 4000.0f);
    CHECK(half.view.far_plane == doctest::Approx(2500.0f));
    CHECK(half.haze_length == doctest::Approx(0.5f * (none.haze_length + all.haze_length)));
}

TEST_CASE("the haze outdoors: towards the sky's horizon, less in a thick fog; the weather's band") {
    glm::vec3 fog(0.5f, 0.5f, 0.6f), horizon(0.3f, 0.32f, 0.34f);
    glm::vec3 clear = render::haze_sky_color(fog, horizon, true, 2000.0f);
    glm::vec3 thick = render::haze_sky_color(fog, horizon, true, 400.0f);
    CHECK(thick == fog);
    CHECK(clear.b < fog.b);
    CHECK(render::haze_sky_color(fog, horizon, false, 2000.0f).b > clear.b); // no sky drawn: more of the fog
    // A dim fog by day gets no glare from a bright horizon.
    glm::vec3 dim(0.01f), bright(1.0f);
    CHECK(render::haze_sky_color(dim, bright, true, 2000.0f).r < 0.05f);

    render::HazeTarget h{glm::vec3(0.4f, 0.5f, 0.7f), 4000.0f, 1.0f};
    render::HazeTarget rain = h, snow = h;
    render::weather_haze(rain, 1.0f, 0.0f);
    render::weather_haze(snow, 1.0f, 1.0f);
    CHECK(rain.length == doctest::Approx(4000.0f * (1.0f - render::kStormHazeReach)));
    CHECK(snow.length < rain.length);
    float l = glm::dot(h.color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    CHECK(glm::dot(rain.color, glm::vec3(0.2126f, 0.7152f, 0.0722f)) < l);
    CHECK(glm::dot(snow.color, glm::vec3(0.2126f, 0.7152f, 0.0722f)) > l);
    CHECK(rain.color.b - rain.color.r < h.color.b - h.color.r); // greyer
    CHECK(render::lightning_haze(h.color, 1.0f, 1.0f).b > h.color.b + 0.1f);
}

TEST_CASE("weather look: the clouds gather and clear over tens of seconds; the drops thicken and thin") {
    game::Weather weather;
    weather.handle_message(0, 10);
    auto steady = [] { return std::int32_t{0x4000}; };
    render::WeatherLook look;
    double t = 0.0;
    auto run = [&](double seconds) {
        for (double end = t + seconds; t < end; t += 0.1) {
            weather.update(t, true, steady);
            look.update(weather, 0.1f);
        }
    };
    run(5.0);
    CHECK(weather.precipitation() == doctest::Approx(0.1f)); // the original: there within a second
    CHECK(look.storm > 0.05f);
    CHECK(look.storm < 0.5f);
    CHECK(look.precipitation < 0.08f);
    run(60.0);
    CHECK(look.storm > 0.95f);
    CHECK(look.precipitation == doctest::Approx(0.1f).epsilon(0.02));
    weather.handle_message(0xff, 0);
    run(10.0);
    CHECK(weather.precipitation() == 0.0f);
    CHECK(look.precipitation > 0.01f); // still thinning
    CHECK(look.storm > 0.5f);          // the clouds slower to break
    run(120.0);
    CHECK(look.storm == 0.0f);
    CHECK(look.precipitation == 0.0f);
    // Snow takes over in a few seconds.
    weather.handle_message(1, 5);
    run(20.0);
    CHECK(look.snowing > 0.95f);
}

TEST_CASE("lightning: three flashes over a fifth of a second and an afterglow") {
    CHECK(render::lightning_flash(0.0f) == doctest::Approx(1.0f).epsilon(0.13));
    CHECK(render::lightning_flash(0.05f) < 0.4f);
    CHECK(render::lightning_flash(0.07f) > render::lightning_flash(0.06f)); // the second
    CHECK(render::lightning_flash(0.19f) > render::lightning_flash(0.17f)); // the third
    CHECK(render::lightning_flash(1.0f) < 0.01f);
    CHECK(render::lightning_flash(5.0f) == 0.0f);
}

TEST_CASE("colour grade: warm at sunset, cool and paler at night, greyer in a storm, neutral in brightness") {
    glm::vec3 fog(0.3f);
    auto noon = render::color_grade(render::daylight(12.0f, true), true, fog, 0.0f);
    auto dusk = render::color_grade(render::daylight(17.7f, true), true, fog, 0.0f);
    auto night = render::color_grade(render::daylight(0.0f, true), true, fog, 0.0f);
    auto storm = render::color_grade(render::daylight(12.0f, true), true, fog, 1.0f);
    const glm::vec3 lum(0.2126f, 0.7152f, 0.0722f);
    for (const auto& g : {noon, dusk, night, storm}) CHECK(glm::dot(g.tint, lum) == doctest::Approx(1.0f));
    CHECK(dusk.tint.r > dusk.tint.b);
    CHECK(night.tint.b > night.tint.r);
    CHECK(night.saturation < noon.saturation);
    CHECK(storm.saturation < noon.saturation);
    // Subtle: never far from neutral.
    for (const auto& g : {noon, dusk, night, storm}) {
        CHECK(std::abs(g.tint.r - 1.0f) < 0.15f);
        CHECK(std::abs(g.saturation - 1.0f) < 0.3f);
    }
    // The zone's fog hue shows a little: unrest's purple.
    auto purple = render::color_grade(render::daylight(12.0f, false), false, glm::vec3(0.02f, 0.003f, 0.045f), 0.0f);
    CHECK(purple.tint.b > purple.tint.g);
}

TEST_CASE("Local light holds world samples across cell shifts and adapts inside only") {
    render::WorldDetail detail;
    render::SceneLighting scene;
    render::AmbientProbe probe;
    probe.add(glm::vec3(12), 0x00201040u);
    probe.add(glm::vec3(60, 12, 12), 0xffc0c0c0u);
    const auto quality = render::render_quality({3});
    const glm::vec4 base(1.0f);
    scene.probe = glm::vec4(0.1f, 0.1f, 0.1f, 1.0f);
    detail.update(scene, probe, glm::vec3(12), quality, false, 0.25f);
    CHECK(scene.local_origin.w == doctest::Approx(1.0f / 24.0f));
    CHECK(scene.shadow_params.z == 1.0f);
    const auto centre = scene.local_light[73];
    CHECK(centre.r > centre.g);
    CHECK(centre.a < scene.local_light[75].a);
    CHECK(scene.local_light[0].w == 0.0f);
    float adapted = detail.grade(base, glm::vec3(0.5f)).r;
    CHECK(adapted > 1.0f);
    CHECK(adapted < 1.25f);
    scene.probe.w = 2.0f;
    detail.update(scene, probe, glm::vec3(25, 12, 12), quality, true, 0.25f);
    CHECK(centre == scene.local_light[72]);
    CHECK(detail.grade(base, glm::vec3(0.5f)).r < adapted);
    detail.update(scene, probe, glm::vec3(0), {}, true, 1.0f);
    CHECK(detail.grade(base, glm::vec3(0.1f, 0.2f, 0.3f)) == base);
    CHECK(scene.local_origin.w == 0.0f);
    CHECK(scene.shadow_params.z == 0.0f);
}

TEST_CASE("Environmental marks alternate, ignore warps and expire with a bounded history") {
    render::WorldDetail detail;
    render::SceneLighting scene;
    const auto quality = render::render_quality({3});
    auto advance = [&](float dt) {
        detail.update(scene, {}, glm::vec3(0), quality, true, dt);
        detail.write_marks(scene);
        return scene.detail.w;
    };
    detail.track(0, glm::vec3(0), 6);
    detail.track(0, glm::vec3(0.1f), 6);
    detail.track(1, glm::vec3(8), 6);
    CHECK(advance(0) == 0);
    detail.track(0, glm::vec3(2, 0, 0), 6);
    detail.track(0, glm::vec3(4, 0, 0), 6);
    detail.track(0, glm::vec3(20, 0, 0), 6);
    detail.track(1, glm::vec3(10, 8, 13), 6);
    CHECK(advance(0) == 2);
    CHECK(scene.marks[0].y * scene.marks[1].y < 0);
    detail.impact(glm::vec3(1), 100.0f, 0.5f);
    CHECK(advance(0.25f) == 2);
    CHECK(advance(0.25f) == 3);
    CHECK(scene.mark_axes[2].z == 2.5f);
    CHECK(scene.mark_axes[2].w == 1);
    CHECK(advance(1) == 3);
    detail.track(0, glm::vec3(22, 0, 0), 6);
    CHECK(advance(0) == 3);
    for (int i = 0; i < 20; ++i) detail.impact(glm::vec3(static_cast<float>(i)), 1.0f);
    CHECK(advance(1) == 8);
    CHECK(advance(1) == 8);
    CHECK(advance(1) == 8);
    CHECK(advance(1) == 0);
}

TEST_CASE("ambient probe: the baked light of the place, nearest surfaces first; eased between places") {
    render::AmbientProbe probe;
    CHECK(probe.sample(glm::vec3(0.0f)).w < 0.0f); // nothing
    // A dark room (no sky) at the origin, a bright open yard 200 units away.
    for (int i = 0; i < 20; ++i) probe.add(glm::vec3(float(i % 5) * 4.0f, float(i / 5) * 4.0f, 0.0f), 0x00202020u);
    for (int i = 0; i < 20; ++i) probe.add(glm::vec3(200.0f + float(i % 5) * 4.0f, float(i / 5) * 4.0f, 0.0f), 0xffc0c0c0u);
    glm::vec4 room = probe.sample(glm::vec3(8.0f, 8.0f, 3.0f)), yard = probe.sample(glm::vec3(208.0f, 8.0f, 3.0f));
    CHECK(room.r == doctest::Approx(0x20 / 255.0f));
    CHECK(room.a == doctest::Approx(0.0f));
    CHECK(yard.a == doctest::Approx(1.0f));
    CHECK(probe.sample(glm::vec3(1000.0f)).w < 0.0f); // out of reach

    render::ProbeBlend blend;
    glm::vec4 first = blend.update(room, 0.016f);
    CHECK(first.w == doctest::Approx(1.0f)); // 1 + the sky's share
    glm::vec4 step = blend.update(yard, 0.1f);
    CHECK(step.w > 1.0f);
    CHECK(step.w < 1.9f);
    CHECK(blend.update(probe.sample(glm::vec3(1000.0f)), 0.1f) == blend.update(probe.sample(glm::vec3(1000.0f)), 0.1f));
}

TEST_CASE("classic_actor_light: the region shaders' light for the baked light where the player stands") {
    render::SceneLighting l;
    l.ambient = glm::vec4(0.2f, 0.2f, 0.2f, 0.0f);
    l.special_ambient = glm::vec4(0.05f, 0.05f, 0.05f, 0.0f);
    l.directional = glm::vec4(0.5f, 0.5f, 0.5f, 0.0f);
    l.direction = glm::vec4(0.0f, 0.0f, -1.0f, 0.0f); // from straight above
    const glm::vec3 up(0.0f, 0.0f, 1.0f), down(0.0f, 0.0f, -1.0f);

    // No probe: no baked light, the sky's full share.
    glm::vec3 top = render::classic_actor_light(l, up);
    CHECK(top.x == doctest::Approx(0.75f));
    // Facing away from the sun: the ambients, raised to the floor.
    l.ambient = glm::vec4(0.1f, 0.1f, 0.1f, 0.0f);
    CHECK(render::classic_actor_light(l, down).x == doctest::Approx(render::kClassicActorFloor));

    // A bright baked place at night (the Bazaar's walls): the baked colour carries it, the sky only by its share.
    l.directional = glm::vec4(0.0f);
    l.probe = glm::vec4(0.7f, 0.6f, 0.5f, 1.5f);
    glm::vec3 lit = render::classic_actor_light(l, up);
    CHECK(lit.x == doctest::Approx(0.7f + 0.05f + 0.5f * 0.1f));
    CHECK(lit.z == doctest::Approx(0.5f + 0.05f + 0.5f * 0.1f));
    // Never past 1.
    l.probe = glm::vec4(1.0f, 1.0f, 1.0f, 2.0f);
    CHECK(render::classic_actor_light(l, up) == glm::vec3(1.0f));

    // Full bright (the item preview, and the renderer before it has a scene light): the texture as it is.
    CHECK(render::classic_actor_light(render::classic_full_bright(), down) == glm::vec3(1.0f));
    CHECK(render::classic_full_bright().params.x == 0.0f);
}

TEST_CASE("ao kernel radius: the world radius far off, the pixels' own size capped close up") {
    // Far off the 72 px cap never bites: 24 px, and the world radius comes back out.
    CHECK(ao_kernel_test::ao_kernel_radius(4.0f, 24.0f, 100.0f, 0.6f, 720.0f) == doctest::Approx(4.0f));
    // Close up the cap governs: 1200 px cut to 72, the kernel shrinks to those pixels' world size.
    float r_px = glm::min(4.0f / (2.0f * 0.6f) * 0.5f * 720.0f, 72.0f);
    CHECK(r_px == doctest::Approx(72.0f));
    CHECK(ao_kernel_test::ao_kernel_radius(4.0f, r_px, 2.0f, 0.6f, 720.0f) == doctest::Approx(0.24f));
    // The same view in more pixels: doubling both keeps the world radius.
    CHECK(ao_kernel_test::ao_kernel_radius(4.0f, 50.0f, 10.0f, 0.6f, 720.0f) ==
          doctest::Approx(ao_kernel_test::ao_kernel_radius(4.0f, 100.0f, 10.0f, 0.6f, 1440.0f)));
}

TEST_CASE("ao sample: flat, convex and distant samples occlude nothing; a concave one does") {
    const glm::vec3 n(0.0f, 0.0f, 1.0f);
    CHECK(ao_kernel_test::ao_tone_sample(glm::vec3(1.0f, 0.0f, 0.0f), n, 4.0f, 0.01f) == 0.0f); // coplanar
    CHECK(ao_kernel_test::ao_tone_sample(glm::vec3(0.0f, 0.0f, -1.0f), n, 4.0f, 0.01f) == 0.0f); // behind
    CHECK(ao_kernel_test::ao_tone_sample(glm::vec3(0.0f, 0.0f, 10.0f), n, 4.0f, 0.01f) == 0.0f); // past the radius
    // Nearly coplanar facets must not acquire contact shadows from their tiny angle alone.
    CHECK(ao_kernel_test::ao_tone_sample(glm::vec3(1.0f, 0.0f, 0.05f), n, 4.0f, 0.0f) == 0.0f);
    float corner = ao_kernel_test::ao_tone_sample(glm::vec3(0.0f, 0.0f, 1.0f), n, 4.0f, 0.01f);
    CHECK(corner > 0.0f);
    CHECK(corner <= 1.0f);
    // A zero offset stays finite, and more bias only takes occlusion away.
    CHECK(ao_kernel_test::ao_tone_sample(glm::vec3(0.0f), n, 4.0f, 0.0f) == 0.0f);
    CHECK(std::isfinite(ao_kernel_test::ao_tone_sample(glm::vec3(0.0f), n, 4.0f, 0.01f)));
    float biased = ao_kernel_test::ao_tone_sample(glm::vec3(0.0f, 0.0f, 1.0f), n, 4.0f, 0.5f);
    CHECK(biased > 0.0f);
    CHECK(biased < corner);
}

TEST_CASE("ao sample: dimensionless, so one shape at any scale occludes the same") {
    const glm::vec3 n(0.0f, 0.0f, 1.0f), o(1.0f, 2.0f, 2.0f);
    float a = ao_kernel_test::ao_tone_sample(o, n, 6.0f, 0.06f);
    CHECK(a > 0.0f);
    CHECK(ao_kernel_test::ao_tone_sample(o * 2.5f, n, 15.0f, 0.15f) == doctest::Approx(a));
    CHECK(ao_kernel_test::ao_tone_sample(o * 0.1f, n, 0.6f, 0.006f) == doctest::Approx(a));
}

TEST_CASE("ao sample: a mid-range occluder shades at least half as much as the old kernel did") {
    // The kernel before ao_kernel.glsl, with its own scale (intensity 4, x 5, normalised by r^6): its weight grew as
    // 1/|v|, which blotched near samples black. Mid-range (1 to 3 units, 30 to 60 degrees above the surface), where
    // every sample meets the same occluder, contact shadows must not fade below half of it.
    const float radius = 4.0f, samples = 12.0f;
    const glm::vec3 n(0.0f, 0.0f, 1.0f);
    auto old_shade = [&](const glm::vec3& v) {
        const float vv = glm::dot(v, v), f = std::max(radius * radius - vv, 0.0f);
        const float one = f * f * f * std::max(glm::dot(v, n) / (vv + 0.01f), 0.0f) * 4.0f * 5.0f /
                          (std::pow(radius, 6.0f) * samples);
        return std::min(one * samples, 1.0f);
    };
    for (float d : {1.0f, 2.0f, 3.0f})
        for (float deg : {30.0f, 45.0f, 60.0f}) {
            const float a = glm::radians(deg);
            const glm::vec3 v(d * std::cos(a), 0.0f, d * std::sin(a));
            const float mean = ao_kernel_test::ao_tone_sample(v, n, radius, 0.0f);
            const float shade = 1.0f - ao_kernel_test::ao_tone_spiral(mean, ao_kernel_test::kAoDarkness);
            CAPTURE(d);
            CAPTURE(deg);
            CHECK(shade > 0.5f * old_shade(v));
        }
}

TEST_CASE("ao close fade: none within reach of a face, full from 12 units, rising in between") {
    CHECK(ao_kernel_test::ao_close_fade(0.5f) == 0.0f);
    CHECK(ao_kernel_test::ao_close_fade(4.0f) == 0.0f);
    CHECK(ao_kernel_test::ao_close_fade(8.0f) == doctest::Approx(0.5f));
    CHECK(ao_kernel_test::ao_close_fade(12.0f) == doctest::Approx(1.0f));
    CHECK(ao_kernel_test::ao_close_fade(500.0f) == doctest::Approx(1.0f));
    float last = 0.0f;
    for (float d = 4.0f; d <= 12.0f; d += 0.5f) {
        const float f = ao_kernel_test::ao_close_fade(d);
        CHECK(f >= last);
        last = f;
    }
}

TEST_CASE("ao depth mips: a sample's level rises by one each time its distance doubles") {
    using namespace ao_depth_mips_test;
    CHECK(kAoMipBias == 5);
    CHECK(kAoDepthMipLevels == 2);
    const int all = kAoDepthMipLevels;
    CHECK(ao_mip_level(0.0f, kAoMipBias, all) == 0);
    CHECK(ao_mip_level(31.9f, kAoMipBias, all) == 0);
    CHECK(ao_mip_level(32.0f, kAoMipBias, all) == 1);
    CHECK(ao_mip_level(63.9f, kAoMipBias, all) == 1);
    CHECK(ao_mip_level(64.0f, kAoMipBias, all) == 2);
    CHECK(ao_mip_level(205.0f, kAoMipBias, all) == kAoDepthMipLevels); // the kernel's reach at 2053 lines
    CHECK(ao_mip_level(432.0f, kAoMipBias, all) == kAoDepthMipLevels); // and at 4320
    CHECK(ao_mip_level(1.0e6f, kAoMipBias, all) == kAoDepthMipLevels);
    for (int bias = 0; bias < kAoMipBiasOff; ++bias)
        for (int level = 1; level <= kAoDepthMipLevels; ++level) {
            const float from = std::ldexp(1.0f, bias + level - 1); // 2^(bias + level - 1) pixels
            CAPTURE(bias);
            CAPTURE(level);
            CHECK(ao_mip_level(from - 0.5f, bias, all) == level - 1);
            CHECK(ao_mip_level(from, bias, all) == level);
            CHECK(ao_mip_level(2.0f * from - 0.5f, bias, all) == level);
        }
    // A lower bias stops at the last level.
    CHECK(ao_mip_level(1.0e6f, 0, all) == kAoDepthMipLevels);
    // The cap (the viewer's --ao-mip-levels): never above it, 0 for none, and at most the last level.
    for (int cap = -1; cap <= kAoDepthMipLevels + 2; ++cap)
        for (float d : {0.0f, 1.0f, 3.0f, 8.0f, 205.0f, 1.0e6f}) {
            CAPTURE(cap);
            CAPTURE(d);
            const int uncapped = ao_mip_level(d, 1, all);
            CHECK(ao_mip_level(d, 1, cap) == std::min(uncapped, std::clamp(cap, 0, kAoDepthMipLevels)));
        }
    // A bias of 16 or more: no mips, however far.
    for (int bias : {kAoMipBiasOff, kAoMipBiasOff + 1, 40})
        for (float d : {0.0f, 8.0f, 205.0f, 1.0e6f}) CHECK(ao_mip_level(d, bias, all) == 0);
}

TEST_CASE("ao depth mips: each texel holds a pixel of the block it covers, on the rotated grid") {
    using namespace ao_depth_mips_test;
    // Level 1 straight from the formula: (2x + ((y & 1) ^ 1), 2y + ((x & 1) ^ 1)).
    const ivec2 big(64, 64);
    CHECK(ao_mip_source_pixel(ivec2(0, 0), 1, big) == ivec2(1, 1));
    CHECK(ao_mip_source_pixel(ivec2(1, 0), 1, big) == ivec2(3, 0));
    CHECK(ao_mip_source_pixel(ivec2(0, 1), 1, big) == ivec2(0, 3));
    CHECK(ao_mip_source_pixel(ivec2(1, 1), 1, big) == ivec2(2, 2));
    // Level 2 takes level 1's texel the same way: (0, 0) -> (1, 1) -> (2, 2).
    CHECK(ao_mip_source_pixel(ivec2(0, 0), 2, big) == ivec2(2, 2));
    // The grid holds at any level, deeper than the levels made too.
    constexpr int kGridLevels = 6;
    for (const ivec2 full : {ivec2(1, 1), ivec2(2, 3), ivec2(5, 4), ivec2(7, 9), ivec2(16, 16), ivec2(33, 17),
                             ivec2(100, 61)})
        for (int level = 0; level <= kGridLevels; ++level) {
            CAPTURE(full.x);
            CAPTURE(full.y);
            CAPTURE(level);
            const ivec2 size = ao_mip_size(level, full);
            int wrong = 0;
            for (int y = 0; y < size.y; ++y)
                for (int x = 0; x < size.x; ++x) {
                    const ivec2 t(x, y), s = ao_mip_source_pixel(t, level, full);
                    const bool inside = s.x >= 0 && s.y >= 0 && s.x < full.x && s.y < full.y;
                    // The block texel t covers, cut off by the image's last row or column.
                    const ivec2 lo(x << level, y << level), hi((x + 1) << level, (y + 1) << level);
                    const bool in_x = s.x >= lo.x && (s.x < hi.x || (hi.x > full.x && s.x == full.x - 1));
                    const bool in_y = s.y >= lo.y && (s.y < hi.y || (hi.y > full.y && s.y == full.y - 1));
                    if (!inside || !in_x || !in_y || ao_mip_texel(s, level) != t || (level == 0 && s != t)) ++wrong;
                }
            CHECK(wrong == 0);
            // Every pixel has a texel over it.
            CHECK(ao_mip_texel(full - 1, level).x < size.x);
            CHECK(ao_mip_texel(full - 1, level).y < size.y);
        }
}

TEST_CASE("ao depth mips: the levels' sizes and places in one image") {
    using namespace ao_depth_mips_test;
    struct Level { ivec2 size; int offset; };
    auto check = [](ivec2 full, std::initializer_list<Level> levels, ivec2 image) {
        CAPTURE(full.x);
        CAPTURE(full.y);
        CHECK(ao_mip_size(0, full) == full);
        int level = 1;
        for (const Level& l : levels) {
            CAPTURE(level);
            CHECK(ao_mip_size(level, full) == l.size);
            CHECK(ao_mip_offset(level, full) == l.offset);
            ++level;
        }
        CHECK(level == kAoDepthMipLevels + 1);
        CHECK(ao_mip_image_size(full) == image);
    };
    check(ivec2(3840, 2053), {{ivec2(1920, 1027), 0}, {ivec2(960, 514), 1920}}, ivec2(2880, 1027));
    check(ivec2(1920, 1026), {{ivec2(960, 513), 0}, {ivec2(480, 257), 960}}, ivec2(1440, 513));
    check(ivec2(7, 5), {{ivec2(4, 3), 0}, {ivec2(2, 2), 4}}, ivec2(6, 3));
    // The placeholder made where the AO is off.
    check(ivec2(1, 1), {{ivec2(1, 1), 0}, {ivec2(1, 1), 1}}, ivec2(2, 1));
    // Side by side, no level overlaps the next, and each fits in the image.
    for (const ivec2 full : {ivec2(3840, 2053), ivec2(1281, 683), ivec2(2, 2)})
        for (int level = 1; level <= kAoDepthMipLevels; ++level) {
            const ivec2 size = ao_mip_size(level, full), image = ao_mip_image_size(full);
            CHECK(ao_mip_offset(level, full) + size.x <= image.x);
            CHECK(size.y <= image.y);
            if (level < kAoDepthMipLevels) CHECK(ao_mip_offset(level + 1, full) == ao_mip_offset(level, full) + size.x);
        }
}

TEST_CASE("ao depth mips: a texel stores the view depth ao.frag rebuilds, 0 for no surface") {
    using namespace ao_depth_mips_test;
    auto terms = [](float n, float f) { return vec2(n / (f - n), f * n / (f - n)); };
    const vec2 usual = terms(1.0f, render::kMaxViewDistance);
    for (float d : {1.0f, 0.5f, 0.01f, 1.0e-4f}) {
        CAPTURE(d);
        CHECK(ao_mip_stored_depth(d, usual) == usual.y / (d + usual.x));
    }
    CHECK(ao_mip_stored_depth(1.0f, usual) == doctest::Approx(1.0f)); // the near plane
    CHECK(ao_mip_stored_depth(0.0f, usual) == 0.0f);
}

TEST_CASE("ao depth mips: half floats hold a view depth within a quarter of the kernel's bias, and never infinity") {
    using namespace ao_depth_mips_test;
    auto half = [](float v) { return glm::unpackHalf1x16(glm::packHalf1x16(v)); };
    constexpr float kBias = 0.002f; // ao.frag: the kernel's bias, 0.002 x the view depth
    // Rounded to nearest, a half float (11 bits of precision) is off by at most 2^-11 of the value; the hair covers
    // the float arithmetic.
    const float step = std::ldexp(1.0f, -11), hair = std::ldexp(1.0f, -20);
    int count = 0;
    for (float z = 1.0f; z <= render::kMaxViewDistance; z *= 1.03f, ++count) {
        const float err = std::abs(half(z) - z);
        CAPTURE(z);
        CHECK(err <= z * (step + hair));
        CHECK(err <= 0.25f * kBias * z);
    }
    CHECK(count > 300);
    // Half a step above a power of two, the worst case (a tie, rounded to even: off by 2^-11 of it).
    for (float z : {1.0f + step, 1024.0f * (1.0f + step), render::kMaxViewDistance}) {
        CAPTURE(z);
        CHECK(std::abs(half(z) - z) <= 0.25f * kBias * z);
    }
    // The largest depth stored and "no surface" survive exactly; real depths stay under the largest.
    CHECK(half(kAoMipMaxDepth) == kAoMipMaxDepth);
    CHECK(std::isfinite(half(kAoMipMaxDepth)));
    CHECK(half(0.0f) == 0.0f);
    CHECK(render::kMaxViewDistance < kAoMipMaxDepth);
    // The stored depth: the view depth as ao.frag rebuilds it, 0 for no surface, and never past kAoMipMaxDepth, even
    // for a far plane a half float cannot hold.
    auto terms = [](float n, float f) { return vec2(n / (f - n), f * n / (f - n)); };
    const vec2 usual = terms(1.0f, render::kMaxViewDistance);
    for (float d : {1.0f, 0.5f, 0.01f, 1.0e-4f}) {
        CAPTURE(d);
        CHECK(ao_mip_stored_depth(d, usual) == usual.y / (d + usual.x));
        CHECK(ao_mip_stored_depth(d, usual) <= render::kMaxViewDistance);
    }
    CHECK(ao_mip_stored_depth(0.0f, usual) == 0.0f);
    const vec2 deep = terms(1.0f, 1.0e6f);
    CHECK(ao_mip_stored_depth(1.0e-7f, deep) == kAoMipMaxDepth);
    CHECK(std::isfinite(half(ao_mip_stored_depth(1.0e-7f, deep))));
}

TEST_CASE("ao visibility: open, shaded and closed stay within [0, 1]") {
    CHECK(ao_kernel_test::ao_tone_spiral(0.0f, ao_kernel_test::kAoDarkness) == 1.0f);
    const float part = ao_kernel_test::ao_tone_spiral(0.5f, ao_kernel_test::kAoDarkness);
    CHECK(part > 0.0f);
    CHECK(part < 1.0f);
    CHECK(ao_kernel_test::ao_tone_horizon(0.0f, ao_kernel_test::kAoDarkness) == 0.0f);
}

TEST_CASE("actor surfaces: both lava classes keep their second layer over a coverage map") {
    using assets::EqgShader;
    CHECK(render::actor_lava_surface(EqgShader::Lava));
    CHECK(render::actor_lava_surface(EqgShader::Lava2));
    CHECK_FALSE(render::actor_lava_surface(EqgShader::WaterFall));
    CHECK_FALSE(render::actor_lava_surface(EqgShader::None));
    assets::Material m;
    m.effect.coverage_map = "coverage.dds";
    m.eqg_shader = EqgShader::None;
    CHECK(render::actor_takes_coverage(m));
    for (const auto lava : {EqgShader::Lava, EqgShader::Lava2}) {
        m.eqg_shader = lava; // an MPL lava material: slots.w holds the second layer
        CHECK_FALSE(render::actor_takes_coverage(m));
    }
    m.eqg_shader = EqgShader::None;
    m.effect.coverage_map.clear();
    CHECK_FALSE(render::actor_takes_coverage(m));
}

TEST_CASE("a zone floating in the sky: its haze and what is under its dome are the sky's, not its black fog") {
    // Plane of Sky in PEQ's zone table: fog 0,0,0 from 500 to 2000 at 0.33, a sky, outdoor.
    game::ViewDistance v;
    v.far_plane = 2000.0f;
    v.fog_start = 500.0f;
    v.fog_end = 2000.0f;
    v.fog_density = 0.33f;
    v.fog_color = glm::vec3(0.0f);
    const glm::vec3 noon_sun = glm::normalize(glm::vec3(-0.3f, 0.0f, 0.9f));
    const auto plain = render::haze_target(v, 2.5f, true, true, true, noon_sun, 0.0f, 0.0f);
    const auto sky = render::haze_target(v, 2.5f, true, true, true, noon_sun, 0.0f, 0.0f, true);
    CHECK(glm::length(plain.color) < 0.03f); // the black fog keeps an ordinary zone's haze dark
    CHECK(sky.color.r == doctest::Approx(render::sky_light(noon_sun).horizon.r));
    CHECK(sky.color.b == doctest::Approx(render::sky_light(noon_sun).horizon.b));
    CHECK(glm::length(sky.color) > 10.0f * glm::length(plain.color) + 0.01f);
    // Under the dome: the sky straight up, blue by day.
    const glm::vec3 below = render::open_sky_below(noon_sun);
    CHECK(below.b > below.r);
    CHECK(below.b > 0.0f);
}

TEST_CASE("GTAO integrates both sides of a horizon and clips at the normal's hemisphere") {
    using ao_kernel_test::ao_arc;
    CHECK(ao_arc(3.0f, 0.0f) + ao_arc(-3.0f, 0.0f) == doctest::Approx(1.0f));
    CHECK(ao_arc(0.0f, 0.0f) + ao_arc(-3.0f, 0.0f) == doctest::Approx(0.5f));
    CHECK(ao_arc(0.0f, 0.0f) == 0.0f);
    CHECK(ao_arc(1.0f, 0.4f) == doctest::Approx(ao_arc(-1.0f, -0.4f)));
}

TEST_CASE("GTAO takes a pixel as grass only where the depth keeps turning back") {
    using namespace ao_kernel_test;
    const float radius = 2.0f;
    // The turns over six directions of four samples, each starting from the pixel's own depth.
    const auto turns = [&](auto&& depth) {
        float n = 0.0f;
        for (int k = 0; k < 6; ++k) {
            float z = 0.0f, last = 0.0f;
            for (int i = 1; i <= 4; ++i) {
                const float next = depth(k, i), step = next - z;
                if (ao_turns(last, step, radius)) n += 1.0f;
                z = next;
                last = step;
            }
        }
        return n;
    };
    const auto fi = [](int i) { return static_cast<float>(i); };
    CHECK(ao_thin_share(turns([&](int k, int i) { return (fi(k) - 2.5f) * 0.3f * fi(i); })) == 0.0f); // a slope
    CHECK(ao_thin_share(turns([&](int k, int i) { return k < 3 ? 0.4f * fi(i) : 0.0f; })) == 0.0f);    // a corner
    CHECK(ao_thin_share(turns([](int, int i) { return i % 2 ? 0.05f : 0.0f; })) == 0.0f);              // small relief
    // A post across one direction: hardly.
    CHECK(ao_thin_share(turns([](int k, int i) { return k == 0 && i == 2 ? 1.0f : 0.0f; })) < 0.25f);
    CHECK(ao_thin_share(turns([](int k, int i) { return (k + i) % 2 ? 0.6f : 0.0f; })) == 1.0f);       // blades
}

TEST_CASE("classic grain distinguishes wood, masonry and mixed surfaces and leaves artwork alone") {
    using namespace render::zone_surface;
    CHECK(classic_grain("16wood1.BMP") == kTimber);
    CHECK(classic_grain("16deck.BMP") == kTimber);
    CHECK(classic_grain("KBaRkD.bmp") == kTimber);
    CHECK(classic_grain("Coble3.BMP") == kStone);
    CHECK(classic_grain("citystone.bmp") == kStone);
    CHECK(classic_grain("grassrock.bmp") == kFine);
    CHECK(classic_grain("16jwall4.BMP") == kFine);
    CHECK(classic_grain("woodsign.bmp") == 0);
    CHECK(classic_grain("wallwindow.bmp") == 0);
    CHECK(classic_grain("unknown.bmp") == 0);
}

TEST_CASE("classic relief uses raised timber and stone, with pale joints on cobbled paving") {
    using namespace render::zone_surface;
    CHECK(classic_surface_flags("16deck.BMP", false, false) == 0);
    CHECK(classic_surface_flags("16deck.BMP", true, false) == kTimber);
    CHECK(classic_surface_flags("16deck.BMP", false, true) == (kTimber | kClassicRelief));
    CHECK(classic_surface_flags("Coble3.BMP", true, false) == kStone);
    CHECK(classic_surface_flags("Coble3.BMP", true, true) == (kStone | kClassicRelief | kPaleMortar));
    CHECK(classic_surface_flags("brick.bmp", true, true) == (kStone | kClassicRelief));
    CHECK(classic_surface_flags("grassrock.bmp", false, true) == 0);
    CHECK(classic_surface_flags("grassrock.bmp", true, true) == kFine);
    CHECK(classic_surface_flags("woodsign.bmp", true, true) == 0);
}

TEST_CASE("Terrain variation preserves layer sums and pure texels") {
    using zone_surface_test::terrain_transfer;
    CHECK(render::zone_surface::natural_ground("KAR_GRASS01.bmp"));
    CHECK_FALSE(render::zone_surface::natural_ground("wall01.dds"));
    for (float noise : {-1.0f, 0.0f, 1.0f}) {
        CHECK(terrain_transfer(0, 1, noise) == 0);
        CHECK(terrain_transfer(1, 0, noise) == 0);
        const float shift = terrain_transfer(0.1f, 0.5f, noise);
        CHECK(0.1f + shift >= 0);
        CHECK(0.5f - shift >= 0);
        CHECK((0.1f + shift) + (0.5f - shift) == doctest::Approx(0.6f));
        if (noise != 0) CHECK(shift * noise > 0);
    }
}

TEST_CASE("carried light: invalid arguments preserve the previous mode and percentage") {
    auto mode = app::DebugCarriedLight::Old;
    int share = 25;
    for (auto args : {"above bogus", "above 101", "above -1", "above 20x", "even 40", "above 30 extra"}) {
        CHECK_FALSE(app::parse_carried_light(args, mode, share));
        CHECK(mode == app::DebugCarriedLight::Old);
        CHECK(share == 25);
    }
    CHECK(app::parse_carried_light("above 0", mode, share));
    CHECK(mode == app::DebugCarriedLight::Above);
    CHECK(share == 0);
    CHECK(app::parse_carried_light("above 100", mode, share));
    CHECK(share == 100);
}

TEST_CASE("daylight fill warms the ground return and cools open shade without scaling lamps") {
    using namespace render;
    const auto day = render::daylight(12.f, true);
    const auto base = make_scene_lighting({}, {}, 0, LightingMode::Modern, day);
    auto scene = base;
    scene.shadow_params = {1.f, 1.f / 2048.f, 1.f, 0.f};
    apply_daylight_fill(scene, day.to_sun.z, 0.f);
    const auto sky = scene.sky - base.sky;
    const auto ground = scene.ground - base.ground;
    CHECK(sky.b > sky.r);
    CHECK(sky.r > 0.f);
    CHECK(ground.r > ground.b);
    CHECK(ground.b > 0.f);
    CHECK(scene.sky.w == base.sky.w);
    CHECK(scene.ground.w == base.ground.w);
    CHECK(scene.vision == base.vision);
    CHECK(scene.light.r > base.light.r);
    CHECK(scene.light.b < base.light.b);
    CHECK(scene.shadow_params == glm::vec4(1.f, 1.f / 2048.f, 1.f, 1.f));
    auto rain = base;
    apply_daylight_fill(rain, day.to_sun.z, 0.5f);
    CHECK(rain.sky.b == doctest::Approx(base.sky.b + sky.b * 0.5f));
    CHECK(rain.shadow_params.w == 0.5f);
}

TEST_CASE("daylight fill leaves night, the horizon, indoor zones, full storms and classic lighting unchanged") {
    using namespace render;
    const auto check = [](Daylight d, LightingMode mode, float storm) {
        const auto original = make_scene_lighting({}, {}, 0, mode, d);
        auto scene = original;
        apply_daylight_fill(scene, d.to_sun.z, storm);
        CHECK(scene.sky == original.sky);
        CHECK(scene.ground == original.ground);
        CHECK(scene.light == original.light);
        CHECK(scene.shadow_params == original.shadow_params);
    };
    check(render::daylight(23.f, true), LightingMode::Modern, 0.f);
    check(render::daylight(12.f, false), LightingMode::Modern, 0.f);
    check(render::daylight(12.f, true), LightingMode::Modern, 1.f);
    check(render::daylight(12.f, true), LightingMode::Classic, 0.f);
    auto horizon = render::daylight(6.f, true);
    horizon.to_sun.z = 0.f;
    check(horizon, LightingMode::Modern, 0.f);
}

TEST_CASE("Sky clock: /debug_timeday reads a 24-hour time as the sky's hour") {
    std::optional<float> hour;
    CHECK(game::parse_sky_hour("14", hour));
    REQUIRE(hour);
    CHECK(*hour == doctest::Approx(14.0f));
    CHECK(game::parse_sky_hour(" 6:30 ", hour));
    CHECK(*hour == doctest::Approx(6.5f));
    CHECK(game::parse_sky_hour("0", hour)); // midnight is the clock's 24
    CHECK(*hour == doctest::Approx(24.0f));
    CHECK(game::parse_sky_hour("0:15", hour));
    CHECK(*hour == doctest::Approx(24.25f));
    CHECK(game::parse_sky_hour("24", hour));
    CHECK(*hour == doctest::Approx(24.0f));
    for (const char* bad : {"25", "24:30", "12:60", "noon", "1:2:3", "-1", "123"}) {
        CAPTURE(bad);
        CHECK_FALSE(game::parse_sky_hour(bad, hour));
        CHECK(*hour == doctest::Approx(24.0f)); // left as it was
    }
    CHECK(game::parse_sky_hour("off", hour));
    CHECK_FALSE(hour);
    hour = 12.0f;
    CHECK(game::parse_sky_hour("", hour));
    CHECK_FALSE(hour);
}
