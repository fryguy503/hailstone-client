#include <algorithm>
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "app/drawn_actors.h"
#include "app/frame_bench.h"
#include "app/frame_pace.h"
#include "app/light_tweaks.h"
#include "app/terrain_cache.h"
#include "app/viewer_crowd.h"
#include "app/viewer_weather.h"
#include "app/spell_bolts.h"
#include "app/ui_demo.h"
#include "app/zone_particles.h"
#include "render/ambient_probe.h"
#include "render/lamp_shadow_plan.h"
#include "render/portable_effects.h"
#include "app/spell_particles.h"
#include "render/portable_flora.h"
#include "render/portable_fx.h"
#include "render/portable_horizon.h"
#include "game/spells.h"
#include "assets/ground_refine.h"
#include "assets/mesh_tangents.h"
#include "assets/sky.h"
#include "assets/texture_overrides.h"
#include "assets/zone_flora.h"
#include "assets/zone.h"
#include "audio/audio_system.h"
#include "core/ascii_case.h"
#include "core/atomic_file.h"
#include "core/path_utf8.h"
#include "core/config.h"
#include "core/extensions.h"
#include "core/frame_sections.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/worker_pool.h"
#include "game/scene_fog.h"
#include "game/light_list.h"
#include "game/option_commands.h"
#include "game/scene_light.h"
#include "render/ambient_probe.h"
#include "render/lamp_shadow_plan.h"
#include "render/cover_map.h"
#include "render/daylight_fill.h"
#include "render/readback.h"
#include "render/scene_lighting.h"
#include "render/ambient_probe.h"
#include "render/lamp_shadow_plan.h"
#include "game/view_distance.h"
#include "core/old_ui_settings.h"
#include "app/window_icon.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "game/sky_clock.h"
#include "render/camera.h"
#include "core/file_writer.h"
#include "core/worker_pool.h"
#include "core/png_write.h"
#include "render/portable_zone.h"
#include "render/zone_build.h"
#include "render/portable_actors.h"
#include "render/portable_sky.h"
#include "render/portable_weather.h"
#include "render/renderer.h"
#include "render/renderer_choice.h"
#include "render/atmosphere.h"
#include "render/horizon.h"
#include "game/collision.h"
#include "game/zone_names.h"
#include "game/sky_colours.h"
#include "game/particles.h"
#include "assets/spell_effects.h"
#include "core/ini_file.h"
#include "ui/imgui_layer.h"
#include "ui/item_windows.h"
#include "ui/ui_textures.h"
#include "app/zone_viewer_internal.h"

