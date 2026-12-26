#pragma once

// The zone lights' shadows for a renderer module that draws them (rhi::kDrawsLampShadows; docs/graphics.md "Light
// shadows"), planned with the Vulkan renderer's PointShadows as its plan_point_shadows and draw_point_shadows plan
// them (render/point_shadow_pass.h): the lights near the camera that light the most get a cube, each light's cube of
// the zone is drawn once when it gets its slot (and again when an animated cutout in its reach changes), a couple of
// faces a frame (PointShadows::next_cube_faces: a cube takes three frames, all six faces a frame behind the loading
// screen, PointShadows::set_all_faces_per_frame), the lighting takes the built cubes' shadow entries
// (PointShadows::apply), and each zone light its entry for the light grid's readers (LampShadowEntries). The module keeps the map between frames (rhi::Effects::lamp_size); PortableZone plans
// the cubes' faces (rhi::Zone::lamp_faces).
//
// A lamp with characters, doors and objects or an animated object's moving parts in its reach is live: each frame its
// cache is copied into its live cube (rhi::Effects::lamp_copies) and they are drawn over it (the zone's, the objects'
// and the characters' lamp faces), and the scene reads that cube. The lights that move (the carried light, the
// spells') have slots of their own (PointShadows::set_dynamic) and no cache: their cube is drawn whole, the zone, the
// objects and the characters round them, each frame their sphere touches the view.
//
// Each cache is read back once it is drawn (Renderer::ask_lamp_read, read_back) and made an occluder
// (point_shadow_occluder): a character hidden behind it is left out of the lamp's live cube, and a lamp left with no
// character, object or animated part reads its cache.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/point_shadows.h"
#include "render/rhi.h"

namespace hailstone::assets { struct PointLight; }

namespace hailstone::render {

struct SceneLighting;
struct Daylight;

// A cube of the zone drawn this frame: the slot's cache (its cube is the slot's number), its light, and the faces drawn
// this frame (`face_count` from `first_face`; the cube's others in the frames before or after).
struct LampCube {
    std::uint32_t slot = 0;
    glm::vec3 light{0.0f};
    float radius = 0.0f;
    std::uint32_t first_face = 0, face_count = kPointShadowFaces;
    bool refresh = false; // drawn again for a cutout's new frame: the cube is in use meanwhile
};

// A cube drawn this frame over what it holds, or whole: a lamp's live cube (its cache copied into it, then what moves
// in the light's reach drawn over it), or a moving light's (`moving_light`: the zone round it, cleared first, then
// the objects and the characters but those it leaves out).
struct LampLive {
    std::uint32_t slot = 0, cube = 0; // the lamp's slot, or the moving light's among PointShadows::dynamic_slots
    glm::vec3 light{0.0f};
    float radius = 0.0f;
    std::vector<PointShadowChunk> moving; // the zone's animated chunks in reach, which its cache leaves out
    bool moving_light = false;
    std::uint32_t skip_spawn = 0; // a moving light's: a character left out (its carrier; 0 none)
    bool skip_around = false;     // a moving light's: leave out the characters it lies within (a spell's)
    // A live lamp's cache as an occluder (PointShadows::occluder): a character behind it in every cell it can touch
    // is left out (point_shadow_hidden). Valid until the next plan; empty: none hidden.
    std::span<const float> occluder;
};

// The number PointShadows::sync takes for a module's map: it changes with the faces' size and with the renderer's
// shadow epoch (Renderer::shadow_epoch: a new device, or a frame not drawn, whose cubes were never drawn).
std::uint32_t lamp_map_number(std::uint32_t size, std::uint64_t epoch);

class LampShadowPlan {
public:
    // The zone's lights changed (a new zone, the fires' lights): each light's entry is found by its key anew.
    void lights_changed() { keyed_ = false; }

