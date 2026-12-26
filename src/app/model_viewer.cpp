#include "app/model_viewer.h"

#include "app/actor_emitters.h"
#include "app/actor_glows.h"
#include "app/model_renderer.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>

#include <glm/gtc/matrix_transform.hpp>
#include <system_error>
#include <utility>

#include "assets/character.h"
#include "assets/model_points.h"
#include "assets/spell_effects.h"
#include "assets/zone.h"
#include "core/asset_folder.h"
#include "core/file_writer.h"
#include "core/game_dir.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "game/anim_layers.h"
#include "game/appearance.h"
#include "game/breath.h"
#include "game/coords.h"
#include "game/effect_hooks.h"
#include "game/light_list.h"
#include "game/particles.h"
#include "game/race_models.h"
#include "game/scene_light.h"
#include "game/spawn_heights.h"
#include "game/view_distance.h"
#include "app/window_icon.h"
#include "platform/window.h"
#include "render/actor_draw.h"
#include "render/camera.h"
#include "render/head_look.h"
#include "render/ambient_probe.h"
#include "render/scene_lighting.h"
#include "render/renderer_choice.h"

namespace hailstone::app {

namespace {

struct Entry {
    std::string code;
    std::uint16_t race = 0; // 0: unknown (a code was given)
    std::uint8_t gender = 0;
    game::Appearance look;
    std::optional<float> size; // "size=S" in its look: its own spawn size
};

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    for (std::size_t p = 0; p <= s.size();) {
        std::size_t q = std::min(s.find(sep, p), s.size());
        if (q > p) out.push_back(s.substr(p, q - p));
        p = q + 1;
    }
    return out;
}

// "key=value" settings (see --help) applied to an appearance.
void apply_look(game::Appearance& a, const std::string& spec) {
    static constexpr std::pair<const char*, int> kSlots[] = {
        {"head", 0}, {"chest", 1}, {"arms", 2}, {"wrists", 3}, {"hands", 4}, {"legs", 5}, {"feet", 6}, {"pri", 7}, {"sec", 8},
    };
    for (const auto& kv : split(spec, '/')) {
        auto hs = kv.find('=');
        if (hs == std::string::npos) throw std::runtime_error("appearance setting without '=': " + kv);
        std::string k = kv.substr(0, hs), v = kv.substr(hs + 1);
        auto num = static_cast<std::uint32_t>(std::strtoul(v.c_str(), nullptr, k == "tint" ? 16 : 10));
        if (k == "tex") a.texture = static_cast<std::uint8_t>(num);
        else if (k == "helm") a.helm = static_cast<std::uint8_t>(num);
        else if (k == "face") a.face = static_cast<std::uint8_t>(num);
        else if (k == "hair") a.hair_style = static_cast<std::uint8_t>(num);
        else if (k == "beard") a.beard = static_cast<std::uint8_t>(num);
        else if (k == "haircolor") a.hair_color = static_cast<std::uint8_t>(num);
        else if (k == "beardcolor") a.beard_color = static_cast<std::uint8_t>(num);
        else if (k == "eyes") a.eye_color1 = a.eye_color2 = static_cast<std::uint8_t>(num);
        else if (k == "heritage") a.drakkin_heritage = num;
        else if (k == "tattoo") a.drakkin_tattoo = num;
        else if (k == "details") a.drakkin_details = num;
        else if (k == "showhelm") a.show_helm = num != 0;
        else if (k == "npctint") a.npc_tint = num;
        else if (k == "class") a.class_id = static_cast<std::uint8_t>(num);
        // Hero's forge: hf=N gives slot s (0..6) the id N + s (NewArmorTagData's sets, 2000 + slot).
        else if (k == "hf") for (int sl = 0; sl <= 6; ++sl) a.hero_forge[static_cast<std::size_t>(sl)] = num + static_cast<std::uint32_t>(sl);
        // hf0..hf6=N: one slot's hero's forge id (hf1=10801: the chest).
        else if (k.size() == 3 && k.starts_with("hf") && k[2] >= '0' && k[2] <= '6')
            a.hero_forge[static_cast<std::size_t>(k[2] - '0')] = num;
        else if (k == "armor") for (int sl = 1; sl <= 6; ++sl) a.material[static_cast<std::size_t>(sl)] = num;
        else if (k == "tint") for (int sl = 0; sl <= 6; ++sl) a.tint[static_cast<std::size_t>(sl)] = num | 0xff000000u;
        else {
            bool found = false;
            for (auto [name, slot] : kSlots)
                if (k == name) {
                    a.material[static_cast<std::size_t>(slot)] = num;
                    found = true;
                }
            if (!found) throw std::runtime_error("unknown appearance setting " + k);
        }
    }
}

// "HUM", "r:1:0" (race 1, gender 0), with an optional "/key=value/..." look.
Entry resolve(const std::string& s, const std::string& default_look) {
    Entry e;
    auto slash = s.find('/');
    std::string head = s.substr(0, slash);
    e.code = head;
    if (head.starts_with("r:")) {
        char* end = nullptr;
        long race = std::strtol(head.c_str() + 2, &end, 10);
        long gender = (end && *end == ':') ? std::strtol(end + 1, nullptr, 10) : 0;
        e.race = static_cast<std::uint16_t>(race);
        e.gender = static_cast<std::uint8_t>(gender);
        const auto* rm = game::find_race_model(e.race, e.gender);
        if (!rm) throw std::runtime_error("race " + head + " has no model code");
        e.code = std::string(rm->code);
    }
    if (!default_look.empty()) apply_look(e.look, default_look);
    if (slash != std::string::npos) {
        std::string rest;
        for (const auto& kv : split(s.substr(slash + 1), '/')) {
            if (kv.starts_with("size=")) e.size = std::strtof(kv.c_str() + 5, nullptr);
            else rest += (rest.empty() ? "" : "/") + kv;
        }
        if (!rest.empty()) apply_look(e.look, rest);
    }
    return e;
}

} // namespace

