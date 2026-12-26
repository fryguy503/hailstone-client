#pragma once

// Character model viewer (--model): draws one or more classic character
// models in a row, animated and dressed, optionally standing in a zone.

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "render/scene_lighting.h"
#include "render/scene_options.h"

namespace hailstone::render { class RendererChoice; }

namespace hailstone::app {

struct ModelViewerOptions {
    std::string game_dir;
    std::string classic_dir;
    bool validation = false;
    int frames = 0;
    std::string screenshot;
    render::SceneOptions scene;
    bool modern = false; // --lighting modern: the models and zone in daylight at `hour` (render/scene_lighting.h)
    float hour = 12.0f;
    std::vector<std::string> codes; // model codes, e.g. HUM, ELF; or race ids as "r:<race>[:<gender>]"
    bool luclin = false;            // --luclin: the Luclin player models eqclient.ini enables
    std::string look;               // --dress: default appearance "key=value/..." (see --help)
    std::string anim = "P01";       // clip code ("" = rest pose)
    std::string upper_anim;         // a clip the upper body plays over `anim` (render/actor_layers.h); "" none
    std::optional<float> anim_time; // fixed clip time in seconds; default runs in real time
    float size = 6.0f;              // spawn size (EQ: 6 is a normal human)
    float heading = 0.0f;           // model heading, 0..512 (0 faces +X)
    std::string zone;               // optional: stand the models in this zone ...
    std::optional<glm::vec3> at;    // ... with the first model's origin here (spawn coordinates)
    std::optional<glm::vec3> camera_pos;
    std::optional<float> yaw_deg, pitch_deg;
    int clip_plane = 15;
    int spell_effect = 0; // --spell-effect: a spellsnew.eff effect replayed on the models (0 none)
    int spell_stage = 0;  // its stage: 0 cast, 1 projectile, 2 impact
    int spell_id = 0;     // --spell-id: the EQ spell it plays as, for an extension's [spell <n>] looks (0 none)
    bool ride = false;    // --ride: the models in pairs, the second of each seated on the first (a mount)
    bool breath = false;  // --breath: the models breathe as in the cold (game/breath.h)
    float frame_dt = 0.0f; // --frame-dt: > 0, the clock moves this many seconds a frame, not with the wall clock
    float orbit = 0.0f;    // --orbit: the camera circles the first model at this many degrees a second
    float spin = 0.0f;     // --spin: the models turn on the spot at this many degrees a second
    bool look_at_camera = false; // --look-at-camera: Luclin models turn their heads to the camera (render/head_look.h)
    bool screenshot_generated = false; // --screenshot-generated (with --frame-gen): the in-between frame too
    std::string record;   // --record: a folder each recorded frame is saved to, frame_00000.png ...; empty: none
    int record_every = 1; // --record-every: every this many frames
    int record_width = 0; // --record-width: frames wider are shrunk by a whole factor until they fit; 0 as drawn
    int armor_min_brightness = 0; // --armor-min-brightness P: display.armor_min_brightness, percent (0 off)
    int dye_boost = 0;    // --dye-boost P: display.dye_boost, percent (0 off)

    render::SceneLighting classic_lighting() const {
        auto lighting = render::classic_full_bright();
        lighting.to_light.w = static_cast<float>(armor_min_brightness) / 100.0f;
        return lighting;
    }
};

// The file --record saves frame `frame` to (every `every` frames: the n-th saved is frame_<n>.png, five digits), or
// nullopt for a frame it skips or when `dir` is empty.
inline std::optional<std::filesystem::path> record_frame_path(const std::filesystem::path& dir, int frame, int every) {
    if (dir.empty() || frame < 0) return std::nullopt;
    every = std::max(every, 1);
    if (frame % every != 0) return std::nullopt;
    char name[32];
    std::snprintf(name, sizeof name, "frame_%05d.png", frame / every);
    return dir / name;
}

int run_model_viewer(const ModelViewerOptions& options, render::RendererChoice& renderer);

} // namespace hailstone::app