namespace hailstone::app::viewer {

// mouse/keys are false while the UI has the mouse or keyboard focus.
void update_camera(hailstone::render::FlyCamera& cam, hailstone::platform::Window& window, float dt, bool mouse,
                   bool keys) {
    using hailstone::platform::Key;
    const auto& in = window.input();
    bool look = mouse && in.right_button;
    window.set_mouse_captured(look);
    if (look) cam.rotate(-in.mouse_dx * 0.0025f, -in.mouse_dy * 0.0025f);
    if (!keys) return;

    float speed = in.is_down(Key::LeftShift) ? 400.0f : 100.0f; // EQ units per second
    glm::vec3 move(0.0f);
    if (in.is_down(Key::W)) move += cam.forward();
    if (in.is_down(Key::S)) move -= cam.forward();
    if (in.is_down(Key::D)) move += cam.right();
    if (in.is_down(Key::A)) move -= cam.right();
    if (in.is_down(Key::Space)) move.z += 1.0f;
    if (in.is_down(Key::LeftCtrl)) move.z -= 1.0f;
    if (glm::dot(move, move) > 0.0f) cam.position += glm::normalize(move) * speed * dt;
}

// Use the client's carried-light order and default stacking for every viewer.
hailstone::render::SceneLighting viewer_lighting(const hailstone::assets::Zone& zone, const CrowdScene* crowd,
                                                const hailstone::game::SceneLight& scene, const glm::vec3& eye,
                                                const std::vector<hailstone::game::LightSource>& glows,
                                                const hailstone::render::Daylight& sky, std::size_t budget) {
    using namespace hailstone;
    auto lights = game::select_lights(zone.lights, glows, eye, render::kLampLightDistance, budget);
    const auto held = crowd && !crowd->carried.empty()
        ? app::put_carried_first(lights, crowd->carried, glows.size(), eye, render::kLampLightDistance, budget) : 0;
    const float stacking = static_cast<float>(app::LightTweaks{}.carried_light_stacking) / 100.0f;
    return render::make_scene_lighting(scene, lights, held + glows.size(), render::LightingMode::Modern,
                                       sky, held, stacking);
}

void position_camera(hailstone::render::FlyCamera& camera, const hailstone::assets::Zone& zone, const Options& opts) {
    using namespace hailstone;
    camera.position = opts.position.value_or((zone.bounds_min + zone.bounds_max) * 0.5f);
    if (opts.stand && opts.position) {
        // As a player stands there: eye height over the floor (the comparison surveys).
        const auto collision = game::CollisionMesh::build(zone);
        // A ceiling's underside can be the highest collision plane below the survey point.
        if (auto floor = collision.ground_below(camera.position)) camera.position.z = *floor + 6.0f;
        else log::warn("--stand: no floor under ({:.0f} {:.0f})", camera.position.x, camera.position.y);
    }
}

// The same zone, camera, materials, characters and UI drive all modules.
bool viewer_sky(const Options& opts, const hailstone::assets::Zone* zone) {
    return opts.sky > 0 && !(zone && zone->native_world && zone->look && zone->look->sky == 0);
}

hailstone::game::ZoneFogInput viewer_fog_input(const Options& opts, const hailstone::assets::Zone* zone) {
    using namespace hailstone;
    game::ZoneFogInput viewer_fog = opts.zone_fog.value_or(game::ZoneFogInput{});
    if (!opts.zone_fog && zone && zone->native_world && zone->look) {
        viewer_fog.fog_color = zone->look->fog_color;
        viewer_fog.fog_minclip = viewer_fog.minclip = zone->look->fog_near;
        viewer_fog.fog_maxclip = viewer_fog.maxclip = zone->look->fog_far;
        viewer_fog.fog_density = zone->look->fog_density;
    }
    if (opts.fog) {
        viewer_fog.fog_minclip = opts.fog->x;
        viewer_fog.fog_maxclip = opts.fog->y;
    }
    viewer_fog.time_type = static_cast<std::uint8_t>(opts.time_type >= 0 ? opts.time_type : (viewer_sky(opts, zone) ? 1 : 0));
    return viewer_fog;
}

hailstone::game::SkyClock viewer_clock(const Options& opts) {
    hailstone::game::SkyClock sky_clock;
    float h = opts.time_hour <= 0.0f ? opts.time_hour + 24.0f : opts.time_hour;
    int hour = static_cast<int>(h);
    sky_clock.set(hour, static_cast<int>((h - static_cast<float>(hour)) * 60.0f), 0.0);
    return sky_clock;
}

hailstone::game::SceneFogFrame viewer_environment(hailstone::game::SceneFog& scene_fog, float sky_hour,
        const Options& opts, const std::unique_ptr<hailstone::assets::Zone>& zone,
        const hailstone::render::FlyCamera& camera, std::uint8_t& camera_region) {
    using namespace hailstone;
    game::SceneFogInput in;
    float h = std::fmod(sky_hour, 24.0f);
    if (h < 0.0f) h += 24.0f;
    int hour = static_cast<int>(std::floor(h));
    in.minute = std::clamp(static_cast<int>((h - static_cast<float>(hour)) * 60.0f), 0, 59);
    in.hour = hour < 1 ? hour + 24 : hour;
    // The region type at the camera (outside the world the last one stays).
    if (zone && !zone->regions.empty() && zone->regions.in_world(camera.position))
        camera_region = static_cast<std::uint8_t>(zone->regions.lookup(camera.position).flags & 0xff);
    in.camera_region = camera_region;
    in.clip_plane = opts.clip_plane; // no player actor: light level 1
    in.infravision_innate = opts.vision == 1;
    in.ultravision_innate = opts.vision == 2;
    return scene_fog.frame(in);
}

hailstone::game::SceneLight viewer_light(const hailstone::game::ZoneFogInput& viewer_fog, float sky_hour,
        const hailstone::assets::Zone& zone, const hailstone::game::SceneFogFrame& fog_frame) {
    using namespace hailstone;
    game::SceneLightInput light;
    light.time_type = viewer_fog.time_type;
    light.hour = sky_hour;
    light.global_ambient = zone.global_ambient;
    light.player_light = fog_frame.light_level;
    light.ambient_colour = fog_frame.ambient;
    light.special_colour = fog_frame.special_ambient;
    light.vision_lift = fog_frame.vision_lift;
    return game::compute_scene_light(light);
}

void log_zone_loaded(const hailstone::assets::Zone& zone, std::chrono::steady_clock::duration time) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(time);
    hailstone::log::info("loaded {}: {} terrain meshes, {} objects, {} placements, {} lights in {} ms; bounds {:.0f} {:.0f} "
                         "{:.0f} to {:.0f} {:.0f} {:.0f}",
                         zone.name, zone.terrain.size(), zone.objects.size(), zone.placements.size(),
                         zone.lights.size(), ms.count(), zone.bounds_min.x, zone.bounds_min.y, zone.bounds_min.z,
                         zone.bounds_max.x, zone.bounds_max.y, zone.bounds_max.z);
}

