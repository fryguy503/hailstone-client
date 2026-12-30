#include "render/ground_shade.h"
#include "render/scene_services.h"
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
#include <thread>
#include <vector>

#include "app/frame_bench.h"
#include "app/frame_pace.h"
#include "app/light_tweaks.h"
#include "app/terrain_cache.h"
#include "app/viewer_crowd.h"
#include "app/viewer_weather.h"
#include "app/ui_demo.h"
#include "app/zone_particles.h"
#include "app/zone_ahead.h"
#include "app/zone_prepare.h"
#include "app/spell_bolts.h"
#include "game/spells.h"
#include "assets/ground_refine.h"
#include "assets/mesh_tangents.h"
#include "assets/sky.h"
#include "assets/texture_overrides.h"
#include "assets/zone_flora.h"
#include "assets/zone.h"
#include "audio/audio_system.h"
#include "core/ascii_case.h"
#include "core/path_utf8.h"
#include "core/config.h"
#include "core/extensions.h"
#include "core/frame_sections.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/profile.h"
#include "game/scene_fog.h"
#include "game/light_list.h"
#include "game/option_commands.h"
#include "game/scene_light.h"
#include "render/actor_renderer.h"
#include "render/ambient_probe.h"
#include "render/cover_map.h"
#include "render/daylight_fill.h"
#include "render/fire_renderer.h"
#include "render/spell_fx_renderer.h"
#include "render/point_shadow_pass.h"
#include "render/sun_shadow_pass.h"
#include "render/flora_renderer.h"
#include "render/scene_lighting.h"
#include "render/ambient_probe.h"
#include "game/view_distance.h"
#include "core/old_ui_settings.h"
#include "app/window_icon.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "game/sky_clock.h"
#include "render/camera.h"
#include "core/file_writer.h"
#include "core/png_write.h"
#include "render/renderer_choice.h"
#include "render/debug_labels.h"
#include "render/scene_device.h"
#include "render/sky_renderer.h"
#include "render/temporal.h"
#include "render/zone_light_pass.h"
#include "render/zone_renderer.h"
#include "render/particle_renderer.h"
#include "render/atmosphere.h"
#include "render/weather_renderer.h"
#include "app/nameplate_layer.h"
#include "ui/scene_services.h"
#include "app/plate_test.h"
#include "app/play_stage.h"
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

struct SceneCrowd : CrowdScene {
    std::unique_ptr<hailstone::render::ActorRenderer> actors;
    std::unique_ptr<hailstone::render::UploadBatch> upload; // a frame's, from animate to pose
    // This frame's CPU time in the actor work, and the sums over the timed frames.
    double animate_ms = 0.0, pose_ms = 0.0, light_ms = 0.0;
    double animate_sum = 0.0, pose_sum = 0.0, total_sum = 0.0;
    // Character Lamp Light, Fast: the records' CPU time and counts summed over the timed frames.
    double lamp_sum = 0.0;
    hailstone::render::ActorLampCounts lamp_counts;
    int timed_frames = 0;
    std::uint64_t hidden_sum = 0, hidden_draws_sum = 0, hidden_tested = 0, hidden_frames = 0;

    // The client's calls before the lighting: the actor clip, the shadows' reach, the camera, then animate_spawns.
    void animate(hailstone::render::VkContext& vk, const hailstone::render::FlyCamera& camera,
                 const hailstone::game::ViewDistance& view, float dt) {
        using namespace hailstone;
        const auto t0 = Clock::now();
        upload = hailstone::render::make_scene_resource<hailstone::render::UploadBatch>(vk);
        // The original's Yon and the default clip planes (no eqclient.ini here), as the client's defaults.
        actors->set_actor_clip(game::actor_clip_distance(game::kDefaultActorClipPlane, view.far_plane));
        actors->set_shadow_reach(camera.position, game::shadow_clip_distance(game::kDefaultShadowClipPlane));
        actors->set_camera_view(camera.view());
        actors->animate_spawns(*upload, camera.position, world, 0, dt, nullptr);
        animate_ms = Ms(Clock::now() - t0).count();
    }
    // Posed once the point shadows' reach is known (`sun`: the sun casts shadows this frame); the frame's uploads go.
    void pose(const hailstone::render::FrameInfo& f, const glm::mat4& plain_vp, bool sun,
              const hailstone::render::PointShadowReach& reach) {
        const auto t0 = Clock::now();
        actors->set_pose_view(plain_vp, sun, reach);
        actors->pose_spawns(f, *upload, /*defer_lighting=*/true);
        upload.reset();
        pose_ms = Ms(Clock::now() - t0).count();
    }
    // The frame's lighting with the zone's baked light at `probe_at`, as the client lights its characters.
    void light(const hailstone::render::FrameInfo& f, hailstone::render::SceneLighting lighting,
               const glm::vec3& probe_at, float dt, double t) {
        const auto t0 = Clock::now();
        lighting.probe = probe_blend.update(probe.sample(probe_at), dt);
        actors->set_lighting(lighting);
        actors->set_time(t);
        actors->upload_lighting(f);
        light_ms = Ms(Clock::now() - t0).count();
    }
    // The crowd is dressed as the client dresses one behind its loading screen, then drawn as in play.
    void set_dressing(bool on) {
        using hailstone::render::ActorRenderer;
        dressing = on;
        actors->set_build_budget_ms(on ? ActorRenderer::kLoadingBuildBudgetMs : ActorRenderer::kBuildBudgetMs);
        actors->set_dress_helpers(on);
    }
    // After the frame's actor work: whether the crowd is dressed now, and its time when the frame is `timed`.
    void end_frame(bool timed) {
        using namespace hailstone;
        if (dressing) {
            ++dress_frames;
            const auto& s = actors->stats();
            const double waited = std::chrono::duration<double>(Clock::now() - dress_start).count();
            if (app::crowd_dressed(s.instances, s.undressed, s.model_lookups.pending)) {
                set_dressing(false);
                log::info("crowd: dressed after {} frames ({:.2f} s)", dress_frames, waited);
            } else if (waited > kCrowdDressSeconds) {
                set_dressing(false);
                log::warn("crowd: after {:.0f} s, {} spawns still wait for their look and {} model lookups are pending; "
                          "timing starts anyway",
                          waited, s.undressed, s.model_lookups.pending);
            }
            return; // the frame that ends the wait is not timed
        }
        if (!timed) return;
        animate_sum += animate_ms;
        pose_sum += pose_ms;
        total_sum += animate_ms + pose_ms + light_ms;
        lamp_sum += actors->stats().lamp_ms;
        lamp_counts.add(actors->stats().lamps);
        ++timed_frames;
    }
    // After a timed frame's draws: what the zone hid (render/depth_tiles.h).
    void count_hidden() {
        const auto& s = actors->stats();
        hidden_sum += s.hidden;
        hidden_draws_sum += s.hidden_draws;
        hidden_tested += s.hidden_tested;
        ++hidden_frames;
    }
    void log_time() const {
        using namespace hailstone;
        if (timed_frames == 0) return;
        const double n = static_cast<double>(timed_frames);
        log::info("crowd cpu: {:.3f} ms mean (animate {:.3f}, pose {:.3f}, lamp records {:.3f}) over {} frames",
                  total_sum / n, animate_sum / n, pose_sum / n, lamp_sum / n, timed_frames);
        // Per character with a record: the lamps in the cube whole, fading between, per pixel whole without and with
        // a shadow (--actor-lamps fast).
        if (const auto c = lamp_counts; c.characters) {
            const double k = static_cast<double>(c.characters);
            log::info("crowd lamps: {:.1f} characters a frame, each {:.2f} summed, {:.2f} fading, {:.2f} near, "
                      "{:.2f} shadowed; {:.1f} left to every lamp per pixel",
                      k / n, static_cast<double>(c.summed) / k, static_cast<double>(c.faded) / k,
                      static_cast<double>(c.nearby) / k, static_cast<double>(c.shadowed) / k,
                      static_cast<double>(c.refused) / n);
        }
        const auto& s = actors->stats();
        log::info("crowd: the last frame prepared {} instances ({} not posed) in {} draws, {} meshes on the GPU",
                  s.instances, s.unposed, s.draws, s.models);
        const double drawn = static_cast<double>(std::max<std::uint64_t>(hidden_frames, 1));
        log::info("crowd hidden: {:.1f} characters and {:.1f} draws a frame, tested in {:.1f} % of the frames",
                  static_cast<double>(hidden_sum) / drawn, static_cast<double>(hidden_draws_sum) / drawn,
                  100.0 * static_cast<double>(hidden_tested) / drawn);
    }
};