int run_model_viewer(const ModelViewerOptions& opts, render::RendererChoice& choice) {
    if (opts.game_dir.empty()) throw std::runtime_error("--model needs --game-dir or EQ_GAME_DIR");
    GameDir game = open_game_dir(opts.game_dir, opts.classic_dir);
    auto t0 = std::chrono::steady_clock::now();
    auto library = std::make_shared<assets::CharacterLibrary>(assets::CharacterLibrary::load(game, opts.zone, opts.luclin));
    log::info("character library: {} archives, {} models in {} ms", library->archives().size(),
              library->model_codes().size(),
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());

    std::vector<std::shared_ptr<const assets::CharacterModel>> models;
    std::vector<std::shared_ptr<const assets::CharacterMesh>> meshes;
    std::vector<Entry> entries;
    std::vector<std::vector<std::uint8_t>> bone_groups(opts.codes.size()); // per model, for --upper-anim
    std::vector<render::HeadLookState> looks(opts.codes.size());            // per model, for --look-at-camera
    for (const auto& c : opts.codes) {
        Entry e = resolve(c, opts.look);
        const std::string& code = e.code;
        auto m = library->model(code);
        if (!m) {
            log::warn("model {} ({}) is not available", c, code);
            continue;
        }
        const auto* clip = m->clip(opts.anim);
        log::info("{}: {} bones, {} triangles, rest bounds z {:.2f}..{:.2f}, clip {} {}", m->code, m->bone_names.size(),
                  m->indices.size() / 3, m->bounds_min.z, m->bounds_max.z, opts.anim.empty() ? "rest" : opts.anim,
                  clip ? std::format("{} frames x {} ms", clip->frame_count, clip->frame_ms) : "missing (rest pose)");
        auto mesh = library->dress(*m, e.look);
        if (mesh) log::info("{}: dressed {} vertices, {} parts", c, mesh->vertices.size(), mesh->parts.size());
        meshes.push_back(std::move(mesh));
        entries.push_back(std::move(e));
        models.push_back(std::move(m));
    }
    if (models.empty()) throw std::runtime_error("no model to show");
    // SetHeights in zone (0xddfba4 clear) for the model scale and the EQG root drop.
    auto text = [&](std::string_view file) {
        auto bytes = game.read(file);
        return bytes ? std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()) : std::string();
    };
    const game::HeightTables heights_data = game::parse_height_tables(text("racedata.txt"), text("Resources/moddat.ini"));

    std::optional<assets::Zone> zone;
    if (!opts.zone.empty()) zone = assets::load_zone(game, opts.zone);

    platform::Window window(choice.window({}));
    apply_window_icon(window);
    auto renderer = make_model_renderer(choice, {window, game, library, opts.validation, &opts, zone ? &*zone : nullptr});
    render::Daylight sky = render::daylight(opts.hour, true);
    // The zone's baked light where the models stand (render/ambient_probe.h), as the client lights its characters.
    render::WorldDetail world_detail;
    render::AmbientProbe ambient;
    glm::vec4 probe(0.0f);
    if (zone) {
        ambient = render::AmbientProbe(*zone);
        glm::vec4 at = ambient.sample(opts.at.value_or(glm::vec3(0.0f)) + glm::vec3(0.0f, 0.0f, 3.0f));
        probe = render::ProbeBlend().update(at, 0.0f);
    }

    // Lay the models out in a row along +Y, facing +X by default.
    glm::vec3 origin = opts.at.value_or(glm::vec3(0.0f));
    std::vector<render::ActorDraw> draws;
    float y = 0.0f, top = 0.0f, scale = 1.0f;
    for (std::size_t i = 0; i < models.size(); ++i) {
        const auto& m = *models[i];
        std::uint16_t race = entries[i].race;
        std::uint8_t gender = entries[i].gender;
        if (!race) // a code: find its race for the scale rule
            for (std::uint16_t r = 1; r < 3000 && !race; ++r)
                for (std::uint8_t g = 0; g < 3; ++g)
                    if (const auto* rm = game::find_race_model(r, g); rm && rm->code == m.code) {
                        race = r;
                        gender = g;
                        break;
                    }
        game::SpawnHeights h;
        h.height = entries[i].size.value_or(opts.size);
        game::set_heights(h, game::height_inputs(&heights_data, race, gender, false), 0.0f, 1.0f);
        scale = h.model_scale;
        log::info("{}: Height {:.2f}, model scale {:.4f}, AvatarHeight {:.4f}, ViewHeight {:.4f}", m.code, h.height,
                  h.model_scale, h.avatar_height, h.view_height);
        if (race) { // as the spawn unserializer does: PC races fold tex into slots 1-6
            game::Appearance look = entries[i].look;
            game::normalize_appearance(look, race);
            if (!(look == entries[i].look)) meshes[i] = library->dress(m, look);
        }
        float width = std::max(m.bounds_max.y - m.bounds_min.y, 2.0f) * scale; // the row runs along Y
        const bool rider = opts.ride && (i % 2) == 1;
        if (i > 0 && !rider) y += width * 0.5f;
        render::ActorDraw a;
        a.model = &m;
        a.mesh = meshes[i].get();
        a.position = origin + glm::vec3(0.0f, y, render::actor_model_z_offset(m, scale, &heights_data));
        a.yaw = game::heading_to_yaw(opts.heading);
        a.motion_key = i + 1; // its bones a frame ago (the temporal upscaler's and frame generation's motion)
        a.scale = scale;
        a.clip = m.clip(opts.anim) ? m.clip(opts.anim) : m.clip("");
        if (!opts.upper_anim.empty() && m.clip(opts.upper_anim)) {
            a.upper_clip = m.clip(opts.upper_anim);
            auto& groups = bone_groups[i];
            for (const auto& name : m.bone_names)
                groups.push_back(m.eqg ? game::new_style_bone_group(name) : game::classic_bone_group(name));
            a.bone_groups = &groups;
        }
        if (rider) {
            a.clip = &m.riding_clip(false);
            // Unseated (a mount without the dag), it stands where its spawn is: on the mount's spot.
            a.position.x = draws.back().position.x;
            a.position.y = draws.back().position.y;
            draws.push_back(a);
            continue;
        }
        draws.push_back(a);
        y += width * 0.5f + 4.0f * scale;
        top = std::max(top, m.bounds_max.z * scale + a.position.z - origin.z);
    }
    float row = draws.back().position.y - origin.y;

    render::FlyCamera camera;
    // Fit the row (horizontal half-angle about 54 degrees at 16:9) and the height.
    float distance = std::max(row * 0.42f + 6.0f * scale, top * 2.2f);
    camera.position = opts.camera_pos.value_or(origin + glm::vec3(distance, row * 0.5f, top * 0.25f));
    camera.yaw = glm::radians(opts.yaw_deg.value_or(180.0f));
    camera.pitch = glm::radians(opts.pitch_deg.value_or(-5.0f));
    camera.near_plane = 0.5f;
    // --orbit: round the first model's middle, at the distance and height the camera starts at.
    const glm::vec3 orbit_centre = draws.front().position + glm::vec3(0.0f, 0.0f, top * 0.25f);
    const glm::vec2 orbit_arm = glm::vec2(camera.position - orbit_centre);
    const float orbit_radius = glm::length(orbit_arm);
    const float orbit_start = std::atan2(orbit_arm.y, orbit_arm.x);

    game::ViewDistance view = game::compute_view_distance({}, opts.clip_plane);
    if (!zone) view.fog_color = glm::vec3(0.35f, 0.4f, 0.5f);

    // --spell-effect: the stage's emitters on every model's spell points for 2.5 s (a cast time), replayed every 3 s.
    std::vector<assets::SpellEffect> effects;
    game::ParticleSystem particles;
    IniFile sp_offsets;
    if (auto path = game.find("Resources/SPOffsets.ini")) sp_offsets.load(*path);
    assets::SpellPoints spell_points([&](std::string_view section, std::string_view key) {
        std::optional<float> v;
        if (auto value = sp_offsets.get(section, key)) v = std::strtof(value->c_str(), nullptr);
        return v;
    });
    auto point_world = [&](std::size_t i, int point) -> std::optional<glm::mat4> {
        const auto& sp = spell_points.of(*draws[i].model);
        glm::mat4 bone;
        if (point < 0 || point >= 10 || !((sp.mask >> point) & 1u) ||
            !render::actor_bone_world(draws[i], sp.bone[static_cast<std::size_t>(point)], bone))
            return std::nullopt;
        return bone * sp.local[static_cast<std::size_t>(point)];
    };
    if (opts.spell_effect > 0) {
        auto edd = game.read("spellsnew.edd");
        auto eff = game.read("spellsnew.eff");
        if (!edd || !eff) throw std::runtime_error("--spell-effect needs spellsnew.edd and spellsnew.eff");
        particles = game::ParticleSystem(assets::parse_edd(*edd));
        effects = assets::parse_spell_effects(*eff);
        if (static_cast<std::size_t>(opts.spell_effect) >= effects.size()) throw std::runtime_error("no such spell effect");
        const auto& fx = effects[static_cast<std::size_t>(opts.spell_effect)];
        log::info("spell effect {} '{}', stage {}", opts.spell_effect, fx.name, opts.spell_stage);
        for (const auto& slot : fx.stages[static_cast<std::size_t>(std::clamp(opts.spell_stage, 0, 2))].slots)
            if (slot.emitter > 0) {
                // (a spellsnew.eff slot may name an emitter past spellsnew.edd's end)
                const auto i = static_cast<std::size_t>(slot.emitter);
                const auto& defs = particles.definitions();
                log::info("  emitter {} '{}' location {} attach {}", slot.emitter,
                          i < defs.size() ? defs[i].name : std::string("(not in spellsnew.edd)"), slot.location,
                          slot.attach);
            }
    }
    double next_effect = 0.0;
    // An extension's effects for --spell-effect (game/effect_hooks.h), one a model each time it is replayed: drawn
    // as still emitters of their own keys.
    struct ExtraEffect {
        std::unique_ptr<game::EffectRun> run;
        std::size_t model = 0;
        std::uint32_t key = 0;
        std::size_t layers = 0;
    };
    std::vector<ExtraEffect> extra_effects;
    game::EffectStills extra_stills;
    std::vector<game::EffectLayer> extra_layers;
    std::uint32_t extra_serial = 0;
    auto feet = [&](std::size_t i) {
        glm::mat4 m = render::actor_draw_matrix(draws[i]);
        for (int c = 0; c < 3; ++c) m[c] = glm::vec4(glm::normalize(glm::vec3(m[c])), 0.0f);
        m[3] = glm::vec4(draws[i].position, 1.0f);
        return m;
    };
    // The models' and held items' own emitters (app/actor_emitters.h).
    auto& actor_emitters = renderer->emitters();
    for (const auto& entry : entries)
        for (const auto hand : {game::kSlotPrimary, game::kSlotSecondary}) {
            const auto number = entry.look.material[static_cast<std::size_t>(hand)];
            if (!number) continue;
            const auto report = library->inspect_item(number, actor_emitters.simulation().definitions().size());
            log::info("{} IT{}: source {} known {} materials {} triangles {} missing diffuse {} maps {} points {} invalid emitters {}",
                      entry.code, number, report.source.empty() ? "-" : report.source, report.known,
                      report.materials, report.triangles, report.missing_diffuse, report.missing_maps,
                      report.missing_points, report.invalid_emitters);
        }
    std::vector<ActorEmitters::Actor> emitter_actors;
    // --breath: each model's mouth point, and a rhythm per model as in the cold (game/breath.h).
    game::Breathing breathing;
    std::vector<game::Breather> breathers;
    if (opts.breath) {
        actor_emitters.set_point_world([&](std::uint32_t id, int point, glm::mat4& world) {
            if (id < 1 || id > draws.size()) return false;
            const auto m = point_world(id - 1, point);
            if (m) world = *m;
            return m.has_value();
        });
        // SpellParticles::breath_mouth_world's: a classic HUM or HUF breathes from below its mouth point.
        actor_emitters.set_breath_mouth([&](std::uint32_t id, glm::mat4& world) {
            if (id < 1 || id > draws.size()) return false;
            const auto m = point_world(id - 1, ActorEmitters::kMouthPoint);
            if (!m) return false;
            world = *m;
            const auto& model = *draws[id - 1].model;
            const int bone = spell_points.of(model).bone[ActorEmitters::kMouthPoint];
            if (bone < 0 || static_cast<std::size_t>(bone) >= model.bone_names.size()) return true;
            const std::string& name = model.bone_names[static_cast<std::size_t>(bone)];
            const bool ini_z = name.size() >= 3 && sp_offsets.get(name.substr(0, 3), "ZOffset").has_value();
            const float drop = game::breath_mouth_drop(name, ini_z);
            world = world * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, drop));
            return true;
        });
        if (!actor_emitters.has_breath()) log::warn("--breath: the actor file has no cold mist (cool_ice10, cool_ice02)");
    }
    // Held items' glows (app/actor_glows.h).
    auto& actor_glows = renderer->glows();
    std::vector<ActorEmitters::Actor> glow_actors;

    auto start = std::chrono::steady_clock::now();
    auto last = start;
    for (int frame = 0; window.poll_events(); ++frame) {
        if (opts.frames && frame >= opts.frames) break;
        auto capture = viewer_capture(opts, frame);
        if (frame == 0 && !opts.record.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(opts.record, ec);
        }
        if (window.input().was_pressed(platform::Key::Escape)) break;
        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - last).count();
        last = now;
        double t = std::chrono::duration<double>(now - start).count();
        if (opts.frame_dt > 0.0f) {
            dt = opts.frame_dt;
            t = frame * static_cast<double>(opts.frame_dt);
        }

        const auto& in = window.input();
        // A timed run (--frames: a test, a screenshot) takes no input: whatever the person at the computer types or
        // moves while the window has the focus would move the camera.
        const bool interactive = opts.frames == 0;
        window.set_mouse_captured(interactive && in.right_button);
        if (interactive && in.right_button) camera.rotate(-in.mouse_dx * 0.0025f, -in.mouse_dy * 0.0025f);
        glm::vec3 move(0.0f);
        if (in.is_down(platform::Key::W)) move += camera.forward();
        if (in.is_down(platform::Key::S)) move -= camera.forward();
        if (in.is_down(platform::Key::D)) move += camera.right();
        if (in.is_down(platform::Key::A)) move -= camera.right();
        if (in.is_down(platform::Key::Space)) move.z += 1.0f;
        if (in.is_down(platform::Key::LeftCtrl)) move.z -= 1.0f;
        if (interactive && glm::dot(move, move) > 0.0f) camera.position += glm::normalize(move) * 20.0f * dt;
        if (opts.orbit != 0.0f && orbit_radius > 0.0f) {
            const float a = orbit_start + glm::radians(opts.orbit) * static_cast<float>(t);
            camera.position = glm::vec3(orbit_centre.x + orbit_radius * std::cos(a),
                                        orbit_centre.y + orbit_radius * std::sin(a), camera.position.z);
            camera.yaw = a + glm::pi<float>(); // facing the centre
        }

        for (auto& a : draws) {
            a.time = a.upper_time = opts.anim_time.value_or(static_cast<float>(t));
            a.global_ms = static_cast<std::uint32_t>(static_cast<std::uint64_t>(t * 1000.0));
        }
        if (opts.spin != 0.0f)
            for (auto& a : draws) a.yaw = game::heading_to_yaw(opts.heading) + glm::radians(opts.spin) * static_cast<float>(t);
        if (opts.ride)
            for (std::size_t i = 1; i < draws.size(); i += 2) {
                bool seated = render::actor_seat_rider(draws[i - 1], draws[i], &heights_data);
                if (frame == 0) {
                    const auto& mm = *draws[i - 1].model;
                    int bone = mm.mount_point_bone(draws[i].model->code);
                    log::info("ride: {} on {}: dag 0xe {} ({}), seated {}, rider origin z {:.3f} (mount origin z {:.3f})",
                              draws[i].model->code, mm.code, bone,
                              bone >= 0 ? mm.bone_names[static_cast<std::size_t>(bone)] : std::string("none"), seated,
                              draws[i].position.z, draws[i - 1].position.z);
                }
            }
        // --look-at-camera: each model's head follows the camera within its cone (render/head_look.h), from its
        // head joint as it is placed.
        if (opts.look_at_camera)
            for (std::size_t i = 0; i < draws.size() && i < looks.size(); ++i) {
                auto& a = draws[i];
                if (!render::prepare_head_look(looks[i], *a.model)) continue;
                const glm::mat4 placed = render::actor_draw_matrix(a);
                const glm::vec3 eye(placed * glm::vec4(looks[i].head_rest, 1.0f));
                const glm::vec3 aim = glm::inverse(glm::mat3(placed)) * (camera.position - eye);
                render::step_head_look(looks[i], aim, dt);
                a.look = render::head_look_pose(looks[i]);
                if (frame == 0 || frame + 1 == opts.frames)
                    log::info("look: {}: neck {} head {} ({}) {:.1f} above the origin, top {:.1f}, camera {:.0f} deg "
                              "round, {:.0f} up; turned {:.0f}, {:.0f}",
                              a.model->code, looks[i].neck, looks[i].head,
                              a.model->bone_names[static_cast<std::size_t>(looks[i].head)], eye.z - a.position.z,
                              a.model->standing_top() * a.scale,
                              glm::degrees(std::atan2(aim.y, aim.x)),
                              glm::degrees(std::atan2(aim.z, std::hypot(aim.x, aim.y))), glm::degrees(a.look.yaw),
                              glm::degrees(a.look.pitch));
            }
        emitter_actors.clear();
        for (std::size_t i = 0; i < draws.size(); ++i)
            if (draws[i].mesh && !draws[i].mesh->emitters.empty())
                emitter_actors.push_back({static_cast<std::uint32_t>(i + 1), draws[i].mesh,
                                          render::actor_standing(draws[i]), draws[i].alpha});
        auto emitter_bone = [&](std::uint32_t id, int bone, glm::mat4& w) {
            return id >= 1 && id <= draws.size() && render::actor_bone_world(draws[id - 1], bone, w);
        };
        actor_emitters.prepare();
        actor_emitters.update(dt, emitter_actors, emitter_bone, camera.position,
                              [&](std::uint32_t id, std::string_view code, float& time) {
            return id >= 1 && id <= draws.size() && render::actor_playing(draws[id - 1], code, time);
        });
        if (opts.breath) {
            breathers.clear();
            for (std::size_t i = 0; i < draws.size(); ++i)
                breathers.push_back({static_cast<std::uint32_t>(i + 1), draws[i].position,
                                     glm::distance(draws[i].position, camera.position)});
            for (const auto& breath : breathing.step(dt, true, breathers))
                actor_emitters.start_breath(breath.id, breath.strength);
            actor_emitters.prune_effects([](std::uint32_t) { return true; }); // the ended ones
        }
        actor_emitters.simulate_async(dt, emitter_bone);
        glow_actors.clear();
        for (std::size_t i = 0; i < draws.size(); ++i)
            if (draws[i].mesh && !draws[i].mesh->glows.empty())
                glow_actors.push_back({static_cast<std::uint32_t>(i + 1), draws[i].mesh});
        actor_glows.set_view(camera.view());
        actor_glows.update(dt, glow_actors, emitter_bone);
        actor_glows.request_textures();
        actor_glows.prepare();
        if (opts.spell_effect > 0) {
            if (t >= next_effect) {
                next_effect = t + 3.0;
                for (std::size_t i = 0; i < draws.size(); ++i) {
                    game::StageActor actor;
                    actor.id = static_cast<std::uint32_t>(i + 1);
                    actor.position = draws[i].position;
                    actor.level = 100;
                    actor.height = opts.size;
                    actor.points = spell_points.of(*draws[i].model).mask;
                    if (auto chest = point_world(i, 1)) actor.chest = glm::vec3((*chest)[3]);
                    actor.particle_scale = heights_data.pes_factor(draws[i].model->code);
                    if (opts.spell_stage == 0 || opts.spell_stage == 2) {
                        // An extension's effects: the model is both the caster and the struck spawn.
                        game::SpellStageRequest request;
                        request.spell = static_cast<std::uint32_t>(std::max(opts.spell_id, 0));
                        request.effect = static_cast<std::uint32_t>(opts.spell_effect);
                        request.stage = opts.spell_stage == 2 ? game::EffectStage::Impact : game::EffectStage::Cast;
                        bool replaces = false;
                        std::vector<game::StageEffect> runs;
                        if (game::start_extra_spell_effect(request, runs, replaces)) {
                            for (game::StageEffect& r : runs)
                                if (r.run)
                                    extra_effects.push_back(
                                        {std::move(r.run), i, 0xffe00000u + (extra_serial++ % 4096) * 16});
                            if (replaces) continue;
                        }
                    }
                    for (const auto& r : game::spawn_stage_emitters(effects[static_cast<std::size_t>(opts.spell_effect)],
                                                                    opts.spell_stage, 1, &actor, &actor, actor.position,
                                                                    2500, {}, true))
                        particles.create(r);
                }
            }
            particles.update(dt, [&](std::uint32_t id, std::int32_t point) -> std::optional<game::EmitterAttachment> {
                if (id == 0 || id > draws.size()) return std::nullopt;
                const auto& draw = draws[id - 1];
                game::EmitterAttachment a;
                a.particle_scale = heights_data.pes_factor(draw.model->code);
                a.actor_axes = glm::mat3(render::actor_draw_matrix(draw));
                if (auto m = point_world(id - 1, point)) {
                    a.position = glm::vec3((*m)[3]);
                    a.axes = glm::mat3(*m);
                } else if (point >= 0) a.position = draw.position;
                return a;
            });
            for (std::size_t e = 0; e < extra_effects.size();) {
                auto& x = extra_effects[e];
                x.run->set_view(camera.view());
                game::EffectPoints points{};
                for (std::size_t p = 0; p < points.size(); ++p)
                    if (auto m = point_world(x.model, static_cast<int>(p))) points[p] = glm::vec3((*m)[3]);
                x.run->set_points(points);
                if (!x.run->update(dt, feet(x.model))) {
                    game::EffectStills::stop(particles, x.key, 0, x.layers);
                    extra_effects.erase(extra_effects.begin() + static_cast<std::ptrdiff_t>(e));
                    continue;
                }
                extra_layers.clear();
                x.run->layers(extra_layers);
                x.layers = extra_stills.show(particles, x.key, extra_layers, x.layers, 16);
                ++e;
            }
        }

        const auto* spell = opts.spell_effect > 0 ? &particles : nullptr;
        int width = 0, height = 0;
        const bool requested = capture.requested();
        if (!renderer->begin(spell, requested, width, height)) {
            if (requested) throw std::runtime_error("No drawable surface for the model capture");
            continue;
        }
        const bool report = frame == 1 || (opts.frames && frame == opts.frames - 1);
        ModelFrame data{camera, view, draws, t, spell};
        data.report = report;
        bool presented;
        if (opts.modern) {
            // The models and the zone in the modern lighting, with the sun's shadows.
            std::vector<game::LightSource> effect_lights;
            auto add_actor_lights = [&](const game::ParticleSystem& sim, bool cloud) {
                auto lights = game::particle_lights(sim, [&](const std::string& texture) {
                    return renderer->texture_color(texture, cloud);
                }, 4, camera.position);
                effect_lights.insert(effect_lights.end(), lights.begin(), lights.end());
            };
            add_actor_lights(actor_emitters.simulation(), false);
            add_actor_lights(actor_emitters.cloud_simulation(), true);
            auto lighting = render::make_scene_lighting(game::SceneLight{}, effect_lights, effect_lights.size(),
                                                        render::LightingMode::Modern, sky);
            lighting.params.w = 0.04f;
            lighting.to_light.w = static_cast<float>(opts.armor_min_brightness) / 100.0f; // --armor-min-brightness
            lighting.probe = probe;
            const auto shadow_size = renderer->shadow_size();
            if (shadow_size && sky.light != glm::vec3(0.0f))
                render::set_shadows(lighting,
                                    render::fit_shadow_cascades(camera.shadow_camera(width, height), sky.to_light,
                                                                std::min(render::kShadowDistance, view.far_plane),
                                                                render::kShadowCasterReach, shadow_size),
                                    shadow_size, camera.position, camera.forward());
            render::set_haze(lighting, camera.position, std::min(view.fog_end, view.far_plane), view.fog_color);
            world_detail.update(lighting, ambient, camera.position, opts.scene.quality, true, dt);
            data.lighting = &lighting;
            data.sky = &sky;
            presented = renderer->draw(data, std::move(capture));
        } else {
            presented = renderer->draw(data, std::move(capture));
        }
        if (!presented && requested) throw std::runtime_error("The model capture was not presented");
        // The offline recorder can produce frames faster than PNG compression. Bound its queued pixels.
        if (!opts.record.empty()) core::file_writer().flush();
    }
    return 0;
}

} // namespace hailstone::app
