// Scene submission through the renderer module API.
#include "app/client_app_internal.h"
#include "core/frame_sections.h"
#include "core/profile.h"
#include "core/worker_pool.h"
#include "game/zone_exits.h"
#include "render/daylight_fill.h"
#include "render/horizon.h"
#include "render/lighting_plus.h"
#include "render/portable_objects.h"
#include "render/sun_shadow_need.h"
#include "render/zone_build.h"

namespace hailstone::app::client_internal {

void ClientApp::update_zone_exits(bool in_game, const render::HorizonBuild* land) {
    if (in_game && zone_ && conn_ && ui_host_.zone_exits_zone == 0 && conn_->zone_id() != 0 &&
        !conn_->zone_points().empty()) {
        std::vector<game::ZonePointTarget> points;
        for (const auto& p : conn_->zone_points()) points.push_back({p.number, p.zone_id, p.x, p.y, p.z});
        const auto zid = static_cast<std::uint32_t>(conn_->zone_id());
        ui_host_.zone_exits.clear();
        if (land)
            exit_skyline_ = std::make_unique<render::HorizonSkyline>(land->skyline);
        for (const auto& g :
             game::collect_zone_exits(zone_->regions, zone_->bounds_min, zone_->bounds_max, points, zid)) {
            if (exit_skyline_)
                render::horizon_destination(*exit_skyline_, glm::vec2((g.lo + g.hi) * 0.5f),
                                            game::zone_short_name(g.zone_id));
            UiHost::ZoneExit e;
            e.zone_id = g.zone_id;
            for (int i = 0; i < 3; ++i) {
                e.lo[i] = g.lo[i];
                e.hi[i] = g.hi[i];
            }
            for (const auto& c : g.cells) e.cells.push_back({c.lo.x, c.lo.y, c.lo.z, c.hi.x, c.hi.y, c.hi.z});
            ui_host_.zone_exits.push_back(std::move(e));
        }
        ui_host_.zone_exits_zone = zid;
    }
}

// The sections are marked as record_scene marks Vulkan's (client_app_vulkan.cpp), so that /perf's "ImGui render"
// is the UI's alone with either renderer.
void ClientApp::draw_portable(const SceneFrame& input, render::FrameTarget& target, core::frame_sections::Lap& lap) {
    lap.begin("scene setup");
    const bool in_game = input.in_game, pre_game = input.pre_game;
    const float dt = input.dt, sky_hour = input.sky_hour, far_plane = input.view.far_plane;
    const double seconds = input.seconds;
    const bool show_sky = input.show_sky;
    if (portable_zone_) portable_zone_->set_scene_light(input.light);
    auto& draws = *target.draws;
    target.rings = nullptr;
    target.flora = nullptr;
    target.actors = nullptr;
    target.zone = nullptr;
    target.objects = nullptr;
    target.particles = nullptr;
    particle_frame_.clear();
    const auto size = target.size;
    // The level effects' cues are played by update_level_effects, on the actor emitters; without them, let them go.
    if (in_game && conn_ && !actor_emitters_) conn_->take_level_effect_cues();
    if (in_game) update_precipitation(dt, sky_hour);
    if (automation_) automation_->world_unavailable();
    const auto width = static_cast<int>(size.width), height = static_cast<int>(size.height);
    const render::rhi::Effects* passes = nullptr;
    lap.mark("scene setup");
    if (in_game || pre_game) {
        lap.begin("sky");
        const auto projection = render::scene_projection(camera_, width, height, far_plane);
        const auto vp = projection * camera_.view();
        if (show_sky && portable_sky_)
            portable_sky_->append(draws, projection, camera_.view(), sky_hour, seconds, weather_look_.storm,
                                  input.modern);
        lap.mark("sky", "zone draw");
        const auto zone_at = draws.size(); // where the zone's opaque runs go when the module draws it (rhi::Zone)
        const bool zone_runs = portable_zone_ && portable_zone_->draws_itself();
        if (portable_zone_)
            portable_zone_->append(draws, vp, camera_.position, static_cast<std::uint64_t>(seconds * 1000.0),
                                   input.modern ? render::ScenePass::Lit : render::ScenePass::Classic);
        lap.mark("zone draw");
        const render::HorizonSkyline* skyline = nullptr;
        glm::vec4 ring_haze(0.0f); // the modern lighting's (Vulkan's draw_target_ring reads frame_lighting_'s)
        render::Daylight lamp_sky; // the modern lighting's, as Vulkan's frame gives it the lamps' shadows
        render::DynamicShadowLights lamp_lights; // the lights that move, as the lighting's list has them
        // The modern lighting's, for the shaders written for the Vulkan renderer (the flora's and the characters').
        render::SceneLighting world_lighting{};
        const bool land_shows = in_game && input.modern && input.outdoor && horizon_hills_;
        // The land round the zone where the module draws the zone: as Vulkan's frame shows it, under an open sky or
        // none (not the planes' and Luclin's painted skies), with the sky's ranges from the same build.
        const int sky_index = portable_sky_ ? portable_sky_->sky_index() : 1;
        const bool distant = land_shows && (portable_horizon_ || sky_index == 1 || sky_index == 2 || sky_index == 4);
        if (portable_zone_) portable_zone_->set_distant(distant);
        const auto land = portable_zone_ ? portable_zone_->horizon_build() : nullptr;
        update_zone_exits(in_game, land.get());
        if (land && in_game && input.outdoor && horizon_hills_ && !assets::is_water_type(camera_region_))
            skyline = exit_skyline_ ? exit_skyline_.get() : &land->skyline;
        if (portable_horizon_ && distant && !assets::is_water_type(camera_region_)) {
            lap.begin("horizon");
            portable_horizon_->append(draws, vp, camera_.position, input.haze.length, weather_look_.storm);
            skyline = portable_horizon_->skyline();
            lap.mark("horizon");
        }
        lap.begin("objects draw");
        const auto instances = draws.size();
        if (grass_ && portable_flora_) {
            // The flora (render/portable_flora.h): the Vulkan renderer's plants and shaders, drawn by the module after
            // the opaque characters (below).
            update_flora_cover();
            portable_flora_->set_reach(flora_reach_);
            portable_flora_->set_density({static_cast<float>(grass_density_) / 100.0f, static_cast<float>(grass_density_far_) / 100.0f});
            portable_flora_->set_lawn_look(lawn_look_);
            portable_flora_->set_moss_height(static_cast<float>(grass_moss_height_) / 100.0f);
            portable_flora_->set_length(static_cast<float>(grass_length_) / 100.0f, static_cast<float>(grass_length_far_) / 100.0f);
            portable_flora_->set_slope_fade(static_cast<float>(grass_slope_fade_));
            portable_flora_->set_fade(grass_fade());
            portable_flora_->set_hide_covered(true);
            portable_flora_->set_counting(perf_ui_.open());
            portable_flora_->set_loading(zone_settling());
            portable_flora_->set_full_distance(static_cast<float>(grass_full_distance_));
            portable_flora_->set_far_start(static_cast<float>(grass_far_start_));
            portable_flora_->set_far_end(static_cast<float>(grass_far_end_));
            portable_flora_->set_tuning(lawn_tuning(grass_fine_));
            portable_flora_->set_player(in_game ? std::optional(feet_) : std::nullopt);
            portable_flora_->set_zoom(flora_zoom(in_game, dt), render::lawn_fill_view(-camera_.pitch, grass_fill_angle_));
            portable_flora_->set_distant(distant);
        }
        // With a module that draws them (rhi::Objects, finished below) the objects add no draws here.
        const bool object_parts = world_objects_ && world_objects_->portable_draws_itself();
        if (world_objects_) world_objects_->append(draws, vp, camera_.position, seconds, input.modern);
        moving_fires_.clear();
        if (input.modern && world_objects_) world_objects_->prepared_fires(moving_fires_);
        update_market_hidden(in_game);
        lap.mark("objects draw");
        // Where the characters go (rhi::Actors, drawn by the module): the target rings' depth copy and their place.
        const auto actors_begin = draws.size();
        const bool actors = portable_actors_ && (in_game || pre_game);
        if (actors) {
            const auto& world = pre_game ? *pre_game_world_ : conn_->world();
            portable_actors_->set_actor_clip(game::actor_clip_distance(actor_clip_plane_, far_plane));
            portable_actors_->set_hidden_spawns(&market_hidden_);
            portable_actors_->set_camera_view(camera_.view());
            update_head_look(in_game && !pre_game, dt);
            portable_actors_->set_head_look(head_look_targets(in_game && !pre_game));
            portable_actors_->set_camera_fade(update_camera_fade(in_game && !pre_game, dt));
            // As Vulkan's ActorRenderer: those within the shadow clip cast, and are posed for the sun out of view.
            const bool sun = input.modern && display_.scene_options().shadow_size > 0;
            portable_actors_->set_shadow_reach(camera_.position, game::shadow_clip_distance(shadow_clip_plane_), sun);
            portable_actors_->set_zone_lights(zone_ ? std::span<const assets::PointLight>(zone_->lights)
                                                    : std::span<const assets::PointLight>{});
            // Those out of view in a drawn lamp cache's reach are posed too, to cast into its live cube.
            const auto* lamp_renderer = display_.portable();
            const bool lamp_reach = input.modern && zone_ && lamp_renderer && lamp_renderer->draws_lamp_shadows() &&
                                    display_.scene_options().light_shadows > 0;
            portable_actors_->set_lamp_reach(lamp_reach ? point_shadows_.caster_reach(zone_->lights)
                                                        : render::PointShadowReach{});
            lap.begin("actors animate_spawns");
            portable_actors_->append(vp, camera_.position, world, pre_game ? pre_game_hidden_id() : hidden_spawn(),
                                     seconds, &lap);
            lap.begin("actors draw");
            portable_actors_->draws(draws, input.modern); // a module without rhi::Actors: skinned on the CPU
        }
        // Their first blended draw (the CPU path's; with rhi::Actors there are none): the rings' place.
        auto actors_blended = actors_begin;
        while (actors_blended < draws.size() && (draws[actors_blended].blend == render::rhi::Blend::Opaque ||
                                                  draws[actors_blended].blend == render::rhi::Blend::Cutout))
            ++actors_blended;
        lap.mark("actors draw", "attached particles step");
        emitter_view_proj_ = vp; // the actors' effects: whether each is in view
        update_scene_particles(dt, in_game, pre_game, camera_.position);
        lap.mark("attached particles step", "particles");
        if (zone_particles_) zone_particles_->append(draws, vp, camera_.view(), input.modern, &particle_frame_);
        update_night_life(in_game && input.modern, input.outdoor, sky_hour, seconds);
        if (night_life_) night_life_->append(draws, vp, camera_.view(), &particle_frame_);
        if (in_game && switch_particles_)
            switch_particles_->append(draws, vp, camera_.view(), input.modern, &particle_frame_);
        if (input.modern && portable_fire_) {
            // (inside "particles": the draws the module does not build itself, as Vulkan's lanes record them)
            const core::frame_sections::Timed timed("particles: fires");
            const auto& sources = environment_particle_density_ > 0.0f ? zone_fires_ : zone_mesh_fires_;
            std::span<const render::FireSource> fires = sources;
            if (!moving_fires_.empty()) {
                frame_fires_.assign(sources.begin(), sources.end());
                for (const auto& fire : moving_fires_) render::add_fire_sources(fire, frame_fires_);
                fires = frame_fires_;
            }
            // The water's reflection, where the module draws the zone and so the mirror (as PortableEffects::compose
            // will make it): the fires it takes too, though out of the camera's view.
            std::optional<render::PortableFx::Mirror> mirror;
            if (portable_zone_ && portable_zone_->draws_itself() && display_.scene_options().quality.reflections)
                if (const auto water = portable_zone_->water_height(vp, camera_.position))
                    mirror = render::PortableFx::Mirror{vp * render::water_reflection(*water), *water};
            portable_fire_->append_fires(draws, vp, camera_.position, fires, std::min(far_plane, 1500.0f),
                                         mirror ? &*mirror : nullptr);
        }
        if (input.modern && in_game && spell_bolts_) {
            const core::frame_sections::Timed timed("particles: spell bolts");
            spell_bolts_->append(draws, vp, camera_.position);
        }
        // The actors' own emitters and their items' glows (an M2 item's fire), placed on the bones just drawn.
        if (actor_emitters_) actor_emitters_->append(draws, vp, camera_.view(), input.modern, &particle_frame_);
        if (actor_glows_) actor_glows_->append(draws, vp, camera_.view(), input.modern, &particle_frame_);
        if (in_game && spell_particles_)
            spell_particles_->append(draws, vp, camera_.view(), input.modern, &particle_frame_);
        lap.mark("particles");
        if (in_game) {
            const auto proj = camera_.projection(width, height, far_plane);
            if (portable_weather_ && !weather_.particles().active().empty()) {
                lap.begin("weather");
                const float pixel = 2.0f / (static_cast<float>(width) * proj[0][0]);
                portable_weather_->append(draws, vp, camera_.position, camera_.forward(), pixel, weather_.particles(),
                                          1.0f + weather_look_.flash, lighting_mode_ == render::LightingMode::Modern
                                              ? render::kModernPrecipitation : render::kClassicPrecipitation,
                                          rain_bodies());
                lap.mark("weather");
            }
            // As the Vulkan frame's laps: the plates (with the nav overlay), then the bubbles and the text.
            lap.begin("nameplates");
            const auto view_proj = proj * camera_.view();
            if (ui_.visible()) {
                if (nav_ && nav_->overlay())
                    nav_->draw_overlay(ui_.world_draw_list(), view_proj,
                                       glm::vec4(view_area_.x, view_area_.y, view_area_.w, view_area_.h));
                draw_nameplates({}, view_proj, view_proj, size, far_plane, dt, seconds);
                lap.mark("nameplates", "text overlay");
                if (!chat_bubbles_.empty()) draw_chat_bubbles(view_proj, input.now);
                draw_group_indicators(view_proj);
                draw_text_overlay();
                draw_resume_banner();
            }
            set_pick_camera(width, height, proj, iso_reveal());
            lap.mark("text overlay");
            if (ui_.visible()) {
                lap.begin("box windows");
                draw_box_windows(); // (over the plates, under the display's own windows, as Vulkan draws them)
                lap.mark("box windows");
            }
        }
        // The sun cascades kept between frames, as Vulkan keeps them (render/shadows.h ShadowCascadeCache), with a
        // module that keeps its atlas; a classic frame draws them all afresh the next modern one. What stands in a
        // kept view is asked as Vulkan's SunShadows asks it: the characters posed above, the zone's moving and swaying
        // casters, and the objects placed above.
        {
            const auto* renderer = display_.portable();
            const bool keep = input.modern && renderer && renderer->keeps_shadows() &&
                              display_.scene_options().shadow_keep;
            const auto wind = render::wind_at(seconds, weather_look_.storm);
            auto* zone = portable_zone_.get();
            auto* characters = actors ? portable_actors_.get() : nullptr;
            auto* objects = world_objects_.get();
            portable_effects_.keep_shadows(
                keep, renderer ? renderer->shadow_epoch() : 0,
                [zone, characters, objects, wind, seconds](const render::Frustum& view) {
                    render::ShadowCasters out;
                    // The strongest motion counts: a character makes it busy, swaying plants alone keep its pace.
                    out.motion = characters && characters->casts_in(view) ? render::ShadowMotion::Busy
                                 : zone                                   ? zone->shadow_casters_move(view, wind)
                                                                          : render::ShadowMotion::None;
                    out.still = objects ? objects->portable_shadow_signature(view, seconds) : 0;
                    return out;
                });
            if (keep && portable_zone_ && portable_zone_->set_shadow_time(seconds)) portable_effects_.redraw_shadows();
        }
        if (input.modern && portable_zone_) {
            lap.begin("lighting and effects");
            const float ambient = static_cast<float>(ambient_light_) / 100.0f;
            auto sky = render::daylight(sky_hour, input.outdoor, moon_phase_, blood_moon_, ambient,
                                        static_cast<float>(baked_lamp_light_) / 100.0f);
            const auto fog = render::linear_color(input.view.fog_color);
            auto grade = render::color_grade(sky, input.outdoor, fog, weather_look_.storm);
            render::apply_storm(sky, weather_look_.storm);
            lamp_sky = sky;
            auto scene_light = input.light;
            scene_light.special_ambient *= ambient;
            auto lighting = scene_lighting(scene_light, sky, &lamp_lights);
            const bool under_water = in_game && assets::is_water_type(camera_region_);
            if (daylight_fill_ && input.outdoor && !under_water)
                render::apply_daylight_fill(lighting, sky.to_sun.z, weather_look_.storm);
            if (under_water)
                render::set_underwater(lighting, camera_.position, render::underwater_color(sky));
            else
                render::set_haze_linear(lighting, camera_.position, input.haze.length,
                    render::lightning_haze(input.haze.color * input.haze_scale, weather_look_.flash, weather_look_.storm));
            render::set_weather(lighting, weather_look_);
            ring_haze = lighting.haze;
            const auto& options = display_.scene_options();
            if (options.quality.world_light && options.color_grade) {
                auto probe_at = camera_.position;
                if (in_game) probe_at = feet_ + glm::vec3(0, 0, floor_offset_ + 3.0f);
                else if (pre_game_world_) {
                    const auto it = pre_game_world_->spawns.find(kModelPlayerId);
                    if (it != pre_game_world_->spawns.end()) probe_at = it->second.position + glm::vec3(0, 0, 3);
                }
                lighting.probe = probe_blend_.update(ambient_probe_.sample(probe_at), dt);
                world_detail_.update(lighting, ambient_probe_, camera_.position, options.quality, input.outdoor, dt);
                const auto mood = world_detail_.grade(glm::vec4(grade.tint, grade.saturation), fog);
                grade = {glm::vec3(mood), mood.w};
            }
            world_lighting = lighting;
            render::PortableSkyFrame atmosphere;
            if (show_sky && portable_sky_ && !(zone_ && render::horizon_open_below(zone_->name))) {
                atmosphere = {portable_sky_->sky_index(), volumetric_clouds_, sky_hour,
                              opts_.aurora >= 0.0f ? opts_.aurora : sky_clock_.aurora(seconds),
                              weather_look_.flash, far_plane, input.haze.length, skyline};
                sky = render::daylight(sky_hour, true, moon_phase_, blood_moon_);
                render::apply_storm(sky, weather_look_.storm);
            }
            atmosphere.far_plane = far_plane;
            atmosphere.shafts = input.outdoor && show_sky;
            if (const auto* module = display_.portable()) portable_effects_.set_atlas_max(module->shadow_atlas_max());
            portable_effects_.set_cloud_mask(!iso()); // as Vulkan's frame: not in the isometric camera
            atmosphere.edge_fog = edge_fog_ && input.outdoor && !under_water;
            portable_effects_.set_land(land);
            passes = portable_effects_.compose(draws, *portable_zone_, instances, camera_, projection, width, height, seconds,
                                               display_.scene_options(), lighting, grade, sky, weather_look_.storm,
                                               atmosphere, actors || zone_runs || object_parts,
                                               actors ? portable_actors_->faded_casters() : std::span<const render::rhi::Draw>{});
            portable_effects_.set_let_go(module_let_go_); // the run loop's (render/sun_shadow_need.h)
            lap.mark("lighting and effects");
        }
        // The module draws the rings as Vulkan does (render/target_ring.h). Modern lighting moved the draws: every
        // solid one first, so the rings go after them all, as Vulkan's go before its translucent pass.
        lap.begin("target rings");
        std::uint32_t world_end = static_cast<std::uint32_t>(actors_begin);
        std::uint32_t draw_at = static_cast<std::uint32_t>(actors_blended);
        if (passes) {
            draw_at = portable_effects_.blended_begin();
            world_end = std::min(portable_effects_.composed_before(actors_begin), draw_at);
        }
        target.rings = portable_target_rings(in_game, vp, far_plane, ring_haze, seconds, world_end, draw_at);
        lap.mark("target rings");
        const bool flora = grass_ && portable_flora_;
        const bool particle_streams = !particle_frame_.empty();
        if (flora || actors || zone_runs || object_parts || particle_streams) lap.begin("world finish");
        if (flora || actors || zone_runs || object_parts || particle_streams) {
            // The flora's and the characters' lighting block as the Vulkan frame fills it (client_app_vulkan.cpp):
            // the modern lighting with its wind, clock, shadows and marks; in the classic lighting the scene's one
            // light.
            if (input.modern) {
                world_lighting.wind = render::wind_at(seconds, weather_look_.storm);
                // The scene's pixels, not the window's: at a render scale below 1 the module draws the scene smaller
                // (the water reads its depth copy by gl_FragCoord times these terms).
                const auto scene_w = passes ? portable_effects_.scene_pixels(size.width) : size.width;
                const auto scene_h = passes ? portable_effects_.scene_pixels(size.height) : size.height;
                render::set_screen(world_lighting, camera_.near_plane, far_plane, scene_w, scene_h, seconds);
                if (auto* module = display_.portable(); module && module->dump_pending()) {
                    const auto& sc = world_lighting.screen;
                    module->dump_note(std::format("far plane {} scene {}x{} (window {}x{}) screen terms {} {} {} {}",
                                                  far_plane, scene_w, scene_h, size.width, size.height, sc.x, sc.y,
                                                  sc.z, sc.w));
                }
                portable_effects_.atlas_shadows(world_lighting);
                if (in_game && display_.scene_options().quality.world_fx) write_world_marks(world_lighting);
            } else {
                const float ambient = static_cast<float>(ambient_light_) / 100.0f;
                auto scene_light = input.light;
                scene_light.special_ambient *= ambient;
                world_lighting = scene_lighting(scene_light, render::daylight(sky_hour, input.outdoor, moon_phase_,
                                                                              blood_moon_, ambient));
                world_lighting.camera = glm::vec4(camera_.position, 1.0f);
            }
            const game::IsoReveal reveal = iso_reveal();
            world_lighting.reveal_origin = reveal.origin;
            world_lighting.reveal_axis = reveal.axis;
            world_lighting.reveal_shape = reveal.shape;
            world_lighting.reveal_roof = reveal.roof;
        }
        // The zone lights' shadows (render/lamp_shadow_plan.h), where the module draws them and the zone: as Vulkan's
        // frame plans them, the cubes of the zone drawn into the module's map, and the entries every reader takes.
        auto* lamp_module = display_.portable();
        const bool lamp_shadows = passes && input.modern && zone_runs && zone_ && lamp_module &&
                                  lamp_module->draws_lamp_shadows();
        const auto lamp_ms = static_cast<std::uint64_t>(std::max(0.0, seconds) * 1000.0);
        settle_frame_.shadow_builds = 0;
        if (lamp_shadows) {
            lap.begin("plan point shadows");
            const auto& options = display_.scene_options();
            // A lamp goes live with a character or a placed object in its reach, as Vulkan's apply_point_shadows; the
            // lights that move get their cubes while their sphere touches the module's view (vp: conventional depth,
            // so point_shadow_in_view leaves out its near plane where Vulkan's leaves out the far; a sphere wholly
            // past the far plane lights no pixel either, so the test is as sound).
            // Placed objects are not tested against the cache's occluder, as with Vulkan.
            const auto movers = [&](const glm::vec3& light, float radius, std::span<const float> occluder) {
                return (actors && portable_actors_->in_lamp_reach(light, radius, occluder)) ||
                       (object_parts && world_objects_->portable_in_lamp_reach(light, radius));
            };
            // A cache read back since the last frame becomes its occluder (Vulkan's draw_point_shadows).
            if (const auto read = lamp_module->take_lamp_read())
                lamp_plan_.read_back(point_shadows_, read->tag, read->size, read->texels);
            // Behind the loading screen every cube draws its six faces a frame, so loading does not wait longer; the
            // cover waits for the cubes under way, as Vulkan's (app/zone_settle.h).
            point_shadows_.set_all_faces_per_frame(zone_settling());
            lamp_plan_.plan(point_shadows_, options.light_shadows, std::clamp(options.light_shadow_size, 128u, 1024u),
                            lamp_module->shadow_epoch(), zone_->lights, camera_.position, dt, lamp_sky, lamp_ms,
                            world_lighting, movers, lamp_lights, &vp);
            portable_effects_.set_lamp_map(lamp_plan_.size(), lamp_plan_.map_cubes(), lamp_plan_.copies());
            settle_frame_.shadow_builds = lamp_plan_.new_cubes();
            if (const auto& ask = lamp_plan_.read_ask()) lamp_module->ask_lamp_read(ask->cube, ask->tag);
            lap.mark("plan point shadows");
        }
        // Behind the loading screen, what the zone may draw later is made now (rhi::Effects::warm): its first frame in
        // play would otherwise make it, 2 to 3 ms (the reflection's targets and pipelines, the shadows' pipelines).
        if (passes) {
            const auto& options = display_.scene_options();
            const bool zone_light = render::scene_target_use(options).zone_light && lamp_module &&
                                    lamp_module->shades_coarse() && options.msaa <= 1;
            portable_effects_.set_warm(
                render::module_warm(screen_ == Screen::Loading || zone_settling(), input.modern, input.outdoor,
                                    portable_zone_ ? portable_zone_->has_water() : std::nullopt,
                                    options.quality.reflections, options.shadow_size > 0, lamp_shadows, zone_light),
                options.shadow_size);
        }
        const bool materials = input.modern && display_.scene_options().quality.materials;
        // What goes through the renderer (not made for several threads) first, here: the flora's pushers and the
        // objects' light grid. Then the flora, the characters, the zone and the objects are planned at once on the
        // workers, as the Vulkan frame records them in its lanes: each reads the lighting, the cascades and the mirror
        // and writes only its own state and its own field of the frame.
        if (flora) {
            update_flora_pushers(in_game);
            portable_flora_->set_pushers(flora_pushers_);
        }
        if (object_parts)
            world_objects_->set_portable_zone_lights(
                zone_ ? std::span<const assets::PointLight>(zone_->lights) : std::span<const assets::PointLight>{});
        render::ActorScene actor_scene;
        if (actors) {
            // The characters (render/portable_actors.h): the opaque ones after the world, the rest after the flora.
            actor_scene.lighting = &world_lighting;
            actor_scene.view = input.view;
            actor_scene.opaque_at = world_end;
            actor_scene.translucent_at = draw_at;
            if (passes) {
                actor_scene.cascades = portable_effects_.shadow_views();
                actor_scene.mirror = portable_effects_.mirror_view();
            }
            actor_scene.lamps = display_.scene_options().actor_lamps;
            actor_scene.dye_boost = dye_boost_;
            actor_scene.materials = materials;
            if (lamp_shadows) {
                actor_scene.lamp_shadows = lamp_plan_.entries();
                actor_scene.lamp_shadowed = lamp_plan_.shadowed();
                actor_scene.lamp_live = lamp_plan_.live();
            }
        }
        render::PortableZoneScene zone_scene;
        if (zone_runs) {
            // The zone (render/portable_zone.h): its opaque runs where its draws would have gone, before the
            // characters; its translucent ones with the characters', after them.
            zone_scene.lighting = &world_lighting;
            zone_scene.view_proj = vp;
            zone_scene.eye = camera_.position;
            zone_scene.seconds = seconds;
            zone_scene.view = input.view;
            zone_scene.modern = input.modern;
            zone_scene.opaque_at =
                passes ? portable_effects_.composed_before(zone_at) : static_cast<std::uint32_t>(zone_at);
            zone_scene.translucent_at = draw_at;
            if (passes) {
                zone_scene.cascades = portable_effects_.shadow_views();
                zone_scene.mirror = portable_effects_.mirror_view();
            }
            const auto& options = display_.scene_options();
            zone_scene.materials = materials;
            zone_scene.atmosphere = input.modern && options.quality.atmosphere;
            zone_scene.reflections = input.modern && options.quality.reflections;
            zone_scene.cloud_shadows = zone_scene.atmosphere && volumetric_clouds_ && show_sky;
            zone_scene.relief = relief_;
            zone_scene.hide_flames = input.modern && portable_fire_ != nullptr; // the fire renderer draws them
            zone_scene.lod_scale = std::clamp(static_cast<float>(tree_detail_) / 100.0f, 0.25f, 4.0f);
            zone_scene.height = passes ? portable_effects_.scene_pixels(size.height) : size.height;
            zone_scene.classic_smooth = lighting_mode_ == render::LightingMode::SmoothClassic;
            zone_scene.depth_prepass = options.depth_prepass;
            // Coarse Lamp Light, where the module shades at a coarse rate (rhi::kShadesCoarse) and with one sample.
            zone_scene.zone_light = options.zone_light;
            const auto* zone_module = display_.portable();
            zone_scene.shades_coarse = zone_module && zone_module->shades_coarse();
            zone_scene.samples = std::max(options.msaa, 1u);
            zone_scene.width = passes ? portable_effects_.scene_pixels(size.width) : size.width;
            zone_scene.zone_light_force = zone_light_force_;
            if (lamp_shadows) {
                zone_scene.lamp_cubes = lamp_plan_.cubes();
                zone_scene.lamp_live = lamp_plan_.live();
                zone_scene.lamp_shadows = lamp_plan_.entries();
            }
        }
        render::PortableObjectsScene object_scene;
        if (object_parts) {
            // The world's objects (render/portable_objects.h): their opaque parts with the world's, after the zone's
            // and before the characters'; their blended and additive ones after the flora, before the characters'.
            object_scene.lighting = &world_lighting;
            object_scene.view_proj = vp;
            object_scene.eye = camera_.position;
            object_scene.seconds = seconds;
            object_scene.view = input.view;
            object_scene.brightness = input.brightness;
            object_scene.hide_flames = input.modern && portable_fire_ != nullptr; // the fire renderer draws them
            object_scene.reflections = input.modern && display_.scene_options().quality.reflections;
            object_scene.opaque_at = world_end;
            object_scene.translucent_at = draw_at;
            if (passes) {
                object_scene.cascades = portable_effects_.shadow_views();
                object_scene.mirror = portable_effects_.mirror_view();
            }
            if (lamp_shadows) {
                object_scene.lamp_shadows = lamp_plan_.entries();
                object_scene.lamp_live = lamp_plan_.live();
            }
        }
        // The particle layers' streams (rhi::Particles), each where its draws would have gone: among the blended draws
        // once the modern lighting has put every solid one first. The modern stream only in a frame drawn the modern
        // way (with the effects); the zone's lamps light it as Vulkan's. Built beside the others, as Vulkan's lanes
        // build each layer's: what goes through the renderer (each layer's texture table) and the lamps' strength
        // first, here.
        const render::SceneLighting* particle_light = passes ? &world_lighting : nullptr;
        const render::ParticleLampGrid* particle_lamps = nullptr;
        if (particle_streams) {
            particle_frame_.prepare();
            if (particle_light && portable_zone_) particle_lamps = portable_zone_->particle_lamps(world_lighting.vision.w);
        }
        enum class Plan : std::uint8_t { Flora, Actors, Zone, Objects, Particles };
        std::array<Plan, 5> plans{};
        std::size_t plan_count = 0;
        // The particles first: the longest job most frames, with the grass.
        if (particle_streams) plans[plan_count++] = Plan::Particles;
        if (flora) plans[plan_count++] = Plan::Flora;
        if (actors) plans[plan_count++] = Plan::Actors;
        if (zone_runs) plans[plan_count++] = Plan::Zone;
        if (object_parts) plans[plan_count++] = Plan::Objects;
        core::parallel_for(plan_count, 1, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                switch (plans[i]) {
                case Plan::Flora: {
                    const core::profile::Zone zone("flora draw");
                    target.flora =
                        portable_flora_->build(vp, camera_.position, seconds, world_lighting, input.modern, materials);
                    break;
                }
                case Plan::Actors: {
                    const core::profile::Zone zone("actors finish");
                    target.actors = portable_actors_->finish(actor_scene);
                    break;
                }
                case Plan::Zone: {
                    const core::profile::Zone zone("zone finish");
                    target.zone = portable_zone_->finish(zone_scene);
                    break;
                }
                case Plan::Objects: {
                    const core::profile::Zone zone("objects finish");
                    target.objects = world_objects_->finish_portable(object_scene);
                    break;
                }
                case Plan::Particles: {
                    const core::profile::Zone zone("particles build");
                    target.particles = particle_frame_.build(
                        particle_light, particle_light ? render::kParticleGlow : 1.0f, particle_lamps,
                        [&](std::size_t at) {
                            return passes ? std::max(portable_effects_.composed_index(at),
                                                     portable_effects_.blended_begin())
                                          : static_cast<std::uint32_t>(at);
                        });
                    break;
                }
                }
            }
        });
        // The cubes the zone planned are drawn this frame: their shadows show from the next (a frame not drawn
        // changes the renderer's shadow epoch, and every cube is drawn again).
        if (lamp_shadows && target.zone)
            lamp_plan_.built(point_shadows_, portable_zone_->lamp_cutouts(), portable_zone_->lamp_moving());
        if (flora) portable_flora_->set_draw_at(draw_at); // with the rings: after the opaque characters
        if (plan_count) lap.mark("world finish");
    }
    lap.begin("scene other");
    target.effects = passes;
    if (in_game || pre_game) {
        const auto color = input.view.fog_color;
        target.clear[0] = color.x;
        target.clear[1] = color.y;
        target.clear[2] = color.z;
    }
    lap.mark("scene other");
}

} // namespace hailstone::app::client_internal