// The zone as the client loads it (ClientApp::load_zone), with the plants on a worker (--worker-threads) once the land
// they grow on is there.
std::unique_ptr<PreparedZone> prepare_viewer_zone(render::VkContext& vk, const Options& opts, const GameDir& game) {
    ZoneInputs in;
    in.zone = opts.zone;
    in.smooth_ground = !opts.no_smooth_ground;
    in.wall_bevels = opts.wall_bevels;
    in.round_trunks = opts.round_trunks;
    in.world = opts.zone_ahead_ms >= 0; // the viewer needs none of it: the load's cost is what is wanted then
    in.ambient_probe = opts.modern && opts.scene.quality.world_light;
    in.device = vk.services().zone_device_inputs(vk);
    in.options = vk.services().zone_render_options(game);
    in.options.land_trees = !opts.no_land_trees;
    in.options.classic_ground = opts.classic_ground;
    in.options.classic_canopy = opts.classic_canopy;
    in.options.classic_detail = opts.classic_detail;
    in.options.classic_relief = opts.classic_relief;
    in.options.terrain_cache = app::terrain_cache_path("viewer", opts.zone);
    in.options.light_shadow_keys = true; // render::plan_point_shadows shadows this zone's lights
    ZonePrepareHooks hooks;
    if (opts.modern && !opts.no_grass)
        hooks.land_ready = [&](PreparedZone& p) {
            const auto time_type = viewer_fog_input(opts, p.loaded).time_type;
            p.start_flora(game, platform::flora_dir(), time_type == 1 || time_type == 2 || time_type == 5);
        };
    const auto began = std::chrono::steady_clock::now();
    std::unique_ptr<PreparedZone> prepared;
    if (opts.zone_ahead_ms >= 0) {
        // --zone-ahead: the server's part of a zone change, with frames at about a game's rate, then the load.
        constexpr auto kFrame = std::chrono::milliseconds(7);
        ZoneAhead ahead;
        ahead.start(in, game, vk.services().prepare_zone, core::workers());
        const auto until = began + std::chrono::milliseconds(opts.zone_ahead_ms);
        while (std::chrono::steady_clock::now() < until) {
            if (const auto frame = vk.begin_frame(glm::vec4(0.0f))) vk.end_frame(*frame);
            std::this_thread::sleep_for(kFrame);
        }
        prepared = ahead.take(in, hooks.land_ready);
    } else {
        prepared = prepare_zone(in, game, vk.services().prepare_zone, core::workers(), hooks);
    }
    log_zone_loaded(*prepared->zone, std::chrono::steady_clock::now() - began);
    return prepared;
}