int run_portable_viewer(const Options& opts, hailstone::render::RendererChoice& choice,
                        std::unique_ptr<hailstone::assets::Zone>& zone, hailstone::platform::WindowDesc desc) {
    using namespace hailstone;
    using Clock = std::chrono::steady_clock;
    platform::Window window(choice.window(desc));
    app::apply_window_icon(window);
    auto renderer = choice.start(window, !opts.no_vsync, opts.validation);
    renderer->set_msaa(opts.scene.msaa);
    // The client's worker threads, which skin the characters: a crowd costs here what it costs in play.
    struct Workers {
        core::WorkerPool pool{core::default_worker_count()};
        Workers() { core::set_workers(&pool); }
        ~Workers() { core::set_workers(nullptr); }
    } workers;
    const auto viewer_fog = viewer_fog_input(opts, zone.get());
    const bool show_sky = viewer_sky(opts, zone.get());
    game::SceneFog scene_fog;
    scene_fog.set_zone(viewer_fog, show_sky);
    std::uint8_t camera_region = 0;
    auto sky_clock = viewer_clock(opts);
    auto scene_options = opts.scene;
    const auto tt = viewer_fog.time_type;
    const bool outdoor = tt == 1 || tt == 2 || tt == 5;
    render::HazeBlend haze_blend;
    render::AmbientProbe ambient;
    render::ProbeBlend ambient_blend;
    render::WorldDetail world_detail;
    render::PortableEffects effects;
    render::PointShadows point_shadows;
    render::LampShadowPlan lamps;
    std::optional<GameDir> fx_game;
    std::unique_ptr<app::ZoneParticles> zone_particles;
    std::unique_ptr<app::SpellParticles> spells;
    std::unique_ptr<render::PortableFlora> foliage;
    std::unique_ptr<render::PortableFx> flames;
    std::unique_ptr<app::SpellBolts> bolts;
    std::unique_ptr<render::PortableHorizon> horizon;
    auto fire_list = opts.fires;
    std::unique_ptr<render::PortableZone> scene;
    std::unique_ptr<render::PortableSky> sky;
    render::FlyCamera camera;
    if (zone) {
        fx_game.emplace(open_game_dir(opts.game_dir, opts.classic_dir));
        const std::filesystem::path shaders;
        zone_particles = std::make_unique<app::ZoneParticles>(*renderer, *fx_game, shaders, *zone);
        if (opts.spell_effect > 0) spells = std::make_unique<app::SpellParticles>(*renderer, *fx_game, shaders);
        const auto fires = assets::merge_fires(assets::placement_fires(*zone), zone_particles->fires());
        assets::add_fire_lights(*zone, fires);
        if (opts.modern && !opts.no_fire) {
            for (const auto& fire : fires) render::add_fire_sources(fire, fire_list);
            flames = std::make_unique<render::PortableFx>(*renderer);
        }
        if (opts.modern && opts.spell_bolt > 0) {
            bolts = std::make_unique<app::SpellBolts>(*renderer, shaders);
            if (!bolts->set_viewer_spell(*fx_game, opts.spell_bolt))
                log::warn("spell {} has no bolt or comet", opts.spell_bolt);
        }
        // A module that draws the zone (rhi::kDrawsZone) is given the Vulkan renderer's build of it, as in the client.
        auto options = render::zone_render_options(*fx_game);
        options.classic_ground = opts.classic_ground;
        options.classic_canopy = opts.classic_canopy;
        options.classic_detail = opts.classic_detail;
        options.classic_relief = opts.classic_relief;
        options.terrain_cache = app::terrain_cache_path("viewer", opts.zone);
        options.land_trees = !opts.no_land_trees;
        std::shared_ptr<const render::HorizonBuild> land; // the module's, for the lawn on it
        options.land_ready = [&](const std::shared_ptr<const render::HorizonBuild>& built) { land = built; };
        scene = std::make_unique<render::PortableZone>(*renderer, *zone, &options);
        if (opts.modern && scene_options.quality.world_light) ambient = render::AmbientProbe(*zone);
        if (opts.modern && !opts.no_grass) {
            assets::add_zone_flora(*fx_game, *zone, platform::flora_dir(), outdoor, land ? &land->lawn : nullptr);
            if (!zone->flora.empty()) {
                foliage = std::make_unique<render::PortableFlora>(*renderer, *zone);
                foliage->set_reach(opts.flora_distance);
                foliage->set_far_end(foliage->reach());
                foliage->set_density(opts.grass_density / 100.0f);
            }
        }
        assets::release_drawn_ground(*zone); // the scene and the flora have read it
        if (opts.modern && outdoor && !opts.no_horizon && !scene->draws_itself())
            horizon = std::make_unique<render::PortableHorizon>(*renderer, *zone, !opts.no_land_trees);
        if (show_sky) {
            auto sky_game = open_game_dir(opts.game_dir, opts.classic_dir);
            const auto* source = zone->native_world ? nullptr : &sky_game;
            if (auto layers = assets::load_zone_sky(source, opts.sky)) {
                sky = std::make_unique<render::PortableSky>(*renderer, *layers, source, opts.zone);
                sky->set_time_scale(opts.sky_timescale);
            } else {
                log::warn("sky {} not found in sky.s3d", opts.sky);
            }
        }
        position_camera(camera, *zone, opts);
        if (opts.yaw_deg) camera.yaw = glm::radians(*opts.yaw_deg);
        if (opts.pitch_deg) camera.pitch = glm::radians(*opts.pitch_deg);
        if (opts.fov_deg) camera.fov_units = viewer_fov_units(*opts.fov_deg);
    }
    struct DrawCrowd : CrowdScene { std::unique_ptr<render::PortableActors> actors; };
    std::unique_ptr<DrawCrowd> crowd;
    if (zone && opts.crowd > 0) crowd = make_crowd<DrawCrowd>(opts, *zone, camera, [&](auto library) {
        return std::make_unique<render::PortableActors>(*renderer, library);
    });
    app::ViewerWeather weather;
    std::unique_ptr<render::PortableWeather> weather_renderer;
    if (zone && opts.weather) {
        auto weather_game = open_game_dir(opts.game_dir, opts.classic_dir);
        weather_renderer = std::make_unique<render::PortableWeather>(*renderer);
        weather.load(*weather_renderer, weather_game, *zone, camera, *opts.weather, opts.weather_age,
                     opts.weather_stopped, opts.time_hour, opts.modern);
    }

    std::unique_ptr<ui::ImGuiLayer> layer;
    std::unique_ptr<GameDir> game;
    std::unique_ptr<ui::ItemIconCache> icons;
    std::unique_ptr<ui::UiTextures> textures;
    std::unique_ptr<app::UiDemo> demo;
    if (opts.ui_demo) {
        ui::ImGuiLayerDesc ui_desc;
        ui_desc.scale_override = opts.ui_scale;
        layer = std::make_unique<ui::ImGuiLayer>(window, *renderer, ui_desc);
        demo = std::make_unique<app::UiDemo>(*opts.ui_demo);
        if (!opts.game_dir.empty()) {
            game = std::make_unique<GameDir>(open_game_dir(opts.game_dir, opts.classic_dir));
            icons = std::make_unique<ui::ItemIconCache>(*renderer, *game);
            demo->set_item_icons(icons.get());
            if (demo->uses_modern_textures()) {
                textures = std::make_unique<ui::UiTextures>(*renderer, *game);
                demo->set_modern_textures(textures.get());
            }
        }
    }
    auto start = Clock::now(), previous = start;
    std::vector<render::rhi::Draw> draws;
    std::vector<std::uint8_t> pixels;
    int frame = 0;
    const int limit = opts.frames;
    const int timed_from = limit / 4;
    auto timed_start = start;
    app::FrameBench bench(opts.bench_frames, opts.bench_settle < 0.0 ? 2.0 : opts.bench_settle);
    app::PresentInterval bench_present;
    app::BenchSections bench_sections; // --bench: the timed frames' main-thread frame sections
    std::vector<core::frame_sections::Entry> section_entries;
    Clock::time_point presented{};
    while (window.poll_events() && (!limit || frame < limit)) {
        const auto now = Clock::now();
        const bool waiting = crowd && crowd->dressing;
        if (waiting) start = now;
        if (!waiting && frame == timed_from) timed_start = now;
        const std::size_t timed_before = bench.times().size();
        const bool bench_done = bench.add(frame > 0, std::chrono::duration<double>(now - start).count(),
                                          bench_present.update(static_cast<std::uint64_t>(frame), presented));
        if (opts.bench_frames > 0) {
            core::frame_sections::take_into(section_entries);
            if (bench.times().size() > timed_before) bench_sections.add(section_entries);
        }
        if (bench_done) {
            log::info("{}", app::bench_line(opts.zone, app::bench_stats(bench.times()), {}));
            for (const auto& line : bench_sections.lines()) log::info("{}", line);
            break;
        }
        if (window.input().was_pressed(platform::Key::Escape) && (!layer || !layer->wants_keyboard())) break;
        const float dt = waiting ? 0.0f : opts.frame_dt > 0.0f ? opts.frame_dt :
                         std::min(0.1f, std::chrono::duration<float>(now - previous).count());
        previous = now;
        const double seconds = opts.frame_dt > 0.0f ? frame * static_cast<double>(opts.frame_dt) :
                               std::chrono::duration<double>(now - start).count();
        if (!limit && !opts.bench_frames)
            update_camera(camera, window, dt, !layer || !layer->wants_mouse(), !layer || !layer->wants_keyboard());
        if (frame >= opts.hold) {
            camera.position += opts.fly * dt;
            camera.yaw += glm::radians(opts.pan) * dt;
        }
        std::uint32_t width = 0, height = 0;
        window.framebuffer_size(width, height);
        if (!width || !height) continue;
        draws.clear();
        const float sky_hour = sky_clock.hour(seconds);
        const auto fog_frame = viewer_environment(scene_fog, sky_hour, opts, zone, camera, camera_region);
        const auto background = fog_frame.view.fog_color;
        const float clear[4]{background.x, background.y, background.z, 1.0f};
        const render::rhi::Effects* passes = nullptr;
        const render::rhi::Flora* flora = nullptr;
        const render::rhi::Actors* actors = nullptr;
        const render::rhi::Zone* zone_runs = nullptr;
        const bool lamp_shadows = opts.modern && scene && scene->draws_itself() &&
                                  renderer->draws_lamp_shadows() && scene_options.light_shadows > 0;
        if (scene) {
            const auto scene_light = viewer_light(viewer_fog, sky_hour, *zone, fog_frame);
            scene->set_scene_light(scene_light);
            if (weather_renderer && !waiting) weather.update(seconds, dt, camera);
            const auto& look = weather.look();
            const auto w = static_cast<int>(width), h = static_cast<int>(height);
            const float phase = opts.moon_phase >= 0.0f ? opts.moon_phase : 0.5f;
            const float blood = std::max(opts.blood_moon, 0.0f);
            render::HazeTarget haze;
            float far_plane = fog_frame.view.far_plane;
            if (opts.modern) {
                const auto sun = render::daylight(sky_hour, true, phase, blood);
                haze = haze_blend.update(render::haze_target(fog_frame.view, opts.view_distance, fog_frame.sky,
                    outdoor, sky && fog_frame.sky, sun.to_sun, look.storm, look.snowing,
                    render::horizon_open_below(zone->name)), dt);
                far_plane = render::modern_view(fog_frame.view, opts.view_distance, haze.extend).view.far_plane;
            }
            const auto proj = render::scene_projection(camera, w, h, far_plane);
            const auto vp = proj * camera.view();
            if (sky && fog_frame.sky)
                sky->append(draws, proj, camera.view(), sky_hour, seconds, look.storm, opts.modern);
            const auto zone_at = draws.size(); // where the zone's opaque runs go when the module draws it
            // The zone's runs, where the module draws it (client_app_portable.cpp).
            const auto finish_zone = [&](const render::SceneLighting& lighting) {
                if (!scene->draws_itself()) return;
                render::PortableZoneScene frame_zone;
                frame_zone.lighting = &lighting;
                frame_zone.view_proj = vp;
                frame_zone.eye = camera.position;
                frame_zone.seconds = seconds;
                frame_zone.view = fog_frame.view;
                frame_zone.modern = opts.modern;
                frame_zone.opaque_at =
                    passes ? effects.composed_before(zone_at) : static_cast<std::uint32_t>(zone_at);
                frame_zone.translucent_at = passes ? effects.blended_begin() : frame_zone.opaque_at;
                if (passes) {
                    frame_zone.cascades = effects.shadow_views();
                    frame_zone.mirror = effects.mirror_view();
                    frame_zone.materials = scene_options.quality.materials;
                    frame_zone.atmosphere = scene_options.quality.atmosphere;
                    frame_zone.reflections = scene_options.quality.reflections;
                    frame_zone.cloud_shadows = frame_zone.atmosphere && !opts.no_clouds && sky && fog_frame.sky;
                }
                if (passes && lamp_shadows) {
                    frame_zone.lamp_cubes = lamps.cubes();
                    frame_zone.lamp_live = lamps.live();
                    frame_zone.lamp_shadows = lamps.entries();
                }
                frame_zone.hide_flames = flames != nullptr; // the fire renderer draws them
                frame_zone.depth_prepass = scene_options.depth_prepass;
                frame_zone.samples = std::max(scene_options.msaa, 1u);
                frame_zone.width = passes ? effects.scene_pixels(width) : width;
                frame_zone.height = passes ? effects.scene_pixels(height) : height;
                zone_runs = scene->finish(frame_zone);
            };
            scene->append(draws, vp, camera.position, static_cast<std::uint64_t>(seconds * 1000.0),
                          opts.modern ? render::ScenePass::Lit : render::ScenePass::Classic);
            const render::HorizonSkyline* skyline = nullptr;
            // The land the module draws with the zone, as the Vulkan viewer shows it.
            const int sky_index = sky ? sky->sky_index() : 1;
            const bool distant = opts.modern && outdoor && !opts.no_horizon &&
                                 (sky_index == 1 || sky_index == 2 || sky_index == 4);
            scene->set_distant(distant);
            if (foliage) foliage->set_distant(distant);
            const auto land = scene->horizon_build();
            if (land && outdoor && !opts.no_horizon && !assets::is_water_type(camera_region)) skyline = &land->skyline;
            if (horizon && !assets::is_water_type(camera_region)) {
                if (!waiting && frame + 1 == limit && !opts.screenshot.empty()) horizon->wait_idle();
                horizon->append(draws, vp, camera.position, haze.length, look.storm);
                skyline = horizon->skyline();
            }
            const auto instances = draws.size();
            if (foliage && !waiting && frame + 1 == limit && !opts.screenshot.empty())
                foliage->prewarm(vp, camera.position);
            if (crowd) {
                // Every character casts (no shadow clip), posed for the sun out of view with modern lighting.
                crowd->actors->set_shadow_reach(camera.position, 0.0f, opts.modern);
                if (lamp_shadows) crowd->actors->set_lamp_reach(point_shadows.caster_reach(zone->lights));
                crowd->actors->set_zone_lights(zone->lights);
                crowd->actors->append(vp, camera.position, crowd->world, 0, seconds);
                crowd->actors->draws(draws, opts.modern); // a module without rhi::Actors: skinned on the CPU
                if (waiting && crowd->actors->ready()) {
                    crowd->dressing = false;
                    log::info("Renderer crowd ready with {} instances", crowd->actors->instances());
                }
                if (waiting && std::chrono::duration<double>(now - crowd->dress_start).count() > kCrowdDressSeconds)
                    throw std::runtime_error("Timed out preparing renderer crowd");
            }
            zone_particles->update(dt, camera.position);
            zone_particles->append(draws, vp, camera.view(), opts.modern);
            if (flames) flames->append_fires(draws, vp, camera.position, fire_list, std::min(far_plane, 1500.0f));
            if (bolts) {
                bolts->update_viewer(camera.position, camera.forward(), seconds);
                bolts->append(draws, vp, camera.position);
            }
            if (spells) {
                spells->update_viewer(opts.spell_effect, camera.position + camera.forward() * 25.0f, seconds, dt);
                spells->append(draws, vp, camera.view(), opts.modern);
            }
            if (weather_renderer) {
                render::RainBodies bodies;
                if (crowd && crowd->actors && opts.modern)
                    collect_rain_bodies(crowd->world, PortableDrawnActors(*crowd->actors), camera.position, 0, bodies);
                weather_renderer->append(draws, vp, camera.position, camera.forward(),
                                         2.0f / (static_cast<float>(width) * proj[0][0]), weather.particles(), 1.0f,
                                         opts.modern ? render::kModernPrecipitation : render::kClassicPrecipitation,
                                         &bodies);
            }
            if (opts.modern) {
                auto day = render::daylight(sky_hour, outdoor, phase, blood);
                const auto fog = render::linear_color(background);
                auto grade = render::color_grade(day, outdoor, fog, look.storm);
                render::apply_storm(day, look.storm);
                std::vector<game::LightSource> dynamic;
                if (spells) dynamic = spells->lights(8, camera.position);
                if (bolts)
                    for (const auto& glow : bolts->lights(6, camera.position)) dynamic.push_back(glow);
                auto lighting = viewer_lighting(*zone, crowd.get(), scene_light, camera.position, dynamic, day, 13);
                if (opts.daylight_fill && outdoor && !assets::is_water_type(camera_region))
                    render::apply_daylight_fill(lighting, day.to_sun.z, look.storm);
                if (assets::is_water_type(camera_region))
                    render::set_underwater(lighting, camera.position, render::underwater_color(day));
                else
                    render::set_haze_linear(lighting, camera.position, haze.length,
                                            render::lightning_haze(haze.color, look.flash, look.storm));
                render::set_weather(lighting, look);
                if (scene_options.quality.world_light && scene_options.color_grade) {
                    lighting.probe = ambient_blend.update(ambient.sample(camera.position), dt);
                    world_detail.update(lighting, ambient, camera.position, scene_options.quality, outdoor, dt);
                    const auto mood = world_detail.grade(glm::vec4(grade.tint, grade.saturation), fog);
                    grade = {glm::vec3(mood), mood.w};
                }
                const auto lamp_sky = day;
                render::PortableSkyFrame atmosphere;
                if (sky && fog_frame.sky && !render::horizon_open_below(zone->name)) {
                    atmosphere = {sky->sky_index(), !opts.no_clouds, sky_hour, std::max(opts.aurora, 0.0f),
                                  look.flash, far_plane, haze.length, skyline};
                    // A visible sky uses open-air light even from a sheltered camera.
                    day = render::daylight(sky_hour, true, phase, blood);
                    render::apply_storm(day, look.storm);
                }
                atmosphere.far_plane = far_plane;
                atmosphere.shafts = fog_frame.sky;
                atmosphere.edge_fog = outdoor && !opts.no_zone_fog && !assets::is_water_type(camera_region);
                effects.set_land(land);
                passes = effects.compose(draws, *scene, instances, camera, proj, w, h, seconds, scene_options,
                                         lighting, grade, day, look.storm, atmosphere,
                                         crowd != nullptr || scene->draws_itself());
                // The flora's and the characters' lighting as the client's (client_app_portable.cpp).
                lighting.wind = render::wind_at(seconds, look.storm);
                // The scene's pixels at the render scale (PortableEffects::scene_pixels), not the window's.
                render::set_screen(lighting, camera.near_plane, far_plane,
                                   effects.scene_pixels(static_cast<std::uint32_t>(w)),
                                   effects.scene_pixels(static_cast<std::uint32_t>(h)), seconds);
                effects.atlas_shadows(lighting);
                // Plan the same cached and live cubes as the client. Without them a benchmark silently
                // skips the lamps' casters and shows light through walls even with --light-shadows on.
                if (passes && lamp_shadows) {
                    if (const auto read = renderer->take_lamp_read())
                        lamps.read_back(point_shadows, read->tag, read->size, read->texels);
                    const auto movers = [&](const glm::vec3& light, float radius, std::span<const float> occluder) {
                        return crowd && crowd->actors->in_lamp_reach(light, radius, occluder);
                    };
                    render::DynamicShadowLights moving;
                    moving.spells = std::move(dynamic);
                    lamps.plan(point_shadows, scene_options.light_shadows,
                               std::clamp(scene_options.light_shadow_size, 128u, 1024u), renderer->shadow_epoch(),
                               zone->lights, camera.position, dt, lamp_sky, static_cast<std::uint64_t>(seconds * 1000.0),
                               lighting, movers, moving, &vp);
                    effects.set_lamp_map(lamps.size(), lamps.map_cubes(), lamps.copies());
                    if (const auto& ask = lamps.read_ask()) renderer->ask_lamp_read(ask->cube, ask->tag);
                }
                finish_zone(lighting);
                if (lamp_shadows && zone_runs) lamps.built(point_shadows, scene->lamp_cutouts(), scene->lamp_moving());
                if (foliage) {
                    // The flora as the client draws it (render/portable_flora.h), after every solid draw.
                    flora = foliage->build(vp, camera.position, seconds, lighting, true,
                                           scene_options.quality.materials);
                    foliage->set_draw_at(effects.blended_begin());
                }
                if (crowd) {
                    render::ActorScene actor_scene;
                    actor_scene.lighting = &lighting;
                    actor_scene.view = fog_frame.view;
                    actor_scene.opaque_at = effects.composed_before(instances);
                    actor_scene.translucent_at = effects.blended_begin();
                    actor_scene.cascades = effects.shadow_views();
                    actor_scene.mirror = effects.mirror_view();
                    actor_scene.lamps = scene_options.actor_lamps;
                    if (passes && lamp_shadows) {
                        actor_scene.lamp_shadows = lamps.entries();
                        actor_scene.lamp_shadowed = lamps.shadowed();
                        actor_scene.lamp_live = lamps.live();
                    }
                    actor_scene.materials = scene_options.quality.materials;
                    actors = crowd->actors->finish(actor_scene);
                }
            } else if (crowd || scene->draws_itself()) {
                // The classic lighting: the scene's one light (as the client's classic flora and characters).
                const auto classic = render::make_scene_lighting(scene_light, {}, 0, render::LightingMode::Classic,
                                                                 render::daylight(sky_hour, outdoor, phase, blood));
                finish_zone(classic);
                render::ActorScene actor_scene;
                actor_scene.lighting = &classic;
                actor_scene.view = fog_frame.view;
                actor_scene.opaque_at = static_cast<std::uint32_t>(instances);
                actor_scene.translucent_at = actor_scene.opaque_at;
                if (crowd) actors = crowd->actors->finish(actor_scene);
            }
        }
        if (layer) {
            if (textures) textures->collect();
            layer->new_frame();
            demo->draw({dt, opts.zone, camera.position.x, camera.position.y, camera.position.z,
                        glm::degrees(camera.yaw), &window.input()});
            if (demo->quit_requested()) break;
            layer->render(draws);
        }
        const bool capture = !waiting && frame + 1 == limit && !opts.screenshot.empty();
        if (capture) pixels.resize(std::size_t(width) * height * 4);
        if (!renderer->present(width, height, draws, clear, pixels, passes, nullptr, flora, actors,
                               zone_runs) ||
            waiting)
            continue;
        presented = Clock::now();
        ++frame;
        if (capture) {
            // The last frame is complete. Save through the file worker and report errors to the caller.
            // Classic see-through surfaces lower the window's alpha; the PNG is opaque, as the model viewer's.
            const auto bytes = std::as_bytes(std::span(pixels));
            std::vector<std::byte> rgba(bytes.begin(), bytes.end());
            render::prepare_readback(rgba, {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)},
                                     false, 0);
            const auto path = std::filesystem::path(std::u8string(opts.screenshot.begin(), opts.screenshot.end()));
            if (!core::file_writer().run([&] {
                    return write_png_rgba(path, rgba, width, height);
                }).get()) throw std::runtime_error("Could not save renderer screenshot");
            log::info("screenshot saved to {}", opts.screenshot);
        }
    }
    if (limit && frame > timed_from && presented > timed_start) {
        const double ms = std::chrono::duration<double, std::milli>(presented - timed_start).count();
        log::info("frame time: {:.3f} ms mean over frames {}..{} ({:.0f} fps); the last submitted {} draws to {}",
                  ms / (frame - timed_from), timed_from, frame - 1, 1000.0 * (frame - timed_from) / ms,
                  draws.size(), renderer->name());
    }
    return 0;
}