    // This frame's: `slots` lights at most (SceneOptions::light_shadows, 0 none) with faces `size` texels a side,
    // `epoch` the renderer's (lamp_map_number), the zone's `lights`, the camera, the frame's step and daylight (as
    // PointShadows::update takes them) and the zone's texture clock (its animated cutouts' frames). `movers`: whether
    // a character, door or object stands in a light's reach (its position, its radius), a character hidden behind
    // `occluder` (the cache's, PointShadows::occluder; point_shadow_hidden) not counting, asked for the lamps with a
    // cache; none without it. Picks the lights, plans the caches to draw (cubes()) and the live cubes (live(),
    // copies()), fills `lighting`'s point shadow entries from the caches drawn before (a live lamp's naming its live
    // cube), and each light's entry (entries()). `moving_lights`: the lights that move this frame, exactly as the
    // lighting's list has them (ClientApp::scene_lighting); their cubes are drawn (live(), moving_light) while their
    // sphere touches `view_proj` (point_shadow_in_view; every frame without it). With no slots or lights, none of any.
    using Movers = std::function<bool(const glm::vec3& light, float radius, std::span<const float> occluder)>;
    void plan(PointShadows& shadows, std::uint32_t slots, std::uint32_t size, std::uint64_t epoch,
              std::span<const assets::PointLight> lights, const glm::vec3& camera, float dt, const Daylight& sky,
              std::uint64_t texture_ms, SceneLighting& lighting, const Movers& movers = {},
              const DynamicShadowLights& moving_lights = {}, const glm::mat4* view_proj = nullptr);
    // The cube plan picked for this frame (the one under way, at most one), and its faces; and, once the zone has
    // planned them, that they are drawn this frame (PointShadows::finish_cube_faces; on its sixth face the cube is
    // built and its shadow shows from the next frame): `cutouts` the animated cutouts in its reach and `moving` its
    // animated chunks (left out of it, drawn into its live cube), by cube, as this frame finds them.
    std::span<const LampCube> cubes() const { return cubes_; }
    // Those of new lamps alone: what the loading screen waits for (a cutout's refreshes never end).
    std::size_t new_cubes() const {
        std::size_t n = 0;
        for (const LampCube& c : cubes_) n += c.refresh ? 0 : 1;
        return n;
    }
    void built(PointShadows& shadows, std::span<const std::vector<ShadowCutout>> cutouts,
               std::span<const std::vector<PointShadowChunk>> moving = {});
    // A cache the module read back (Renderer::take_lamp_read), before plan: its occluder for the slot whose drawing
    // `tag` names (dropped when that slot was drawn again since); `texels` its six faces, rows of `size` 16-bit depths.
    void read_back(PointShadows& shadows, std::uint64_t tag, std::uint32_t size, std::span<const std::uint16_t> texels);
    // After plan: the cache to read back (Renderer::ask_lamp_read), its cube and the drawing it is (Slot::build); none
    // when every one is read, or the faces are not a whole number of occluder cells.
    struct ReadAsk {
        std::uint32_t cube = 0;
        std::uint64_t tag = 0;
    };
    const std::optional<ReadAsk>& read_ask() const { return read_ask_; }
    // This frame's live cubes and moving lights' cubes, and the copies of caches into live cubes
    // (rhi::Effects::lamp_copies).
    std::span<const LampLive> live() const { return live_; }
    std::span<const rhi::LampCopy> copies() const { return copies_; }

    // The map for rhi::Effects: the faces' size and the cubes (point_shadow_cubes), 0 none.
    std::uint32_t size() const { return size_; }
    std::uint32_t map_cubes() const { return map_cubes_; }
    // Each zone light's shadow entry this frame (kNoLampShadow none), by its number; and the lights that have one.
    std::span<const std::int32_t> entries() const { return entries_; }
    std::span<const std::uint32_t> shadowed() const { return shadowed_; }

private:
    std::vector<LampCube> cubes_;
    std::vector<LampLive> live_;
    std::vector<rhi::LampCopy> copies_;
    std::optional<ReadAsk> read_ask_;
    std::vector<std::int32_t> entries_;
    std::vector<std::uint32_t> shadowed_;
    LampShadowEntries by_key_;
    std::size_t keyed_lights_ = 0;
    bool keyed_ = false;
    std::uint32_t size_ = 0, map_cubes_ = 0;
};

} // namespace hailstone::render