int run_scene_viewer(const render::SceneApi& pipeline, Options& opts, std::unique_ptr<assets::Zone>& zone,
                     platform::WindowDesc window_desc, const std::vector<app::TourStop>& tour) {
    // As the client's (ClientApp::tell_play_section): the load, then the zone from the first frame on.
    core::profile::Section section(core::profile::SectionKind::Stage);
    section.set("loading");
    core::profile::Steps load;
    load.next("zone load");
    platform::Window window(window_desc);
    app::apply_window_icon(window);
    const auto& api = pipeline.services();
    auto provider = api.load_upscaler_setting(opts.upscaler_name, platform::upscalers_dir(),
                                               platform::cache_dir() / "upscalers");
    auto context = api.context(window, opts.validation, std::move(provider), {}, render::default_vk_context_io());
    auto& vk = *context;
    std::filesystem::path shader_dir = platform::shaders_dir();
    vk.set_scene_options(opts.scene, shader_dir);
    if (opts.no_vsync) vk.set_vsync(render::VkContext::Vsync::Off);

    // The zone's torch and lantern flames (the placed objects' particle clouds), and the modern lighting's own
    // flames in their place and the flame meshes' (with a light for those that have none, before the zone
    // renderer takes the lights).
    GameDir zone_fx_game = open_game_dir(opts.game_dir, opts.classic_dir);
    std::unique_ptr<app::ZoneParticles> zone_particles;
    std::unique_ptr<render::FireRenderer> fire_renderer;
    const auto make_particles = [&] {
        zone_particles = std::make_unique<app::ZoneParticles>(vk, zone_fx_game, shader_dir, *zone);
    };
    // Its workers read the zone until each is waited for below; destroyed first, it waits for them.
    std::unique_ptr<PreparedZone> prepared;
    std::chrono::steady_clock::time_point load_began;
    if (!opts.zone.empty()) {
        load_began = std::chrono::steady_clock::now();
        prepared = prepare_viewer_zone(vk, opts, zone_fx_game);
        zone = std::move(prepared->zone);
        zone_particles = std::move(prepared->particles);
        zone_particles->make_renderer(vk, zone_fx_game, shader_dir);
        const auto fires = assets::merge_fires(prepared->mesh_fires, zone_particles->fires());
        const auto lights = prepared->fire_lights;
        for (const auto& fire : fires) render::add_fire_sources(fire, opts.fires);
        log::info("zone fires: {} flames, {} lights added for them", fires.size(), lights);
        if (opts.modern && !opts.no_fire) fire_renderer = render::make_scene_resource<render::FireRenderer>(vk, shader_dir);
    }

    std::unique_ptr<render::FloraRenderer> flora_renderer;
    std::uint32_t flora_drawn = 0;
    int light_pass_frames = 0; // --zone-light: the timed frames that ran the zone's light pass
    render::WorldDetail world_detail;
    render::ProbeBlend ambient_blend;
    render::AmbientProbe ambient;
    if (prepared) {
        prepared->probe_task.wait();
        if (prepared->probe) ambient = std::move(*prepared->probe);
    }
    std::unique_ptr<render::ZoneRenderer> zone_renderer;
    std::shared_ptr<const render::HorizonBuild> zone_fog_build; // the land its fog field was made from
    render::ZoneFogField zone_fog_field;                        // that field
    render::PointShadows point_shadows;
    render::CoverMapState cover_state, water_state; // what the cover and water maps last showed
    // The sun cascades kept between frames.
    auto sun_shadows = render::make_scene_resource<render::SunShadows>(vk);
    render::FlyCamera camera;
    const auto make_flora = [&] {
        flora_renderer = render::make_scene_resource<render::FloraRenderer>(vk, *zone, shader_dir);
        flora_renderer->set_reach(opts.flora_distance);
        flora_renderer->set_far_end(flora_renderer->reach());
        flora_renderer->set_density(opts.grass_density / 100.0f);
        if (opts.flora_push) {
            const glm::vec4 push(*opts.flora_push, 6.0f);
            flora_renderer->set_pushers(std::span<const glm::vec4>(&push, 1));
        }
    };
    if (zone) {
        zone_renderer = render::make_scene_resource<render::ZoneRenderer>(vk, std::move(prepared->build), shader_dir);
        zone_renderer->set_hide_flames(opts.modern);
        zone_renderer->set_lod_scale(opts.tree_detail);
        zone_renderer->set_relief(!opts.no_relief);
        if (opts.modern && !opts.no_grass) {
            prepared->flora.finish(*zone);
            if (!zone->flora.empty()) make_flora();
        }
        if (opts.zone_ahead_ms >= 0) {
            // What the client waits for, too.
            prepared->collision_task.wait();
            prepared->visual_task.wait();
            prepared->animated_task.wait();
            prepared->ladders_task.wait();
        }
        prepared.reset();
        assets::release_drawn_ground(*zone); // the renderer and the flora have read it
        if (opts.zone_ahead_ms >= 0)
            log::info("zone ahead: {} loaded {} ms after the server's {} ms", opts.zone,
                      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - load_began)
                              .count() - opts.zone_ahead_ms, opts.zone_ahead_ms);
        const auto& s = zone_renderer->stats();
        log::info("zone renderer: {} triangles, {} draws in {} chunks, {} textures ({} missing)", s.triangles,
                  s.draws, s.chunks, s.textures, s.missing_textures);
        position_camera(camera, *zone, opts);
    }
    if (opts.yaw_deg) camera.yaw = glm::radians(*opts.yaw_deg);
    if (opts.pitch_deg) camera.pitch = glm::radians(*opts.pitch_deg);
    if (opts.fov_deg) camera.fov_units = viewer_fov_units(*opts.fov_deg);
    // --crowd: NPCs in front of the camera, drawn as the client draws its spawns. The modern lighting's frame
    // alone has the client's shadows and lighting calls to draw them with.
    std::unique_ptr<SceneCrowd> crowd;
    if (zone && opts.crowd > 0) {
        if (opts.modern) crowd = make_crowd<SceneCrowd>(opts, *zone, camera, [&](auto library) {
            return render::make_scene_resource<render::ActorRenderer>(vk, library, shader_dir);
        });
        else log::warn("--crowd needs --lighting modern; no crowd is drawn");
        if (crowd) crowd->set_dressing(crowd->dressing);
    }

    // Without a server: --zone-fog's OP_NewZone values, else the client's no-fog fallback (no fog clips:
    // 500/600 grey, density 0, so nothing fogs). The fog then runs per frame as in game (game::SceneFog).
    auto viewer_fog = viewer_fog_input(opts, zone.get());
    const bool show_sky = viewer_sky(opts, zone.get());
    game::SceneFog scene_fog;
    scene_fog.set_zone(viewer_fog, show_sky);
    game::ViewDistance view = game::compute_view_distance(viewer_fog, opts.clip_plane);
    std::uint8_t camera_region = 0;
    if (zone_renderer) {
        zone_renderer->set_vertex_lighting(opts.lighting);
        zone_renderer->set_classic_smooth(opts.classic_smooth);
    }

    // Sky and time of day (viewer: --sky, --time; sky 0 is an indoor zone).
    std::unique_ptr<render::SkyRenderer> sky_renderer;
    GameDir sky_game = open_game_dir(opts.game_dir, opts.classic_dir);
    auto sky_clock = viewer_clock(opts);
    const auto make_sky = [&] {
        sky_renderer.reset();
        const auto* source = zone->native_world ? nullptr : &sky_game;
        if (auto sky = assets::load_zone_sky(source, opts.sky))
            sky_renderer = render::make_scene_resource<render::SkyRenderer>(vk, *sky, shader_dir, source, opts.zone);
        if (sky_renderer) sky_renderer->set_time_scale(opts.sky_timescale);
        else
            log::warn("sky {} not found in sky.s3d", opts.sky);
    };
    if (zone && show_sky) make_sky();
    app::ViewerWeather weather;
    const auto& weather_look = weather.look();
    render::HazeBlend haze_blend;
    std::unique_ptr<render::WeatherRenderer> weather_renderer;
    if (zone && opts.weather) {
        auto weather_game = open_game_dir(opts.game_dir, opts.classic_dir);
        weather_renderer = render::make_scene_resource<render::WeatherRenderer>(vk, shader_dir);
        weather.load(*weather_renderer, weather_game, *zone, camera, *opts.weather, opts.weather_age,
                     opts.weather_stopped, opts.time_hour, opts.modern);
    }

    // --spell-effect: a spell effect's particle stages in front of the camera.
    GameDir fx_game = open_game_dir(opts.game_dir, opts.classic_dir);
    std::unique_ptr<game::ParticleSystem> fx_particles;
    std::unique_ptr<render::ParticleRenderer> fx_renderer;
    std::vector<assets::SpellEffect> fx_effects;
    game::SpellParticleSettings fx_settings;
    if (zone && opts.spell_effect > 0) {
        if (auto edd = fx_game.read("spellsnew.edd"))
            fx_particles = std::make_unique<game::ParticleSystem>(assets::parse_edd(*edd));
        if (auto eff = fx_game.read("spellsnew.eff")) fx_effects = assets::parse_spell_effects(*eff);
        const auto& ini = fx_game.client_defaults();
        auto value = [&](std::string_view key) -> std::optional<float> {
            auto v = ini.get("Defaults", key);
            if (!v || v->empty()) return std::nullopt;
            return std::strtof(v->c_str(), nullptr);
        };
        fx_settings = game::spell_particle_settings(value("SpellParticleDensity"), value("SpellParticleOpacity"));
        if (fx_particles && static_cast<std::size_t>(opts.spell_effect) < fx_effects.size())
            fx_renderer = render::make_scene_resource<render::ParticleRenderer>(vk, fx_game, shader_dir);
        else
            log::warn("spell effect {} not available", opts.spell_effect);
    }
    double fx_next = 0.0;
    // --spell-bolt: a spell's bolt or comet from the lower left to the right of the view, every 2.5 s.
    game::SpellTable bolt_spells;
    std::unique_ptr<game::SpellProjectiles> bolts;
    std::unique_ptr<render::SpellFxRenderer> bolt_renderer;
    std::vector<render::SpellFxPiece> bolt_pieces;
    game::ProjectileStyle bolt_style;
    glm::vec3 bolt_from(0.0f), bolt_to(0.0f);
    double bolt_next = 0.0;
    if (zone && opts.spell_bolt > 0) {
        if (bolt_spells.load(fx_game))
            if (const game::SpellData* sp = bolt_spells.get(static_cast<std::uint32_t>(opts.spell_bolt)))
                bolt_style = game::projectile_style(*sp);
        // No server here to fly a bolt spell's missile: the viewer throws the bolt itself.
        bolt_style.server_missile = false;
        if (bolt_style.form != game::ProjectileForm::None && opts.modern) {
            bolts = std::make_unique<game::SpellProjectiles>();
            bolt_renderer = render::make_scene_resource<render::SpellFxRenderer>(vk, shader_dir);
            log::info("spell bolt {}: form {} element {}", opts.spell_bolt, static_cast<int>(bolt_style.form),
                      static_cast<int>(bolt_style.element));
        } else {
            log::warn("spell {} has no bolt or comet (or the lighting is not modern)", opts.spell_bolt);
        }
    }

    // --plate-test: name plates drawn as the client draws them (app/nameplate_layer.h) on ImGui's own layer, over
    // the zone, placed from the CPU's rays (app/plate_test.h) for the view the camera starts in (it must stand still).
    std::optional<game::CollisionMesh> plate_collision;
    std::unique_ptr<ui::ImGuiLayer> plate_ui;
    std::unique_ptr<app::NameplateLayer> plate_layer;
    std::vector<app::TestPlate> test_plates;
    if (zone && opts.plate_test) {
        plate_collision = game::CollisionMesh::build(*zone);
        plate_ui = std::make_unique<ui::ImGuiLayer>(window, vk, ui::ImGuiLayerDesc{});
        plate_layer = pipeline.services().ui().nameplates(vk, shader_dir);
        plate_layer->set_depth_test(!opts.plate_plain);
        plate_layer->set_occluded_alpha(opts.plate_ghost);
    }

    // Developer UI demo (temporary until the stock UI engine, M5).
    std::unique_ptr<ui::ImGuiLayer> ui_layer;
    std::unique_ptr<app::UiDemo> ui_demo;
    if (opts.ui_demo) {
        ui::ImGuiLayerDesc desc;
        desc.scale_override = opts.ui_scale;
        ui_layer = std::make_unique<ui::ImGuiLayer>(window, vk, desc);
        ui_demo = std::make_unique<app::UiDemo>(*opts.ui_demo);
    }
    // Item icons for the demo's items screen; destroyed before the ImGui layer.
    std::unique_ptr<GameDir> icon_game;
    std::unique_ptr<ui::ItemIconCache> item_icons;
    std::unique_ptr<ui::UiTextures> modern_textures;
    if (ui_demo && !opts.game_dir.empty()) {
        icon_game = std::make_unique<GameDir>(open_game_dir(opts.game_dir, opts.classic_dir));
        item_icons = std::make_unique<ui::ItemIconCache>(vk, *icon_game);
        ui_demo->set_item_icons(item_icons.get());
        if (ui_demo->uses_modern_textures()) {
            modern_textures = std::make_unique<ui::UiTextures>(vk, *icon_game);
            ui_demo->set_modern_textures(modern_textures.get());
        }
    }

    // The zone's ambient sounds and music at the camera (audio/), the viewer's --time as the time of day.
    std::unique_ptr<GameDir> audio_game;
    std::unique_ptr<audio::AudioSystem> audio;
    if (zone) {
        Config config;
        config.load(default_config_path());
        audio_game = std::make_unique<GameDir>(open_game_dir(opts.game_dir, opts.classic_dir));
        audio = std::make_unique<audio::AudioSystem>(*audio_game, audio::load_audio_settings(config), !opts.no_audio);
        audio->set_zone(opts.zone);
        audio->set_hour(static_cast<int>(opts.time_hour <= 0.0f ? opts.time_hour + 24.0f : opts.time_hour));
    }

    auto start = std::chrono::steady_clock::now();
    auto last = start;
    double title_timer = 0.0;
    int frames_since_title = 0;
    // With --frames, the mean frame time over all but the first quarter of the frames (loading, the pipeline
    // cache and the swapchain settle in those). A --tour sets both at each stop.
    int timed_from = opts.frames / 4;
    auto timed_start = start;
    render::ZoneDrawn drawn; // the last frame's
    int generated_frames = 0; // frame generation's in-between frames presented in the timed frames
    // --gpu-timing: each pass's GPU time summed over the timed frames read back, in the order first seen.
    std::vector<std::pair<const char*, double>> gpu_totals;
    std::uint64_t gpu_serial = vk.gpu_sections_serial(), gpu_frames = 0;
    app::FrameBench bench(opts.bench_frames, opts.bench_settle < 0.0 ? 2.0 : opts.bench_settle);
    app::PresentInterval bench_present;
    app::BenchSections bench_sections; // --bench: the timed frames' main-thread frame sections
    std::vector<core::frame_sections::Entry> section_entries;
    bool crowd_waited = false; // the last frame was one of --crowd's wait

    // --tour (app/view_tour.h): the stop drawn or held for, and what the hold before it goes by.
    std::size_t stop_index = 0;
    bool tour_holding = !tour.empty();
    std::uint32_t tour_held = app::kTourMinHeld; // the first stop begins at once
    std::uint64_t tour_first_frame = vk.frames_begun();
    std::optional<game::CollisionMesh> tour_ground; // for the stops that stand
    if (std::ranges::any_of(tour, &app::TourStop::stand)) tour_ground = game::CollisionMesh::build(*zone);
    // The zone's light pass as last seen: ZoneRenderer holds its choice for a while after a change.
    bool light_ran = false;
    std::optional<std::chrono::steady_clock::time_point> light_changed;
    auto tour_hold_start = std::chrono::steady_clock::now();
    if (!tour.empty() && vk.caps().ray_light)
        throw std::runtime_error("--tour does not go with ray lighting: it keeps its own history.");
    if (!tour.empty() && !assets::texture_overrides().folder().empty())
        log::warn("tour: a texture pack's streamed detail mips stay from stop to stop; time and picture such stops "
                  "one a run");

    // Everything a frame takes from the frames before it, as in a new run, and `stop`'s camera, hour and length.
    // What is not here holds nothing of earlier frames, or only what is the zone's (its geometry, its fog field, the
    // ambient probe) or what --tour refuses (weather, spell effects, a crowd, the UI, ray lighting). One thing does
    // carry over: a texture pack's streamed detail mips stay resident (warned of above).
    const auto restart_view = [&](const app::TourStop& stop, bool first) {
        opts.frames = stop.frames;
        timed_from = stop.frames / 4;
        opts.pan = stop.pan;
        opts.fly = stop.fly;
        opts.time_hour = stop.hour;
        sky_clock = viewer_clock(opts);
        if (audio) audio->set_hour(static_cast<int>(stop.hour <= 0.0f ? stop.hour + 24.0f : stop.hour));
        camera.position = stop.position;
        if (stop.stand) {
            if (auto floor = tour_ground->ground_below(camera.position)) camera.position.z = *floor + 6.0f;
            else log::warn("tour: {}: no floor under ({:.0f} {:.0f})", stop.tag, stop.position.x, stop.position.y);
        }
        camera.yaw = glm::radians(stop.yaw_deg);
        camera.pitch = glm::radians(stop.pitch_deg);
        render::SceneOptions scene = opts.scene;
        scene.dither = opts.scene.dither && !stop.shot;
        vk.set_scene_options(scene, shader_dir);
        // Nothing has been drawn before the first stop. After it: the renderers that keep clocks, particles, grown
        // plants or cloud history are made again.
        if (!first && vk.wait_idle()) {
            if (sky_renderer) make_sky();
            if (zone_particles) make_particles();
            if (flora_renderer) make_flora();
        }
        sun_shadows = render::make_scene_resource<render::SunShadows>(vk);
        point_shadows = render::PointShadows{};
        cover_state = water_state = render::CoverMapState{};
        vk.reset_history();
        haze_blend.reset();
        ambient_blend.reset();
        world_detail = render::WorldDetail{};
        scene_fog = game::SceneFog{};
        scene_fog.set_zone(viewer_fog, show_sky);
        view = game::compute_view_distance(viewer_fog, opts.clip_plane);
        camera_region = 0;
        if (zone_renderer) {
            // The zone's light pass starts from off: asked without a pre-pass it cannot run. Its hold after a
            // change is by the wall clock, so that must be over too.
            if (light_changed) {
                constexpr std::chrono::duration<float> kPast(render::kZoneLightHoldSeconds + 0.05f);
                std::this_thread::sleep_until(
                    *light_changed + std::chrono::duration_cast<std::chrono::steady_clock::duration>(kPast));
            }
            zone_renderer->set_depth_prepass(false);
            zone_renderer->draw_light(render::FrameInfo{}, glm::mat4(1.0f), camera.position, view, 0.0);
            zone_renderer->set_depth_prepass(vk.scene_options().depth_prepass);
            zone_renderer->restart_choices();
            light_ran = false;
            light_changed.reset();
            zone_renderer->take_drawn();
        }
        drawn = {};
        flora_drawn = 0;
        light_pass_frames = 0;
        generated_frames = 0;
        gpu_totals.clear();
        gpu_frames = 0;
        gpu_serial = vk.gpu_sections_serial();
    };

    load.end();
    for (int frame = 0; window.poll_events(); ++frame) {
        core::profile::frame_mark();
        if (core::profile::connected())
            section.set(app::stage_name(app::PlayStage::Zone, opts.zone).c_str());
        // --tour: between two stops the frame count stays at 0 and the clock still, until the last stop's GPU times
        // are read back and the frame patterns stand as at a new run's start.
        if (tour_holding) {
            frame = 0;
            // The held frames stand at the origin, as before a new run's first: the sun shadows of a stop's first
            // frame choose their levels of detail by the eye of the frame before.
            camera.position = glm::vec3(0.0f);
            const std::chrono::duration<double> held_for = std::chrono::steady_clock::now() - tour_hold_start;
            if (vk.device_lost() || held_for.count() > app::kTourHoldSeconds)
                throw std::runtime_error("--tour: no frames can be drawn (a lost GPU or a hidden window).");
            const float scale = std::clamp(opts.scene.render_scale, render::kMinRenderScale, 1.0f);
            if (app::tour_can_begin(tour_held++, vk.frames_begun() - tour_first_frame, render::jitter_phases(scale))) {
                restart_view(tour[stop_index], stop_index == 0);
                tour_holding = false;
                log::info("tour: {} begins", tour[stop_index].tag);
            }
        }
        // --crowd: the frames count from when it is dressed, so --frames, --bench and the timing see it whole.
        if (crowd && crowd->dressing) frame = 0;
        // While it dresses, the scene stands still too (the clock and dt held at 0, below), so the first timed
        // frame is the same moment in every run however long the wait took. What counts its own frames starts
        // over once the wait is done: the kept sun cascades, the clouds' history, the temporal upscaler's.
        const bool crowd_waiting = crowd && crowd->dressing;
        if (crowd_waited && !crowd_waiting) {
            sun_shadows = render::make_scene_resource<render::SunShadows>(vk);
            if (sky_renderer) sky_renderer->reset_cloud_history();
            vk.reset_history();
        }
        crowd_waited = crowd_waiting;
        if (opts.frames && frame == timed_from) timed_start = std::chrono::steady_clock::now();
        if (opts.frames && frame >= opts.frames) {
            double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - timed_start).count();
            if (frame > timed_from)
                log::info("frame time: {:.3f} ms mean over frames {}..{} ({:.0f} fps); the last drew {} zone "
                          "triangles in {} calls, {} into shadows in {} calls",
                          ms / (frame - timed_from), timed_from, frame - 1, 1000.0 * (frame - timed_from) / ms,
                          drawn.triangles, drawn.calls, drawn.shadow_triangles, drawn.shadow_calls);
            // Its sums run from the start of the run: a tour's stops cannot each have their own.
            if (const std::string fsr3 = vk.fsr3_timing(); !fsr3.empty() && tour.empty())
                log::info("FSR 3.1 GPU time: {}", fsr3);
            if (gpu_frames > 0) {
                double total = 0.0;
                for (const auto& [name, sum] : gpu_totals) {
                    log::info("gpu pass: {:.3f} ms {}", sum / static_cast<double>(gpu_frames), name);
                    total += sum;
                }
                log::info("gpu pass: {:.3f} ms in all, mean over {} frames", total / static_cast<double>(gpu_frames),
                          gpu_frames);
            } else if (opts.gpu_timing) {
                log::info("gpu pass: no frames timed (the GPU cannot time, or too few frames)");
            }
            if (vk.frame_gen_active())
                log::info("frame generation: {} in-between frames presented in frames {}..{}", generated_frames,
                          timed_from, frame - 1);
            if (flora_renderer) log::info("flora: the last frame drew {} plants", flora_drawn);
            if (zone_renderer && opts.scene.zone_light != render::ZoneLightRate::Off)
                log::info("zone light pass: ran in {} of frames {}..{}; the last weighing {:.2f} lamps a pixel",
                          light_pass_frames, timed_from, frame - 1, zone_renderer->light_work_weighed());
            if (crowd) crowd->log_time();
            if (zone_renderer) sun_shadows->log_redraws();
            if (tour.empty()) break;
            if (vk.device_lost()) throw std::runtime_error("--tour: the GPU was lost.");
            log::info("tour: {} ends", tour[stop_index].tag);
            if (++stop_index == tour.size()) break;
            tour_holding = true;
            tour_held = 0;
            tour_hold_start = std::chrono::steady_clock::now();
            frame = -1; // the next one is held
            continue;
        }
        if (opts.screenshot_generated && !opts.screenshot.empty() && opts.frames && frame == opts.frames - 2) {
            // The real frame before the in-between one (FILE_prev; the last frame saves FILE and FILE_real).
            std::filesystem::path prev = opts.screenshot;
            auto name = prev.stem();
            name += "_prev";
            name += prev.extension();
            prev.replace_filename(name);
            vk.request_screenshot(prev);
        }
        if (!opts.screenshot.empty() && opts.frames && frame == opts.frames - 1) {
            vk.screenshot_generated(opts.screenshot_generated);
            vk.request_screenshot(opts.screenshot);
        }
        if (!tour.empty() && !tour_holding)
            if (const auto name = app::tour_shot_name(tour[stop_index], frame))
                if (!vk.request_screenshot(platform::screenshot_path(*name)))
                    log::warn("tour: {} not saved", *name);
        bool ui_keys = ui_layer && ui_layer->wants_keyboard();
        bool ui_mouse = ui_layer && ui_layer->wants_mouse();
        if (window.input().was_pressed(platform::Key::Escape) && !ui_keys) break;

        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - last).count();
        last = now;
        if (crowd_waiting) start = now; // the viewer's clock starts when the wait ends
        double t = std::chrono::duration<double>(now - start).count();
        // The viewer's zone is loaded before the loop: ready from the first frame (whose time is the load's).
        const auto presented = vk.last_present();
        const std::size_t timed_before = bench.times().size();
        const bool bench_done = bench.add(frame > 0, t, bench_present.update(presented.count, presented.at));
        if (opts.bench_frames > 0) {
            core::frame_sections::take_into(section_entries);
            if (bench.times().size() > timed_before) bench_sections.add(section_entries);
        }
        if (bench_done) {
            log::info("{}", app::bench_line(opts.zone, app::bench_stats(bench.times()), app::bench_memory(vk.heap_use())));
            for (const auto& line : bench_sections.lines()) log::info("{}", line);
            if (crowd) crowd->log_time();
            if (zone_renderer) sun_shadows->log_redraws();
            break;
        }
        if (opts.frame_dt > 0.0f) {
            dt = opts.frame_dt;
            t = frame * static_cast<double>(opts.frame_dt);
        }
        if (tour_holding) t = 0.0;
        // Nothing animates, moves, fades or flies while the crowd dresses or a tour holds.
        if (crowd_waiting || tour_holding) dt = 0.0f;
        // While the camera is being dragged the UI must not take the mouse.
        // A timed run (--frames: a test, a screenshot) takes no input: what the person at the computer types or
        // moves while the window has the focus would move the camera.
        if (!opts.frames && !opts.bench_frames && tour.empty())
            update_camera(camera, window, dt, !ui_mouse || window.input().right_button, !ui_keys);
        if (frame >= opts.hold) {
            camera.position += opts.fly * dt;
            camera.yaw += glm::radians(opts.pan) * dt;
        }

        if (ui_layer) {
            ui_layer->new_frame();
            ui_demo->draw({dt, opts.zone, camera.position.x, camera.position.y, camera.position.z,
                           glm::degrees(camera.yaw), &window.input()});
            if (ui_demo->quit_requested()) break;
        }

        title_timer += dt;
        ++frames_since_title;
        if (title_timer >= 0.5) {
            window.set_title(std::format("Hailstone {}  {:.0f} fps  pos {:.0f} {:.0f} {:.0f}", opts.zone,
                                         frames_since_title / title_timer, camera.position.x, camera.position.y,
                                         camera.position.z));
            title_timer = 0.0;
            frames_since_title = 0;
        }

        if (audio) {
            audio->set_listener(camera.position, camera.yaw);
            audio->update(static_cast<std::uint32_t>(t * 1000.0) + 1);
        }
        if (zone_particles) zone_particles->update(dt, camera.position);
        if (fx_renderer) {
            if (t >= fx_next) {
                fx_next = t + 4.0;
                glm::vec3 fwd(std::cos(camera.yaw) * std::cos(camera.pitch), std::sin(camera.yaw) * std::cos(camera.pitch),
                              std::sin(camera.pitch));
                game::StageActor at{1, camera.position + fwd * 25.0f, 100, 6.0f};
                const auto& fx = fx_effects[static_cast<std::size_t>(opts.spell_effect)];
                for (int stage : {0, 2})
                    for (const auto& r : game::spawn_stage_emitters(fx, stage, 1, &at, &at, at.position, 3000, fx_settings))
                        fx_particles->create(r);
                log::info("spell effect {} ({}): {} emitters", opts.spell_effect, fx.name, fx_particles->emitters().size());
            }
            fx_particles->update(dt, {});
            fx_renderer->prepare(*fx_particles);
        }
        if (bolts) {
            glm::vec3 fwd(std::cos(camera.yaw) * std::cos(camera.pitch), std::sin(camera.yaw) * std::cos(camera.pitch),
                          std::sin(camera.pitch));
            glm::vec3 right = glm::normalize(glm::cross(fwd, glm::vec3(0.0f, 0.0f, 1.0f)));
            if (t >= bolt_next) {
                bolt_next = t + 2.5;
                bolt_from = camera.position + fwd * 14.0f - right * 6.0f - glm::vec3(0.0f, 0.0f, 3.0f);
                bolt_to = camera.position + fwd * 75.0f + right * 8.0f - glm::vec3(0.0f, 0.0f, 2.0f);
                bolts->landed(static_cast<std::uint32_t>(opts.spell_bolt), bolt_style, 1, 2, t,
                              glm::length(bolt_to - bolt_from));
            }
            game::ProjectileWorld bw;
            bw.hands = [&](std::uint32_t id, const glm::vec3&) -> std::optional<glm::vec3> {
                return id == 1 ? std::optional<glm::vec3>(bolt_from) : std::nullopt;
            };
            bw.chest = [&](std::uint32_t id) -> std::optional<glm::vec3> {
                return id == 2 ? std::optional<glm::vec3>(bolt_to) : std::nullopt;
            };
            bw.feet = [&](std::uint32_t id) -> std::optional<glm::vec3> {
                return id == 2 ? std::optional<glm::vec3>(bolt_to - glm::vec3(0.0f, 0.0f, 3.0f)) : std::nullopt;
            };
            bolts->update(t, bw);
            bolt_pieces.clear();
            app::projectile_pieces(*bolts, t, bolt_pieces);
        }
        float sky_hour = sky_clock.hour(t);
        if (weather_renderer && !crowd_waiting) weather.update(t, dt, camera);
        const float moon_phase = opts.moon_phase >= 0.0f ? opts.moon_phase : 0.5f;
        const float blood_moon = std::max(opts.blood_moon, 0.0f);
        const auto fog_frame = viewer_environment(scene_fog, sky_hour, opts, zone, camera, camera_region);
        view = fog_frame.view;
        vk.set_gpu_timing(opts.gpu_timing);
        if (zone_renderer) vk.set_water_copy(zone_renderer->has_water());
        auto f = vk.begin_frame_commands();
        if (!f) {
            if (ui_layer) ui_layer->end_frame_without_render();
            continue;
        }
        int width = static_cast<int>(f->extent.width), height = static_cast<int>(f->extent.height);
        // The modern mode draws further, into its haze (render::modern_view).
        render::ModernView modern_view{view, 0.0f};
        const std::uint8_t time_type = viewer_fog.time_type;
        const bool outdoor = time_type == 1 || time_type == 2 || time_type == 5;
        render::HazeTarget haze; // as the client's (render/atmosphere.h)
        if (zone && opts.modern) {
            const render::Daylight sun = render::daylight(sky_hour, true, moon_phase, blood_moon);
            haze = haze_blend.update(render::haze_target(view, opts.view_distance, fog_frame.sky, outdoor,
                                                         sky_renderer != nullptr && fog_frame.sky, sun.to_sun,
                                                         weather_look.storm, weather_look.snowing,
                                                         render::horizon_open_below(zone->name)),
                                     dt);
            modern_view = render::modern_view(view, opts.view_distance, haze.extend);
        }
        const game::ViewDistance& draw_view = modern_view.view;
        glm::vec4 horizon_haze(0.0f);
        render::SceneLighting frame_lighting{}; // the modern lighting as the zone took it, for the fire and particles
        render::CoverMap cover;
        bool covering = false;
        std::optional<glm::vec3> water_color; // under water (render::set_underwater)
        std::optional<render::ZoneFogView> zone_fog; // the fog past the zone's edge (render/zone_fog.h)
        render::SkyFrame sky_frame{};
        bool clouds_after_depth = false; // as the client
        const auto prepare_lighting = [&] {
            if (zone_renderer) {
                // The lighting and the shadow cascades come before the scene.
                auto scene_light = viewer_light(viewer_fog, sky_hour, *zone, fog_frame);
                zone_renderer->set_scene_light(scene_light);
                zone_renderer->stream_textures(*f, camera.position);
                // The zone objects that play their own animation, on the viewer's clock (from its start).
                zone_renderer->set_animation_time(static_cast<std::uint64_t>(std::max(t, 0.0) * 1000.0));
                if (zone_renderer->set_shadow_time(t)) sun_shadows->invalidate();
                if (opts.modern) {
                    // The capture tools' label of each timed pass (VkContext::gpu_pass), closed by its mark.
                    vk.gpu_pass(*f, "frame start, uploads");
                    // --crowd, in the client's order: animated before the lighting, posed once the point shadows'
                    // reach is known, then lit.
                    if (crowd) crowd->animate(vk, camera, view, dt);
                    std::uint8_t tt = viewer_fog.time_type;
                    // --spell-effect: its glow lights the zone (game::particle_lights).
                    std::vector<game::LightSource> glows;
                    if (fx_particles && fx_renderer)
                        glows = game::particle_lights(
                            *fx_particles, [&](const std::string& texture) { return fx_renderer->texture_color(texture); },
                            8, camera.position);
                    if (bolts)
                        for (const auto& l : app::projectile_lights(*bolts, t, 6, camera.position)) glows.push_back(l);
                    render::Daylight sky = render::daylight(sky_hour, tt == 1 || tt == 2 || tt == 5, moon_phase, blood_moon);
                    render::apply_storm(sky, weather_look.storm);
                    auto lighting = viewer_lighting(*zone, crowd.get(), scene_light, camera.position, glows, sky,
                                                    render::kMaxSceneLights);
                    bool shadows = vk.shadows_enabled() && sky.light != glm::vec3(0.0f);
                    if (opts.daylight_fill && (tt == 1 || tt == 2 || tt == 5) && !assets::is_water_type(camera_region))
                        render::apply_daylight_fill(lighting, sky.to_sun.z, weather_look.storm);
                    if (assets::is_water_type(camera_region)) {
                        water_color = render::underwater_color(sky);
                        render::set_underwater(lighting, camera.position, *water_color);
                    } else {
                        render::set_haze_linear(lighting, camera.position, haze.length,
                                                render::lightning_haze(haze.color, weather_look.flash, weather_look.storm));
                        if (outdoor && !opts.no_zone_fog) {
                            zone_fog = render::zone_fog_view(zone_fog_field, camera.view(), camera.position, lighting, t);
                        }
                    }
                    render::set_screen(lighting, camera.ao_view(width, height, draw_view.far_plane).near_plane,
                                       draw_view.far_plane, f->extent.width, f->extent.height, t);
                    render::set_weather(lighting, weather_look);
                    if (opts.scene.quality.world_light)
                        lighting.probe = ambient_blend.update(ambient.sample(camera.position), dt);
                    lighting.wind = render::wind_at(t, weather_look.storm);
                    covering = vk.shadows_enabled() && weather_renderer != nullptr;
                    const bool watering = vk.shadows_enabled() && zone_renderer->has_water();
                    if (covering || watering) {
                        cover = render::fit_cover_map(camera.position, vk.shadow_size());
                        render::set_cover(lighting, cover, covering, watering);
                    }
                    if (!render::horizon_open_below(zone->name))
                        horizon_haze = glm::vec4(glm::vec3(lighting.haze_color), 1.0f);
                    std::vector<std::uint32_t> point_builds;
                    if (vk.point_shadow_slots() > 0) {
                        // --spell-effect's glow casts shadows as a spell's does in the client.
                        render::DynamicShadowLights moving;
                        moving.spells = glows;
                        pipeline.services().sync_point_shadows(point_shadows, vk);
                        point_shadows.set_dynamic(moving, camera.position);
                    }
                    if (vk.point_shadow_slots() > 0)
                        point_builds = crowd ? point_shadows.update(zone->lights, camera.position, dt)
                                             : pipeline.services().plan_point_shadows(point_shadows, vk, zone->lights,
                                                                          camera.position, dt, nullptr, lighting, nullptr);
                    if (crowd) {
                        // plan_point_shadows in the client's two halves: the crowd is posed between them, so the
                        // lights with characters in reach take live cubes (render/point_shadow_pass.h).
                        const auto reach = vk.point_shadow_slots() > 0 && !shadows
                                               ? point_shadows.caster_reach(zone->lights)
                                               : render::PointShadowReach{};
                        crowd->pose(*f, camera.projection(width, height, draw_view.far_plane) * camera.view(), shadows,
                                    reach);
                        if (vk.point_shadow_slots() > 0)
                            pipeline.services().apply_point_shadows(point_shadows, vk, zone->lights, camera.position,
                                                        crowd->actors.get(), lighting, nullptr,
                                                        zone_renderer->shadow_texture_ms());
                    }
                    if (shadows) {
                        // Below the crowd's posing: a character in a cascade has it drawn (render/sun_shadow_pass.h).
                        render::ShadowCamera shadow_view = camera.shadow_camera(width, height);
                        shadow_view.jitter_ndc = vk.projection_jitter();
                        sun_shadows->plan(
                            vk, shadow_view, sky.to_light, std::min(render::kShadowDistance, draw_view.far_plane),
                            *zone_renderer, crowd ? crowd->actors.get() : nullptr, nullptr, lighting.wind, dt,
                            lighting);
                    }
                    // After the sun shadows, whose set_shadows would drop the soft edges it asks for.
                    world_detail.update(lighting, ambient, camera.position, opts.scene.quality, outdoor, dt);
                    vk.gpu_mark(*f, "frame start, uploads");
                    zone_renderer->update_ray_light(*f, lighting);
                    zone_renderer->set_lighting(lighting);
                    if (vk.caps().tile_memory && lighting.params.z >= 8) {
                        const auto light_view = hailstone::render::jittered(
                            camera.projection(width, height, draw_view.far_plane), vk.projection_jitter()) * camera.view();
                        zone_renderer->share_light_grid(*f, &light_view);
                    } else {
                        zone_renderer->share_light_grid(*f);
                    }
                    frame_lighting = lighting;
                    if (crowd) {
                        crowd->light(*f, lighting, camera.position, dt, t);
                        crowd->end_frame(!opts.frames || frame >= timed_from);
                    }
                    vk.gpu_pass(*f, "light shadows");
                    if (vk.point_shadow_slots() > 0)
                        pipeline.services().draw_point_shadows(vk, *f, point_shadows, zone->lights, point_builds, *zone_renderer,
                                                   crowd ? crowd->actors.get() : nullptr, nullptr,
                                                   hailstone::render::jittered(
                                                       camera.projection(width, height, draw_view.far_plane),
                                                       vk.projection_jitter()) * camera.view());
                    vk.gpu_mark(*f, "light shadows");
                    if (!shadows) sun_shadows->invalidate();
                    // Each map only when what it shows has changed (render/cover_map.h).
                    const std::uint64_t contents =
                        render::cover_contents(zone_renderer->id(), vk.shadow_generation(), 0);
                    const bool draw_cover = render::cover_map_stale(
                        cover_state, covering, cover, contents,
                        covering && zone_renderer->map_moves(render::kCoverLayer));
                    const bool draw_water = render::cover_map_stale(
                        water_state, watering, cover, contents,
                        watering && zone_renderer->map_moves(render::kWaterLayer));
                    pipeline.services().record_shadow_maps(vk, *f, nullptr, false, zone_renderer.get(),
                                               crowd ? crowd->actors.get() : nullptr, nullptr,
                                               shadows ? &sun_shadows->work() : nullptr, draw_cover, draw_water, nullptr);
                }
            }
        };
        const auto prepare_clouds = [&] {
            // The sky this frame; its volumetric clouds are marched as in the client.
            sky_frame = render::SkyFrame{sky_hour, t, horizon_haze};
            vk.gpu_pass(*f, "sky prepare (clouds)");
            if (zone_renderer && opts.modern) {
                render::Daylight day = render::daylight(sky_hour, true, moon_phase, blood_moon);
                render::apply_storm(day, weather_look.storm);
                sky_frame.atmosphere = !render::horizon_open_below(zone->name);
                sky_frame.mirror_below = !sky_frame.atmosphere;
                if (outdoor && !opts.no_horizon && !water_color && zone_renderer->horizon_build()) {
                    sky_frame.skyline = &zone_renderer->horizon_build()->skyline;
                    sky_frame.eye = camera.position;
                    sky_frame.haze_length = haze.length;
                }
                sky_frame.to_sun = day.to_sun;
                sky_frame.to_moon = day.to_moon;
                sky_frame.blood_moon = day.blood_moon;
                sky_frame.aurora = std::max(opts.aurora, 0.0f);
                sky_frame.cloud_light = render::cloud_light(day);
                sky_frame.storm = weather_look.storm;
                sky_frame.flash = weather_look.flash;
                sky_frame.volumetric_clouds = !opts.no_clouds;
                sky_frame.march = opts.sky_march;
                sky_frame.to_light = day.to_light;
                sky_frame.light = day.light;
                sky_frame.sky_light = day.sky;
                if (sky_renderer && fog_frame.sky) {
                    clouds_after_depth = render::cloud_mask_usable(
                        zone_renderer->colour_after_opaque() || zone_renderer->background_after_prepass(),
                        static_cast<std::uint32_t>(vk.depth_proof_samples()), vk.scene_options().quality.atmosphere);
                    sky_renderer->prepare(*f, camera.projection(width, height, draw_view.far_plane), camera.view(),
                                          sky_frame, clouds_after_depth);
                }
            }
            vk.gpu_mark(*f, "sky prepare (clouds)");
        };
        const glm::mat4 plain_proj = camera.projection(width, height, draw_view.far_plane);
        const glm::mat4 proj = render::jittered(plain_proj, vk.projection_jitter());
        const glm::mat4 vp = proj * camera.view();
        const auto reflection = [&] {
            // The plain camera first: begin_scene hands it to the scene's shaders for their own motion.
            if (zone_renderer) vk.set_temporal_view(camera.view(), plain_proj);
            if (opts.frame_dt > 0.0f) vk.set_temporal_frame_seconds(opts.frame_dt);
            if (zone_renderer && opts.modern) {
                const auto fires_in_mirror = [&](const render::FrameInfo& fr, const glm::mat4& mirrored,
                                                 float water_height) {
                    if (fire_renderer)
                        fire_renderer->draw_reflection(fr, mirrored, camera.position, t, opts.fires, frame_lighting,
                                                       water_height, 1500.0f, render::kParticleGlow);
                };
                zone_renderer->prepare_reflection(*f, vp,
                                                  camera.position, sky_renderer && fog_frame.sky
                                                                       ? sky_renderer->cloud_shade() : VkDescriptorImageInfo{},
                                                  nullptr, nullptr, fires_in_mirror);
            }
        };
        const auto begin_scene = [&] {
            if (zone_renderer) {
                const bool distant = opts.modern && outdoor && !opts.no_horizon &&
                                     (!sky_renderer || sky_renderer->has_atmosphere());
                zone_renderer->set_distant(distant);
                if (flora_renderer) flora_renderer->set_distant(distant);
                f->depth_only_snapshot = opts.modern && !zone_renderer->water_in_view(vp);
            }
            vk.begin_scene(*f, glm::vec4(water_color                                               ? *water_color
                                         : zone && opts.modern && render::horizon_open_below(zone->name) ? render::open_sky_below(render::daylight(sky_hour, true, moon_phase, blood_moon).to_sun)
                                                                                                 : view.fog_color,
                                         1.0f));
        };
        pipeline.prepare({prepare_lighting, {}, prepare_clouds, reflection, begin_scene});
        if (zone_renderer && opts.modern) {
            render::AoView ao_view = camera.ao_view(width, height, draw_view.far_plane);
            // As the client's: the AO fades out by the haze's length.
            const float haze_per_unit = frame_lighting.haze.x;
            ao_view.fade_end =
                render::ao_fade_end(haze_per_unit > 0.0f ? 1.0f / haze_per_unit : 0.0f, draw_view.far_plane);
            if (fog_frame.sky) {
                render::Daylight sun = render::daylight(sky_hour, true, moon_phase, blood_moon);
                render::apply_storm(sun, weather_look.storm);
                if (sun.light != glm::vec3(0.0f)) ao_view.to_sun = glm::mat3(camera.view()) * sun.to_sun;
            }
            vk.set_ao_view(ao_view);
            if (crowd && vk.scene_options().ambient_occlusion) { // the soft shade under them, as the client's
                std::vector<render::GroundShade> shades;
                render::spawn_ground_shades(crowd->world, *crowd->actors, shades);
                vk.set_ground_shades(camera.view(), shades);
            }
            if (zone_renderer->horizon_build() != zone_fog_build) {
                zone_fog_build = zone_renderer->horizon_build();
                zone_fog_field =
                    zone_fog_build ? render::zone_fog_field(zone_fog_build->field) : render::ZoneFogField{};
                const render::ZoneFogField& field = zone_fog_field;
                if (field.valid())
                    log::info("the zone's fog: {} x {} squares from ({:.0f}, {:.0f}), floor {:.0f} to {:.0f}; at the "
                              "camera {:.0f} past the zone's terrain, its floor {:.0f}",
                              field.nx, field.ny, field.lo.x, field.lo.y, field.floor_lo,
                              field.floor_lo + field.floor_range, field.distance_at(glm::vec2(camera.position)),
                              field.floor_at(glm::vec2(camera.position)));
                vk.set_zone_fog_field(field);
            }
            if (zone_fog) vk.set_zone_fog(*zone_fog);
            const render::Daylight day = render::daylight(sky_hour, outdoor, moon_phase, blood_moon);
            const auto g = render::color_grade(day, outdoor, render::linear_color(view.fog_color), weather_look.storm);
            vk.set_color_grade(world_detail.grade(glm::vec4(g.tint, g.saturation),
                                                   render::linear_color(view.fog_color)));
            if (fog_frame.sky) {
                render::Daylight sun = render::daylight(sky_hour, true, moon_phase, blood_moon);
                render::apply_storm(sun, weather_look.storm);
                render::SunShafts shafts = render::sun_shafts_for(plain_proj * camera.view(), sun.to_sun, sun.light * 0.35f);
                shafts.strength *= 1.0f - weather_look.storm;
                vk.set_sun_shafts(shafts);
            }
        }
        if (zone_renderer) {
            const bool sky_drawn = sky_renderer && fog_frame.sky;
            const bool backdrop_drawn = water_color || (opts.modern && !sky_drawn);
            const bool classic_sky = !opts.modern && sky_drawn && !water_color;
            const auto draw_sky = [&] {
                if (opts.modern) vk.gpu_pass(*f, "sky");
                if (sky_drawn) sky_renderer->draw(*f, proj, camera.view(), sky_frame);
                // As the client: the modern haze where no sky is drawn; under water, the water.
                if (backdrop_drawn) zone_renderer->draw_backdrop(*f, vp);
                if (opts.modern) vk.gpu_mark(*f, "sky");
            };
            const auto draw_background = [&] {
                // In Classic with a sky the background draws between the zone's two phases (draw_zone).
                if (!classic_sky) draw_sky();
            };
            const auto depth = [&] {
                if (!opts.modern) return;
                vk.gpu_pass(*f, "zone depth prepass");
                zone_renderer->draw_depth(*f, vp, camera.position, draw_view, t);
                vk.gpu_mark(*f, "zone depth prepass");
                if (zone_renderer->gpu_visibility()) zone_renderer->cull_opaque(*f);
                if (zone_renderer->depth_late_pending()) {
                    vk.gpu_pass(*f, "zone depth late");
                    zone_renderer->draw_depth_late(*f, vp, camera.position, draw_view, t);
                    vk.gpu_mark(*f, "zone depth late");
                }
                if (crowd) {
                    if (zone_renderer->wants_depth_tiles(*f, vp, camera.position, crowd->actors->scene_draws()))
                        zone_renderer->capture_depth_tiles(*f, vp);
                    crowd->actors->set_zone_depth(zone_renderer->still_depth());
                }
                if (clouds_after_depth && sky_renderer->clouds_waiting())
                    vk.after_zone_depth(
                        *f, [&](VkDescriptorImageInfo scene_depth) { sky_renderer->march_clouds(*f, scene_depth); });
            };
            const auto draw_zone = [&] {
                if (!opts.modern) {
                    if (classic_sky) {
                        zone_renderer->draw(*f, vp, camera.position, draw_view, t, render::ZonePhase::ClassicSolid);
                        draw_sky();
                        zone_renderer->draw(*f, vp, camera.position, draw_view, t, render::ZonePhase::ClassicRest);
                    } else {
                        zone_renderer->draw(*f, vp, camera.position, draw_view, t);
                    }
                    return;
                }
                // The zone's light first where it has a pass of its own (--zone-light).
                const bool lit = zone_renderer->draw_light(*f, vp, camera.position, draw_view, t);
                if (lit && frame >= timed_from) ++light_pass_frames;
                if (lit != light_ran) light_changed = std::chrono::steady_clock::now();
                light_ran = lit;
                vk.gpu_pass(*f, "zone");
                zone_renderer->draw(*f, vp, camera.position, draw_view, t, render::ZonePhase::Opaque);
                vk.gpu_mark(*f, "zone");
            };
            const auto actors = [&] {
                if (crowd) {
                    // Their blended and additive parts wait for the flora (ActorPhase), as in the client.
                    vk.gpu_pass(*f, "actors");
                    crowd->actors->draw_prepared(*f, vp, camera.position, draw_view, render::ActorPhase::Opaque);
                    vk.gpu_mark(*f, "actors");
                }
            };
            const auto foliage = [&] {
                vk.gpu_pass(*f, "flora");
                if (flora_renderer) flora_drawn = flora_renderer->draw(*f, vp, camera.position, t, frame_lighting, true);
                vk.gpu_mark(*f, "flora");
            };
            const auto snapshot = [&] {
                vk.expect_late_depth(flora_renderer != nullptr);
                // As the client: whether anything reads the copies.
                if (opts.modern)
                    f->snapshot_unread =
                        f->depth_only_snapshot && frame_lighting.detail.y <= 0.5f &&
                        !(fire_renderer && render::any_fire_in_view(opts.fires, vp, camera.position, 1500.0f)) &&
                        !(zone_particles && zone_particles->in_view(vp)) && !(bolt_renderer && !bolt_pieces.empty()) &&
                        !(fx_renderer && render::particles_in_view(*fx_particles, vp));
                vk.begin_translucent(*f);
            };
            const auto translucent = [&] {
                if (!opts.modern) return;
                if (crowd) {
                    vk.gpu_pass(*f, "depth copy, actors translucent");
                    crowd->actors->draw_prepared(*f, vp, camera.position, draw_view,
                                                 render::ActorPhase::Translucent);
                    vk.gpu_mark(*f, "depth copy, actors translucent");
                }
                vk.gpu_pass(*f, "depth copy, translucent");
                zone_renderer->draw(*f, vp, camera.position, draw_view, t, render::ZonePhase::Translucent);
                vk.gpu_mark(*f, "depth copy, translucent");
            };
            const auto effects = [&] {
                vk.gpu_pass(*f, "particles, fire, weather");
                if (zone_particles)
                    zone_particles->draw(*f, vp, camera.view(), opts.modern ? render::kParticleGlow : 1.0f, !opts.modern,
                                         opts.modern ? &frame_lighting : nullptr);
                if (fire_renderer && opts.modern)
                    fire_renderer->draw(*f, vp, camera.position, t, opts.fires, frame_lighting, 1500.0f,
                                        render::kParticleGlow);
                if (bolt_renderer)
                    bolt_renderer->draw(*f, vp, camera.position, t, bolt_pieces, frame_lighting, render::kParticleGlow);
                if (fx_renderer)
                    fx_renderer->draw(*f, vp, camera.view(), *fx_particles, opts.modern ? render::kParticleGlow : 1.0f, {},
                                      opts.modern ? &frame_lighting : nullptr);
                if (weather_renderer)
                    weather_renderer->draw(*f, vp, camera.position, camera.forward(),
                                           2.0f / (static_cast<float>(std::max(1, width)) * proj[0][0]),
                                           weather.particles(), 1.0f,
                                           opts.modern ? render::kModernPrecipitation : render::kClassicPrecipitation);
                vk.gpu_mark(*f, "particles, fire, weather");
            };
            pipeline.record({opts.modern, zone_renderer->opaque_blends_background(),
                             zone_renderer->background_after_prepass(), zone_renderer->colour_after_opaque(), true},
                            {draw_background, depth, draw_zone, {}, actors, {}, snapshot, foliage, translucent,
                             effects, {}});
        }
        if (plate_ui && frame >= 3) {
            plate_ui->new_frame();
            const ImVec2 disp = ImGui::GetIO().DisplaySize;
            const glm::vec2 scale(disp.x / static_cast<float>(width), disp.y / static_cast<float>(height));
            const std::string name = "TEST PLATE 00", line = "(a second line)";
            if (test_plates.empty()) {
                app::ViewRays rays;
                const auto ao = camera.ao_view(width, height, draw_view.far_plane);
                rays.position = camera.position;
                rays.forward = camera.forward();
                rays.right = camera.right();
                rays.up = glm::cross(rays.right, rays.forward);
                rays.tan_half_x = ao.tan_half_x;
                rays.tan_half_y = ao.tan_half_y;
                rays.width = width;
                rays.height = height;
                rays.far_plane = draw_view.far_plane;
                const ImVec2 ns = ImGui::CalcTextSize(name.c_str()), ls = ImGui::CalcTextSize(line.c_str());
                const float bw = std::max(ns.x, ls.x) / scale.x, bh = ns.y * 2.0f / scale.y;
                test_plates = app::make_test_plates(*plate_collision, rays, 5, 3, bw, bh);
                static constexpr const char* kinds[] = {"front", "behind", "partial"};
                for (const auto& p : test_plates)
                    log::info("test plate {} {} {} {} {} {}", p.id, kinds[static_cast<int>(p.kind)],
                              static_cast<int>(p.top_middle.x - bw * 0.5f), static_cast<int>(p.top_middle.y),
                              static_cast<int>(p.top_middle.x + bw * 0.5f), static_cast<int>(p.top_middle.y + bh));
            }
            plate_layer->begin(*f, ImGui::GetBackgroundDrawList(), glm::vec4(0.0f, 0.0f, disp.x, disp.y), camera.near_plane,
                               draw_view.far_plane, ImGui::GetTime());
            for (const auto& tp : test_plates) {
                app::NameplateText plate;
                plate.pos = tp.top_middle * scale;
                plate.depth = tp.depth;
                plate.name = name;
                plate.lines = {line};
                plate.color = IM_COL32(255, 0, 255, 255);
                plate_layer->draw(plate);
            }
            plate_ui->render(*f);
        }
        if (ui_layer) ui_layer->render(*f);
        if (crowd && !crowd_waiting && (!opts.frames || frame >= timed_from)) crowd->count_hidden();
        const auto outcome = vk.end_frame(*f);
        if (opts.frames && frame >= timed_from && outcome.generated) ++generated_frames;
        // The frames read back since (a frame or two behind), from the timed ones on.
        if (vk.gpu_sections_serial() != gpu_serial) {
            gpu_serial = vk.gpu_sections_serial();
            if (opts.frames && frame >= timed_from + 2) {
                ++gpu_frames;
                for (const auto& s : vk.gpu_sections()) {
                    auto it = std::find_if(gpu_totals.begin(), gpu_totals.end(),
                                           [&](const auto& e) { return e.first == s.name; });
                    if (it == gpu_totals.end()) gpu_totals.emplace_back(s.name, s.ms);
                    else it->second += s.ms;
                }
            }
        }
        if (zone_renderer) drawn = zone_renderer->take_drawn();
    }
    return 0;
}

} // namespace hailstone::app::viewer