namespace {

// --tour's stops, or none without --tour. Throws for options it cannot go with and for a file it cannot read.
std::vector<app::TourStop> read_tour(const Options& o) {
    if (o.tour.empty()) return {};
    if (o.zone.empty() || !(o.frame_dt > 0.0f)) throw std::runtime_error("--tour needs --zone and --frame-dt.");
    if (o.frames || o.bench_frames || !o.screenshot.empty() || o.screenshot_generated || o.crowd || o.plate_test ||
        o.ui_demo || o.weather || o.spell_effect > 0 || o.spell_bolt > 0)
        throw std::runtime_error("--tour does not go with --frames, --screenshot, --bench, --crowd, --weather, "
                                 "--spell-effect, --spell-bolt, --plate-test or --ui-demo.");
    const auto text = read_text_file(o.tour);
    if (!text) throw std::runtime_error("--tour: cannot read " + o.tour);
    auto tour = app::parse_view_tour(*text);
    if (!tour.error.empty()) throw std::runtime_error("--tour " + o.tour + ", " + tour.error);
    return std::move(tour.stops);
}

} // namespace

int run_zone(Options& opts, render::RendererChoice& choice) {
    const std::vector<app::TourStop> tour = read_tour(opts); // before the zone's load: a bad file fails at once
    if (!tour.empty() && choice.portable()) throw std::runtime_error("--tour needs the Vulkan renderer.");
    // --worker-threads: the client's pool (ClientApp::run). Made first, so it outlives the renderers.
    core::WorkerPool workers(opts.worker_threads < 0 ? core::default_worker_count()
                                                     : static_cast<unsigned>(opts.worker_threads));
    if (workers.workers() > 0) core::set_workers(&workers);
    std::unique_ptr<assets::Zone> zone;
    if (!opts.zone.empty() && opts.game_dir.empty()) throw std::runtime_error("--zone needs --game-dir or EQ_GAME_DIR");
    if (!opts.zone.empty() && choice.portable()) { // run_scene_viewer loads its own (app/zone_prepare.h)
        GameDir game = open_game_dir(opts.game_dir, opts.classic_dir);
        auto t0 = std::chrono::steady_clock::now();
        zone = std::make_unique<assets::Zone>(assets::load_zone(game, opts.zone));
        if (!opts.no_smooth_ground) {
            const auto r = assets::refine_ground(
                *zone, {.wall_bevels = opts.wall_bevels, .round_trunks = opts.round_trunks});
            if (opts.wall_bevels) log::info("wall bevels: {} edges", r.beveled_edges);
            log::info("smoothed ground: {} triangles drawn as {}, {} curved edges, at most {:.2f} units off",
                      r.ground_triangles, r.triangles, r.curved_edges, r.max_offset);
        }
        log_zone_loaded(*zone, std::chrono::steady_clock::now() - t0);
    }

    platform::WindowDesc window_desc;
    if (opts.window_size_given) { // the UI demo, or a zone viewer run measured at a size (--bench, --gpu-timing)
        window_desc.width = opts.window_width;
        window_desc.height = opts.window_height;
    }
    if (!opts.tonemap_given) opts.scene.tonemap = render::automatic_tonemap(lighting_mode(opts));
    opts.scene.modern_lighting = opts.modern;
    if (choice.portable()) return run_portable_viewer(opts, choice, zone, window_desc);
    return run_scene_viewer(choice.scene(), opts, zone, choice.window(window_desc), tour);
}

} // namespace hailstone::app::viewer
