// Full Vulkan scene recording, including the shadow, reflection and post-processing passes.
#include "app/client_app_internal.h"

#include "core/frame_sections.h"
#include "game/visual_surface_patch.h"
#include "render/culling.h"
#include "render/ground_shade.h"
#include "render/particle_renderer.h"
#include "render/scene_device.h"
#include "render/daylight_fill.h"
#include "render/device_recovery.h"
#include "render/vk_util.h"

namespace hailstone::app::client_internal {

void ClientApp::record_scene(const SceneFrame& input, render::FrameInfo& target, core::frame_sections::Lap& lap) {
    auto& vk_ = render::SceneBindings::context(display_);
    if (zone_renderer_) vk_.set_water_copy(zone_renderer_->has_water()); // no water: no copy of the opaque scene
    auto* f = &target;
    const bool in_game = input.in_game, pre_game = input.pre_game;
    const auto now = input.now;
    const float dt = input.dt, sky_hour = input.sky_hour;
    const double t = input.seconds;
    const bool outdoor = input.outdoor, modern = input.modern;
    const auto& lit = input.view;
    const auto& haze = input.haze;
    const float brightness = input.brightness, haze_scale = input.haze_scale;
    glm::vec4 horizon_haze(0.0f); // the sky's blend into the haze (render::SkyFrame)
    std::optional<render::ZoneFogView> zone_fog; // the fog past the zone's edge this frame (render/zone_fog.h)
    // The last of Prepare after Begin frame (PerfUi::mark adds up): recording starts here.
    perf_ui_.mark(FramePhase::Prepare);
    if (!in_game && automation_) automation_->world_unavailable();
    const bool scene = in_game || pre_game; // the world drawn: the zone, or character select's scene
    // OP_CameraEffect's shake (game/camera_shake.h) for the image being drawn: the original adds it to the camera
    // it renders with (@0x796dd0), never to the game camera. It is taken off again before picking.
    const glm::vec3 unshaken_camera = camera_.position;
    // Hailstone's Screen Effects (game/accessibility.h) scales the shake and the lightning's flash.
    const int screen_effects = accessibility_.screen_effects;
    if (in_game && conn_)
        camera_.position = game::scaled_shake(
            camera_.position,
            conn_->camera_shake().offset(camera_.position, static_cast<std::uint32_t>(net::GameConnection::now_ms())),
            screen_effects);
    if (in_game) update_precipitation(dt, sky_hour);
    const int width = static_cast<int>(f->extent.width), height = static_cast<int>(f->extent.height);
    const glm::mat4 plain_proj = camera_.projection(width, height, lit.far_plane);
    const glm::mat4 plain_vp = plain_proj * camera_.view();
    const game::IsoReveal reveal = scene ? iso_reveal() : game::IsoReveal{};
    // The modern lighting's water with the camera in it (render::set_underwater), lit by the open sky's daylight.
    const bool under_water = in_game && modern && assets::is_water_type(camera_region_);
    if (under_water) haze_blend_.reset(); // out of the water the haze is there at once
    glm::vec3 water_color(0.0f);
    if (under_water) {
        render::Daylight above = render::daylight(sky_hour, outdoor, moon_phase_, blood_moon_);
        render::apply_storm(above, weather_look_.storm);
        water_color = render::underwater_color(above);
    }
    const auto prepare_lighting = [&] {
        if (scene) {
            // The lighting, and the sun's shadow cascades, come before the scene.
            {
                auto scene_light = input.light;
                // Less fill light (display.ambient_light; Hailstone's own, the modern lighting only): the special
                // ambient (the zone's global ambient and the vision floor's grey), here so the zone, which takes it
                // from set_scene_light, and the characters (scene_lighting) lose it alike.
                if (modern && ambient_light_ < 100)
                    scene_light.special_ambient *= static_cast<float>(ambient_light_) / 100.0f;
                if (zone_renderer_) {
                    zone_renderer_->set_scene_light(scene_light);
                    zone_renderer_->stream_textures(*f, camera_.position);
                    zone_renderer_->set_classic_smooth(lighting_mode_ == render::LightingMode::SmoothClassic);
                }
                // The zone objects that play their own animation, drawn where the zone's animation clock has them now.
                if (zone_renderer_) {
                    const auto animation_time=zone_animation_ms(static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_time_).count()));
                    zone_renderer_->set_animation_time(animation_time);
                    if (zone_renderer_->set_shadow_time(t)) sun_shadows_->invalidate();
                    if(animated_objects_)animated_objects_->set_visual_time(animation_time);
                }
                render::Daylight sky;
                if (modern) {
                    sky = render::daylight(sky_hour, outdoor, moon_phase_, blood_moon_,
                                           static_cast<float>(ambient_light_) / 100.0f,
                                           static_cast<float>(baked_lamp_light_) / 100.0f);
                    render::apply_storm(sky, weather_look_.storm);
                    sky.sky += glm::vec3(weather_look_.flash * 1.5f);
                }
                const bool shadows = modern && vk_.shadows_enabled() && zone_renderer_ && sky.light != glm::vec3(0.0f);
                const bool light_shadows = modern && zone_ && zone_renderer_ && vk_.point_shadow_slots() > 0;
                // Animate first. Particle attachments can read their current bones on demand even when the
                // resulting light list leaves an offscreen actor out of the GPU poses.
                auto upload = render::make_scene_resource<render::UploadBatch>(vk_);
                auto& actor_upload = *upload;
                if (actor_renderer_) {
                    lap.begin("actors animate_spawns");
                    // The actor clip uses the original Yon even with the modern lighting's longer view.
                    actor_renderer_->set_actor_clip(game::actor_clip_distance(actor_clip_plane_, view_.far_plane));
                    actor_renderer_->set_dye_boost(dye_boost_);
                    update_market_hidden(in_game);
                    actor_renderer_->set_hidden_spawns(&market_hidden_);
                    actor_renderer_->set_shadow_reach(camera_.position, game::shadow_clip_distance(shadow_clip_plane_));
                    actor_renderer_->set_camera_view(camera_.view());
                    update_head_look(in_game && !pre_game, dt);
                    actor_renderer_->set_head_look(head_look_targets(in_game && !pre_game));
                    actor_renderer_->set_camera_fade(update_camera_fade(in_game && !pre_game, dt));
                    std::optional<render::ActorRenderer::SpawnPreview> housing_preview;
                    if (!pre_game && conn_ && conn_->placement().active()) {
                        const auto& placement = conn_->placement();
                        if (const auto id = placement.npc_spawn_id())
                            housing_preview = render::ActorRenderer::SpawnPreview{
                                *id, game::placed_world_position(placement.ghost()), placement.ghost().heading};
                    }
                    actor_renderer_->animate_spawns(actor_upload, camera_.position, pre_game ? *pre_game_world_ : conn_->world(),
                                                    pre_game ? pre_game_hidden_id() : hidden_spawn(), dt,
                                                    housing_preview ? &*housing_preview : nullptr);
                    lap.mark("actors animate_spawns");
                }
                lap.begin("objects prepare");
                // Use this frame's door and ground-object transforms for both illumination and drawing.
                if (world_objects_) world_objects_->prepare(*f, &plain_vp);
                lap.mark("objects prepare", "attached particles step");

                emitter_view_proj_ = plain_vp;
                // The emitters see the game camera: the shake is only in the image.
                update_scene_particles(dt, in_game, pre_game, unshaken_camera);
                lap.mark("attached particles step");
                render::ObjectRenderer* objects = world_objects_ ? world_objects_->renderer() : nullptr;
                moving_fires_.clear();
                if (modern && objects) objects->prepared_fires(moving_fires_);

                // Modern or classic (/lighting, display.lighting): the same scene light for every renderer.
                update_night_life(in_game && modern, outdoor, sky_hour, t);
                render::DynamicShadowLights moving_lights;
                render::SceneLighting lighting = scene_lighting(scene_light, sky, &moving_lights);
                std::vector<std::uint32_t> point_builds;
                if (light_shadows) {
                    vk_.services().sync_point_shadows(point_shadows_, vk_);
                    point_shadows_.set_dynamic(moving_lights, camera_.position);
                    point_builds = point_shadows_.update(zone_->lights, camera_.position, dt, sky);
                }
                if (actor_renderer_) {
                    lap.begin("actors prepare_spawns");
                    const auto reach = light_shadows && !shadows ? point_shadows_.caster_reach(zone_->lights)
                                                                 : render::PointShadowReach{};
                    actor_renderer_->set_pose_view(plain_vp, shadows, reach);
                    actor_renderer_->pose_spawns(*f, actor_upload, /*defer_lighting=*/true);
                    lap.mark("actors prepare_spawns");
                }
                lap.begin("plan point shadows");
                // The isometric camera's cut through what stands in front of the player (game/iso_occlusion.h).
                lighting.reveal_origin = reveal.origin;
                lighting.reveal_axis = reveal.axis;
                lighting.reveal_shape = reveal.shape;
                lighting.reveal_roof = reveal.roof;
                if (shadows) {
                    // The isometric camera's cascades start a little short of the player, not at the lens.
                    render::ShadowCamera shadow_view = camera_.shadow_camera(width, height);
                    shadow_view.jitter_ndc = vk_.projection_jitter();
                    float shadow_distance = render::kShadowDistance;
                    if (iso()) {
                        shadow_view.near_plane = game::iso_shadow_near(iso_focus_distance_, shadow_view.near_plane);
                        shadow_distance += iso_focus_distance_;
                    }
                    // The cascades that changed (render/sun_shadow_pass.h).
                    sun_shadows_->plan(
                        vk_, shadow_view, glm::vec3(lighting.to_light), std::min(shadow_distance, lit.far_plane),
                        *zone_renderer_, actor_renderer_.get(), objects, render::wind_at(t, weather_look_.storm),
                        dt, lighting);
                } else {
                    sun_shadows_->invalidate();
                }
                // Under the rain or snow, the zone seen from above: what is covered stays dry (render/cover_map.h).
                const bool covering = modern && outdoor && vk_.shadows_enabled() && zone_renderer_ &&
                                      weather_look_.needs_cover(weather_.precipitation());
                // The water surfaces seen from above: what lies under them (render/cover_map.h, the caustics and the
                // shafts under water).
                const bool watering = modern && vk_.shadows_enabled() && zone_renderer_ && zone_renderer_->has_water();
                if (covering || watering) {
                    cover_ = render::fit_cover_map(camera_.position, vk_.shadow_size());
                    render::set_cover(lighting, cover_, covering, watering);
                }
                {
                    // The light of the place the player stands in, for the characters (and in the modern mode the
                    // doors) round them, in either mode; before the game, of the place the model stands in.
                    glm::vec3 probe_at = camera_.position;
                    if (in_game) probe_at = feet_ + glm::vec3(0.0f, 0.0f, floor_offset_ + 3.0f);
                    else if (pre_game)
                        if (auto it = pre_game_world_->spawns.find(kModelPlayerId); it != pre_game_world_->spawns.end())
                            probe_at = it->second.position + glm::vec3(0.0f, 0.0f, 3.0f);
                    lighting.probe = probe_blend_.update(ambient_probe_.sample(probe_at), dt);
                }
                if (modern) {
                    if (daylight_fill_ && outdoor && !under_water)
                        render::apply_daylight_fill(lighting, sky.to_sun.z, weather_look_.storm);
                    lighting.wind = render::wind_at(t, weather_look_.storm);
                    // A storm closes the distance in; under water, the water does.
                    if (under_water)
                        render::set_underwater(lighting, camera_.position, water_color);
                    else
                        render::set_haze_linear(lighting, camera_.position, haze.length,
                                                render::lightning_haze(haze.color * haze_scale, weather_look_.flash,
                                                                       weather_look_.storm));
                    render::set_screen(lighting, camera_.ao_view(width, height, lit.far_plane).near_plane, lit.far_plane,
                                       f->extent.width, f->extent.height, t);
                    render::set_weather(lighting, weather_look_);
                    const auto& quality = vk_.scene_options().quality;
                    world_detail_.update(lighting, ambient_probe_, camera_.position, quality, outdoor, dt);
                    if (quality.world_fx && in_game) write_world_marks(lighting);
                    // A zone floating in the sky keeps its painted sky below the horizon (render::horizon_open_below).
                    if (!(zone_ && render::horizon_open_below(zone_->name)))
                        horizon_haze = glm::vec4(glm::vec3(lighting.haze_color), 1.0f);
                    // The fog past the zone's edge: outdoors, in the open air, in the haze's colour and sun glow.
                    if (edge_fog_ && outdoor && !under_water) {
                        zone_fog = render::zone_fog_view(zone_fog_field_, camera_.view(), camera_.position, lighting, t);
                    }
                }
                // The flames: the zone's, then the doors' and objects' as they stand (the modern lighting's own).
                if (zone_renderer_) zone_renderer_->set_hide_flames(modern);
                if (objects) objects->set_hide_flames(modern);
                frame_fire_list_ = {};
                if (modern) {
                    // The zone's list as it is, copied only when the doors and objects add theirs.
                    const auto& zone_list = environment_particle_density_ > 0.0f ? zone_fires_ : zone_mesh_fires_;
                    frame_fire_list_ = zone_list;
                    if (!moving_fires_.empty()) {
                        frame_fires_.assign(zone_list.begin(), zone_list.end());
                        for (const auto& fire : moving_fires_) render::add_fire_sources(fire, frame_fires_);
                        frame_fire_list_ = frame_fires_;
                    }
                }
                if (light_shadows)
                    vk_.services().apply_point_shadows(point_shadows_, vk_, zone_->lights, camera_.position,
                                                actor_renderer_.get(), lighting, objects,
                                                zone_renderer_->shadow_texture_ms());
                lap.mark("plan point shadows");
                settle_frame_.shadow_builds = point_builds.size();
                // Behind the loading screen every cube draws its six faces a frame, so loading does not wait longer.
                point_shadows_.set_all_faces_per_frame(zone_settling());
                vk_.gpu_mark(*f, "frame start, uploads"); // as the zone viewer's: "ray lighting" is timed alone
                if (zone_renderer_) {
                    zone_renderer_->update_ray_light(*f, lighting);
                    zone_renderer_->set_lighting(lighting);
                    if (vk_.caps().tile_memory && lighting.params.z >= 8) {
                        const auto light_view = render::jittered(plain_proj, vk_.projection_jitter()) * camera_.view();
                        zone_renderer_->share_light_grid(*f, &light_view);
                    } else {
                        zone_renderer_->share_light_grid(*f);
                    }
                    zone_renderer_->set_depth_prepass(vk_.scene_options().depth_prepass);
                    zone_renderer_->set_light_force(zone_light_force_);
                    zone_renderer_->set_lod_scale(static_cast<float>(tree_detail_) / 100.0f);
                    zone_renderer_->set_relief(relief_);
                }
                update_zone_exits(in_game, zone_renderer_ ? zone_renderer_->horizon_build().get() : nullptr);
                frame_lighting_ = lighting;
                if (actor_renderer_) {
                    actor_renderer_->set_lighting(lighting);
                    actor_renderer_->set_time(t);
                    actor_renderer_->upload_lighting(*f);
                }
                if (world_objects_) {
                    world_objects_->set_lighting(lighting);
                    world_objects_->set_time(t); // the zone renderer's clock: flames on doors flicker in step
                }
                // Each map only when what it shows has changed: its view, the zone, the doors and objects in it, the
                // plants swaying in it (render/cover_map.h). Its layer keeps its depths meanwhile.
                const bool draw_cover = render::cover_map_stale(
                    cover_state_, covering, cover_,
                    render::cover_contents(covering ? zone_renderer_->id() : 0, vk_.shadow_generation(),
                                           covering && objects ? objects->cover_signature() : 0),
                    covering && zone_renderer_->map_moves(render::kCoverLayer));
                const bool draw_water = render::cover_map_stale(
                    water_state_, watering, cover_,
                    render::cover_contents(watering ? zone_renderer_->id() : 0, vk_.shadow_generation(), 0),
                    watering && zone_renderer_->map_moves(render::kWaterLayer));
                vk_.services().record_shadow_maps(vk_, *f, shadow_recorder_.get(), parallel_record_, zone_renderer_.get(),
                                           actor_renderer_.get(), objects, shadows ? &sun_shadows_->work() : nullptr,
                                           draw_cover, draw_water, &lap);
                cover_drawn_ = covering;
                lap.begin("draw point shadows");
                vk_.gpu_pass(*f, "light shadows");
                if (light_shadows)
                    vk_.services().draw_point_shadows(vk_, *f, point_shadows_, zone_->lights, point_builds, *zone_renderer_,
                                               actor_renderer_.get(), objects,
                                               render::jittered(plain_proj, vk_.projection_jitter()) * camera_.view());
                lap.mark("draw point shadows");
                vk_.gpu_mark(*f, "light shadows");
            }
        }
    };
    const auto prepare_previews = [&] {
        lap.begin("item preview record");
        vk_.gpu_pass(*f, "item previews, browser");
        for (auto& slot : previews_)
            if (slot.view) slot.view->record(*f); // the item previews' own passes (their images)
        if (web_textures_) { // the browser tabs' changes; without a browser, only the retired textures reaped
            if (browser_) web_textures_->record(*f, *browser_);
            else web_textures_->collect();
        }
        lap.mark("item preview record");
        vk_.gpu_mark(*f, "item previews, browser");
    };
    render::SkyFrame sky_frame{};
    bool clouds_after_depth = false; // marched after the zone's pre-pass, where it leaves sky
    const bool sky_drawn = scene && sky_renderer_ && input.show_sky;
    render::SceneRecorder& rec = *scene_recorder_;
    const auto prepare_sky = [&] {
        // The sky this frame. The sky is drawn while SetFog leaves CDisplay +0x2d38 set (cleared under water, in lava
        // and with fog ending before 101).
        sky_frame = render::SkyFrame{sky_hour, t, horizon_haze};
        vk_.gpu_pass(*f, "sky prepare (clouds)");
        if (sky_drawn && modern) {
            // The open sky's daylight under this weather, for the sky and its clouds.
            render::Daylight sky_day = render::daylight(sky_hour, true, moon_phase_, blood_moon_);
            render::apply_storm(sky_day, weather_look_.storm);
            // Not over a zone floating in the sky: its painted dome has its clouds below (render::horizon_open_below).
            sky_frame.atmosphere = !(zone_ && render::horizon_open_below(zone_->name));
            sky_frame.mirror_below = !sky_frame.atmosphere;
            if (in_game && outdoor && horizon_hills_ && !under_water && zone_renderer_ && zone_renderer_->horizon_build()) {
                sky_frame.skyline = exit_skyline_ ? exit_skyline_.get() : &zone_renderer_->horizon_build()->skyline;
                sky_frame.eye = camera_.position;
                sky_frame.haze_length = haze.length;
            }
            sky_frame.to_sun = sky_day.to_sun;
            sky_frame.to_moon = sky_day.to_moon;
            sky_frame.blood_moon = sky_day.blood_moon;
            sky_frame.aurora = opts_.aurora >= 0.0f ? opts_.aurora : sky_clock_.aurora(t);
            sky_frame.cloud_light = render::cloud_light(sky_day) + glm::vec3(weather_look_.flash);
            sky_frame.storm = weather_look_.storm;
            sky_frame.flash = weather_look_.flash;
            sky_frame.volumetric_clouds = volumetric_clouds_;
            sky_frame.to_light = sky_day.to_light;
            sky_frame.light = sky_day.light;
            sky_frame.sky_light = sky_day.sky;
            // Its volumetric clouds are marched through the plain view (a compute pass): after the zone's pre-pass
            // where that can tell where sky shows, else before the scene begins.
            // The renderer's own answer on the pre-pass: one of the two holds exactly when it draws.
            const bool prepass_drawn = zone_renderer_ && (zone_renderer_->colour_after_opaque() ||
                                                          zone_renderer_->background_after_prepass());
            clouds_after_depth = render::cloud_mask_usable(
                prepass_drawn && !iso(), static_cast<std::uint32_t>(vk_.depth_proof_samples()),
                vk_.scene_options().quality.atmosphere);
            sky_renderer_->prepare(*f, camera_.projection(width, height, lit.far_plane), camera_.view(), sky_frame,
                                   clouds_after_depth);
        }
        vk_.gpu_mark(*f, "sky prepare (clouds)"); // as the zone viewer's
    };
    // The same jittered view drives reflections, the water snapshot and the scene's draws.
    const glm::mat4 proj = render::jittered(plain_proj, vk_.projection_jitter());
    const glm::mat4 vp = proj * camera_.view();
    const auto prepare_reflection = [&] {
        // The temporal upscaler follows the plain camera (render/temporal.h); begin_scene hands it to the scene's
        // shaders for their own motion, so it is given first.
        if (scene) vk_.set_temporal_view(camera_.view(), camera_.projection(width, height, lit.far_plane));
        // The scene's draws go into secondary command buffers recorded on the workers (SceneRecorder), or inline.
        // While it records in parallel, the laps below (frame_sections) time only the queuing ("... queued"); the
        // recording itself is in "scene record (opaque)" and "scene record".
        if (scene && modern && zone_renderer_) {
            // The flames burn in the water's reflection too (the list prepare_lighting chose).
            const auto fires_in_mirror = [&](const render::FrameInfo& fr, const glm::mat4& mirrored,
                                             float water_height) {
                if (fire_renderer_)
                    fire_renderer_->draw_reflection(fr, mirrored, camera_.position, t, frame_fire_list_,
                                                    frame_lighting_, water_height, std::min(lit.far_plane, 1500.0f),
                                                    render::kParticleGlow);
            };
            zone_renderer_->prepare_reflection(*f, vp,
                                               camera_.position, sky_drawn ? sky_renderer_->cloud_shade() : VkDescriptorImageInfo{},
                                               actor_renderer_.get(), world_objects_ ? world_objects_->renderer() : nullptr,
                                               fires_in_mirror);
        }
    };
    // Before the scene begins: where the ground can paint the rings itself, it does.
    bool rings = false;
    const bool world_decals = world_decal_renderer_ && automation_ && !automation_->world_decals().empty();
    const auto begin = [&] {
        if (scene) {
            rings = collect_target_rings(in_game, t) && target_ring_renderer_;
            if (rings && modern && !world_decals && ground_paints_rings(vk_)) rings = false;
            const bool distant = in_game && modern && outdoor && horizon_hills_ &&
                                 (!sky_renderer_ || sky_renderer_->has_atmosphere());
            if (zone_renderer_) zone_renderer_->set_distant(distant);
            if (flora_renderer_) flora_renderer_->set_distant(distant);
            f->depth_only_snapshot = modern && (!zone_renderer_ || !zone_renderer_->water_in_view(vp));
        }
        rec.begin_frame(*f, scene && parallel_record_);
        // The loading screen's backdrop is black (ui::loading_overlay's too, while the zone settles behind it).
        vk_.begin_scene(*f, screen_ == Screen::Loading ? glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)
                                                       : glm::vec4(under_water ? water_color
                                                                   // Under a zone floating in the sky, past its
                                                                   // painted dome: open sky, not its fog.
                                                                   : modern && zone_ && render::horizon_open_below(zone_->name)
                                                                       ? render::open_sky_below(render::daylight(sky_hour, true, moon_phase_, blood_moon_).to_sun)
                                                                       : lit.fog_color,
                                                                   1.0f));
    };
    choice_.scene().prepare({prepare_lighting, prepare_previews, prepare_sky, prepare_reflection, begin});
    if (scene && modern) {
        render::AoView ao_view = camera_.ao_view(width, height, lit.far_plane);
        // The AO fades out by the haze's length, where there is haze.
        const float haze_per_unit = frame_lighting_.haze.x;
        ao_view.fade_end = render::ao_fade_end(haze_per_unit > 0.0f ? 1.0f / haze_per_unit : 0.0f, lit.far_plane);
        // The contact shadows' light: the sun or moon where it has a sky to stand in.
        if (outdoor && input.show_sky) {
            render::Daylight sun = render::daylight(sky_hour, true, moon_phase_, blood_moon_);
            render::apply_storm(sun, weather_look_.storm);
            if (sun.light != glm::vec3(0.0f)) ao_view.to_sun = glm::mat3(camera_.view()) * sun.to_sun;
        }
        vk_.set_ao_view(ao_view);
        // The zone's fog field, made again when the land was built anew (a new zone) or went.
        auto build = zone_renderer_ ? zone_renderer_->horizon_build() : nullptr;
        if (build != zone_fog_build_) {
            zone_fog_build_ = build;
            zone_fog_field_ = build ? render::zone_fog_field(build->field) : render::ZoneFogField{};
            vk_.set_zone_fog_field(zone_fog_field_);
        }
        if (zone_fog) vk_.set_zone_fog(*zone_fog);
        // The colour grade: the time of day, the weather and the zone's fog hue (render/atmosphere.h).
        render::Daylight day = render::daylight(sky_hour, outdoor, moon_phase_, blood_moon_);
        const auto g = render::color_grade(day, outdoor, render::linear_color(view_.fog_color), weather_look_.storm);
        vk_.set_color_grade(world_detail_.grade(glm::vec4(g.tint, g.saturation),
                                                 render::linear_color(view_.fog_color)));
    }
    // The soft shade under the characters.
    if (scene && modern && actor_renderer_ && vk_.scene_options().ambient_occlusion) {
        std::vector<render::GroundShade> shades;
        render::spawn_ground_shades(pre_game ? *pre_game_world_ : conn_->world(), *actor_renderer_, shades);
        vk_.set_ground_shades(camera_.view(), shades);
    }
    // God rays from the sun, in the open under a sky (not under water or a storm's cover).
    if (scene && modern && outdoor && input.show_sky) {
        render::Daylight sun = render::daylight(sky_hour, true, moon_phase_, blood_moon_);
        render::apply_storm(sun, weather_look_.storm);
        render::SunShafts shafts = render::sun_shafts_for(plain_vp, sun.to_sun, sun.light * 0.35f);
        shafts.strength *= 1.0f - weather_look_.storm;
        vk_.set_sun_shafts(shafts);
    }
    if (scene) {
        // Each draw is a job of the scene recorder, in a lane by what it touches (render/scene_recorder.h): a
        // renderer's own draws in its lane; the characters, the spawn boxes and the markers, which ask the
        // character renderer's caches, in one. Nothing they read changes before rec.flush.
        static const char kActorsLane = 0;
        const void* const actors_lane = &kActorsLane;
        // The GPU passes' marks (VkContext::gpu_mark) in the scene. Recorded on the workers, the scene's rendering
        // holds nothing but the secondary buffers' execution, so each mark is a timestamp in a buffer of its own.
        static const char kGpuMarkLane = 0;
        const auto scene_mark = [&](const render::FrameInfo& fr, const char* name) {
            if (!rec.active()) {
                vk_.gpu_mark(fr, name);
                return;
            }
            // Recorded on the workers: the mark is a job of its own, run between the jobs queued before and after
            // it (each job is a secondary buffer, executed in order). The jobs queued since the last mark carry
            // its name as their label, inside their own buffers.
            rec.label(name);
            const int query = vk_.reserve_gpu_mark(fr, name);
            if (query >= 0)
                rec.add(fr, &kGpuMarkLane, [&vk_, query](const render::FrameInfo& r) { vk_.write_gpu_mark(r.cmd, query); });
            rec.label(nullptr);
        };
        // The label of the pass a scene_mark ends, opened where it begins; recorded on the workers, the jobs are
        // labelled at the mark instead.
        const auto scene_pass = [&](const render::FrameInfo& fr, const char* name) {
            if (!rec.active()) vk_.gpu_pass(fr, name);
        };
        // Flushing records the queued jobs on the workers and waits for them. Close the running section under its
        // own name first, flush, and charge the wait to `waiting`. Inline there are no queued jobs to wait for.
        const auto flush_scene = [&](const char* running, const char* waiting) {
            if (!rec.active()) return;
            if (running) lap.mark(running);
            rec.flush(*f);
            lap.mark(waiting);
        };
        const bool classic_sky = !modern && sky_drawn && zone_renderer_;
        const auto draw_sky = [&] {
            const char* const section = rec.active() ? "sky queued" : "sky";
            lap.begin(section);
            scene_pass(*f, "sky");
            if (sky_drawn)
                rec.add(*f, sky_renderer_.get(), [&](const render::FrameInfo& fr) {
                    sky_renderer_->draw(fr, proj, camera_.view(), sky_frame);
                });
            // Where no sky is drawn, the modern haze; under water, the water.
            if (zone_renderer_ && (under_water || (modern && !sky_drawn)))
                rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) { zone_renderer_->draw_backdrop(fr, vp); });
            lap.mark(section);
            scene_mark(*f, "sky");
        };
        const auto draw_background = [&] {
            // In Classic with a sky the background draws between the zone's two phases (draw_zone_colour).
            if (!classic_sky) draw_sky();
        };
        // The modern water reads the opaque world: the zone's other draws wait for VkContext::begin_translucent.
        const render::ZonePhase first = modern ? render::ZonePhase::Opaque : render::ZonePhase::All;
        const bool prepass = modern && vk_.scene_options().depth_prepass;
        // Classic draws all zone parts together; WLD details can blend over uncovered samples. Under such details
        // the background follows the pre-pass where it ran (ZoneRenderer::background_after_prepass), else first.
        const bool blends_background = zone_renderer_ && zone_renderer_->opaque_blends_background();
        const bool background_after_prepass =
            prepass && zone_renderer_ && zone_renderer_->background_after_prepass();
        const bool silhouette = actor_renderer_ && in_game && iso() && iso_silhouette_;
        // Over the depth pre-pass the zone is coloured after the opaque objects, characters and spawn boxes:
        // where they cover it, its equal test fails and it is not shaded (ZoneRenderer::colour_after_opaque). Not
        // with the world decals or the isometric silhouette, which draw on the zone's colour before the characters.
        const bool zone_late = prepass && zone_renderer_ && zone_renderer_->colour_after_opaque() &&
                               !world_decals && !silhouette;
        const auto draw_zone_colour = [&] {
            // The zone's light first where it has a pass of its own (display.zone_light): it splits the scene's
            // rendering, so what is queued is recorded first, and the pre-pass has run. The wait for that recording
            // is "scene record (zone)", the light work on this thread "zone light record", and the setup that follows
            // "zone queued" (or "zone draw" inline).
            if (zone_renderer_ && zone_renderer_->light_pass_ready(vp)) {
                flush_scene(nullptr, "scene record (zone)");
                lap.begin("zone light record");
                zone_renderer_->draw_light(*f, vp, camera_.position, lit, t);
                lap.mark("zone light record");
            }
            if (rec.active()) lap.begin("zone queued"); // (drawn at once, it has the renderer's own "zone draw")
            scene_pass(*f, "zone");
            if (zone_renderer_) {
                const auto draw_part = [&](render::ZonePhase part) {
                    rec.add(*f, zone_renderer_.get(), [&, part](const render::FrameInfo& fr) {
                        zone_renderer_->draw(fr, vp, camera_.position, lit, t, part);
                    });
                };
                if (classic_sky) {
                    draw_part(render::ZonePhase::ClassicSolid);
                    lap.mark(rec.active() ? "zone queued" : "zone draw");
                    scene_mark(*f, "zone");
                    draw_sky();
                    if (rec.active()) lap.begin("zone queued");
                    scene_pass(*f, "zone");
                    draw_part(render::ZonePhase::ClassicRest);
                } else {
                    draw_part(first);
                }
            }
            lap.mark(rec.active() ? "zone queued" : "zone draw");
            scene_mark(*f, "zone");
        };
        // Worker jobs may still refer to these after the pass that queued them has returned.
        const std::unordered_set<std::uint32_t>* modelled = nullptr;
        bool world_triangles = false, spline_lines = false;
        const render::SceneLighting* particle_lighting = modern ? &frame_lighting_ : nullptr;
        const auto depth = [&] {
            if (zone_renderer_) {
                const char* const section = rec.active() ? "zone depth queued" : "zone depth draw";
                if (rec.active()) lap.begin(section);
                scene_pass(*f, "zone depth prepass");
                if (prepass)
                    rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) {
                        zone_renderer_->draw_depth(fr, vp, camera_.position, lit, t);
                    });
                scene_mark(*f, "zone depth prepass");
                if (prepass && zone_renderer_->gpu_visibility()) {
                    flush_scene(section, "scene record (zone)");
                    if (rec.active()) lap.begin(section);
                    zone_renderer_->cull_opaque(*f);
                    // Before anything else reads the depth. Queued: the resumed rendering may hold only secondary
                    // buffers.
                    if (zone_renderer_->depth_late_pending()) {
                        scene_pass(*f, "zone depth late");
                        rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) {
                            zone_renderer_->draw_depth_late(fr, vp, camera_.position, lit, t);
                        });
                        scene_mark(*f, "zone depth late");
                    }
                }
                if (actor_renderer_) {
                    // The characters the zone hides are not drawn while the view stands still (render/depth_tiles.h).
                    if (prepass && zone_renderer_->wants_depth_tiles(*f, vp, camera_.position,
                                                                     actor_renderer_->scene_draws())) {
                        flush_scene(section, "scene record (zone)");
                        if (rec.active()) lap.begin(section);
                        zone_renderer_->capture_depth_tiles(*f, vp);
                    }
                    actor_renderer_->set_zone_depth(zone_renderer_->still_depth());
                }
                if (clouds_after_depth && sky_renderer_->clouds_waiting()) {
                    flush_scene(section, "scene record (zone)");
                    if (rec.active()) lap.begin(section);
                    vk_.after_zone_depth(*f, [&](VkDescriptorImageInfo scene_depth) {
                        if (f->split_stats) f->split_stats->mark(render::SceneSplits::Clouds);
                        sky_renderer_->march_clouds(*f, scene_depth);
                    });
                }
                lap.mark(section);
            }
        };
        const auto objects_and_decals = [&] {
            const char* const section = rec.active() ? "objects queued" : "objects draw";
            lap.begin(section);
            scene_pass(*f, "objects");
            if (world_objects_ && world_objects_->has_instances()) {
                world_objects_->set_brightness(brightness);
                rec.add(*f, world_objects_.get(), [&](const render::FrameInfo& fr) {
                    world_objects_->draw(fr, vp, camera_.position, lit, render::ObjectPhase::Opaque);
                });
            }
            lap.mark(section);
            scene_mark(*f, "objects");
            world_triangles = in_game && record_world_geometry(vp);
            // Copy opaque world depth before characters or particles can become decal receivers.
            if (world_decals || rings) {
                flush_scene(section, "scene record (zone)");
                const bool copied = vk_.begin_depth_projectors(*f);
                if (copied && f->split_stats) {
                    if (rings) f->split_stats->mark(render::SceneSplits::Ring);
                    if (world_decals) f->split_stats->mark(render::SceneSplits::Decal);
                }
                if (copied && world_decals)
                    rec.add(*f, world_decal_renderer_.get(), [&](const render::FrameInfo& fr) {
                        const auto& decals = automation_->world_decals();
                        for (std::size_t i = 0; i < decals.size(); ++i)
                            if (world_decal_renderer_->draw(fr, vp, decals[i].value, i)) world_decals_recorded_.push_back(i);
                    });
            }
            if (flora_renderer_ && grass_) {
                flora_renderer_->set_reach(flora_reach_);
                flora_renderer_->set_density({static_cast<float>(grass_density_) / 100.0f, static_cast<float>(grass_density_far_) / 100.0f});
                flora_renderer_->set_lawn_look(lawn_look_);
                flora_renderer_->set_moss_height(static_cast<float>(grass_moss_height_) / 100.0f);
                flora_renderer_->set_length(static_cast<float>(grass_length_) / 100.0f, static_cast<float>(grass_length_far_) / 100.0f);
                flora_renderer_->set_slope_fade(static_cast<float>(grass_slope_fade_));
                flora_renderer_->set_fade(grass_fade());
                flora_renderer_->set_full_distance(static_cast<float>(grass_full_distance_));
                flora_renderer_->set_far_start(static_cast<float>(grass_far_start_));
                flora_renderer_->set_far_end(static_cast<float>(grass_far_end_));
                flora_renderer_->set_tuning(lawn_tuning(grass_fine_));
                flora_renderer_->set_player(in_game ? std::optional(feet_) : std::nullopt);
                flora_renderer_->set_zoom(flora_zoom(in_game, dt), render::lawn_fill_view(-camera_.pitch, grass_fill_angle_));
                update_flora_pushers(in_game);
                flora_renderer_->set_pushers(flora_pushers_);
                flora_renderer_->set_counting(perf_ui_.open());
                flora_renderer_->set_loading(zone_settling());
                // Hidden grass is skipped: the plants chosen now, beside the scene's other jobs, and tested in `snapshot`
                // against all that is opaque. The depth must speak for every sample of a pixel.
                flora_renderer_->set_hide_covered(vk_.depth_proves_every_sample());
                if (flora_renderer_->hides_covered()) {
                    const bool sections = !rec.active();
                    rec.add(*f, flora_renderer_.get(), [&, sections](const render::FrameInfo& fr) {
                        flora_renderer_->prepare(fr, vp, camera_.position, t, frame_lighting_, modern, sections);
                    });
                }
            }
        };
        const auto actors = [&] {
            const char* const section = rec.active() ? "actors queued" : "actors draw";
            lap.begin(section);
            scene_pass(*f, "actors");
            // The isometric camera's silhouette of the player (and its mount), where the zone or an object still
            // hides them: before the characters, which cover it where the player is in sight.
            if (actor_renderer_ && in_game && iso() && iso_silhouette_)
                if (const game::Spawn* me = conn_->world().player()) {
                    const std::array<std::uint32_t, 2> ids{me->id, me->mount_id};
                    const std::size_t count = me->mount_id ? 2u : 1u;
                    rec.add(*f, actors_lane, [&, ids, count](const render::FrameInfo& fr) {
                        actor_renderer_->draw_silhouette(fr, vp, camera_.position,
                                                         std::span<const std::uint32_t>(ids.data(), count),
                                                         glm::vec4(0.55f, 0.75f, 1.0f, 0.55f));
                    });
                }
            // The characters' blended and additive parts wait for the grass (below): they write no depth, so grass
            // drawn after them would cover them. The spawn boxes take the set the characters drew (same lane, after).
            if (actor_renderer_)
                rec.add(*f, actors_lane, [&](const render::FrameInfo& fr) {
                    modelled = &actor_renderer_->draw_prepared(fr, vp, camera_.position, lit, render::ActorPhase::Opaque);
                });
            lap.mark(section);
            scene_mark(*f, "actors");
            const char* const boxes = rec.active() ? "spawns queued" : "spawns draw";
            lap.begin(boxes);
            scene_pass(*f, "spawns");
            if (in_game) {
                const auto hidden = hidden_spawn();
                rec.add(*f, actors_lane, [&, hidden](const render::FrameInfo& fr) {
                    spawn_renderer_->draw(fr, vp, camera_.position, lit, conn_->world(), hidden, modelled);
                });
            }
            lap.mark(boxes);
            scene_mark(*f, "spawns");
        };
        const auto markers = [&] {
            // Project onto the world snapshot, testing against the live depth including actors and spawn boxes.
            // Water and particles need their own, later snapshot. Blended character parts then cover the ring.
            if (rings)
                rec.add(*f, actors_lane, [&](const render::FrameInfo& fr) {
                    draw_target_ring(fr, vp, lit.far_plane, modern);
                });
        };
        const auto snapshot = [&] {
            lap.begin("scene record (opaque)");
            rec.flush(*f); // the opaque world, before its copies are taken
            lap.mark("scene record (opaque)");
            if (flora_renderer_ && grass_ && flora_renderer_->cull_due()) {
                if (f->split_stats) f->split_stats->mark(render::SceneSplits::Visibility);
                vk_.after_zone_depth(*f, [&](VkDescriptorImageInfo scene_depth) {
                    flora_renderer_->cull(*f, scene_depth, vp);
                });
            }
            vk_.expect_late_depth(flora_renderer_ && grass_);
            // What reads the copies: water, the flames, the particles and the spells' bolts.
            const bool merged = modern && vk_.draws_tile_part(render::tile_part::kMergedPasses);
            if (merged || modern) {
                using Split = render::SceneSplits;
                bool needed = false;
                // During measurement keep all reasons. Otherwise stop testing at the first reader as usual.
                const auto reader = [&](Split::Reason reason, auto test) {
                    if ((!needed || f->split_stats) && test()) {
                        needed = true;
                        if (f->split_stats) f->split_stats->mark(reason);
                    }
                };
                reader(Split::Water, [&] { return !f->depth_only_snapshot; });
                reader(Split::Motes, [&] {
                    return !(frame_lighting_.detail.y <= 0.5f) || (night_life_ && night_life_->shows());
                });
                reader(Split::Fire, [&] {
                    return fire_renderer_ && render::any_fire_in_view(frame_fire_list_, vp, camera_.position,
                                                                       std::min(lit.far_plane, 1500.0f));
                });
                reader(Split::Particles, [&] {
                    return (zone_particles_ && zone_particles_->in_view(vp)) ||
                           (switch_particles_ && in_game && switch_particles_->in_view(vp));
                });
                reader(Split::Bolts, [&] { return spell_bolts_ && in_game && spell_bolts_->shows(); });
                reader(Split::Particles, [&] {
                    return (actor_emitters_ && actor_emitters_->in_view(vp)) || (actor_glows_ && actor_glows_->in_view(vp)) ||
                           (spell_particles_ && in_game && spell_particles_->in_view(vp));
                });
                f->snapshot_unread = !needed;
            }
            vk_.begin_translucent(*f);
        };
        const auto foliage = [&] {
            if (rec.active()) lap.begin("flora queued"); // (drawn at once, it has the renderer's own "flora draw")
            scene_pass(*f, "depth copy, flora");
            if (flora_renderer_ && grass_) {
                // frame_sections is the main thread's: a worker job records the grass without them.
                const bool sections = !rec.active();
                rec.add(*f, flora_renderer_.get(), [&, sections](const render::FrameInfo& fr) {
                    flora_renderer_->draw(fr, vp, camera_.position, t, frame_lighting_, modern, sections);
                });
            }
            lap.mark(rec.active() ? "flora queued" : "flora draw");
            scene_mark(*f, "depth copy, flora");
        };
        // One lap over translucent and effects, which run one after the other.
        const char* const translucent_section = rec.active() ? "translucent, weather, particles queued"
                                                             : "translucent, weather, particles";
        const char* const translucent_pass = "translucent, weather, particles"; // the GPU pass's mark
        const auto translucent = [&] {
            lap.begin(translucent_section);
            scene_pass(*f, "translucent, weather, particles");
            if (world_objects_)
                rec.add(*f, world_objects_.get(), [&](const render::FrameInfo& fr) {
                    world_objects_->draw(fr, vp, camera_.position, lit, render::ObjectPhase::Translucent);
                });
            if (actor_renderer_)
                rec.add(*f, actors_lane, [&](const render::FrameInfo& fr) {
                    actor_renderer_->draw_prepared(fr, vp, camera_.position, lit, render::ActorPhase::Translucent);
                });
            if (modern && zone_renderer_ && vk_.gpu_timing()) {
                // While the passes are timed: the zone's water apart ("zone water", as the Direct3D 12 module marks
                // it), the objects' and characters' translucent draws before it kept in this pass.
                scene_mark(*f, translucent_pass);
                scene_pass(*f, "zone water");
                rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) {
                    zone_renderer_->draw_translucent_part(fr, vp, camera_.position, lit, t, true);
                });
                scene_mark(*f, "zone water");
                scene_pass(*f, translucent_pass);
                rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) {
                    zone_renderer_->draw_translucent_part(fr, vp, camera_.position, lit, t, false);
                });
            } else if (modern && zone_renderer_) {
                rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) {
                    zone_renderer_->draw(fr, vp, camera_.position, lit, t, render::ZonePhase::Translucent);
                });
            }
            // A plugin's world geometry: its hooks here, on the client's thread; its batches in a lane of their own,
            // their outcome reported after rec.flush (record_world_geometry, report_world_geometry).
            spline_lines = in_game && world_geometry_renderer_ && conn_ && !conn_->spline_lines().empty();
            if (world_triangles || spline_lines)
                rec.add(*f, world_geometry_renderer_.get(), [&](const render::FrameInfo& fr) {
                    if (world_triangles) record_world_geometry_batches(fr, vp);
                    if (spline_lines) record_spline_lines(fr, vp);
                });
        };
        const auto effects = [&] {
            // Rain or snow: the precipitation manager's particles. The original draws them in every zone type,
            // with or without a sky (CRender's scene, 0x10097420).
            if (weather_renderer_ && in_game && !weather_.particles().active().empty()) {
                const render::RainBodies* bodies = rain_bodies();
                const float pixel = 2.0f / (static_cast<float>(std::max(1, width)) * proj[0][0]);
                rec.add(*f, weather_renderer_.get(), [&, pixel, bodies](const render::FrameInfo& fr) {
                    weather_renderer_->draw(fr, vp, camera_.position, camera_.forward(), pixel, weather_.particles(),
                                            1.0f + weather_look_.flash,
                                            modern ? render::kModernPrecipitation : render::kClassicPrecipitation, bodies);
                });
            }
            // The modern particles read the depth copy (after begin_translucent above) and the frame's lighting.
            if (zone_particles_)
                rec.add(*f, zone_particles_.get(), [&](const render::FrameInfo& fr) {
                    zone_particles_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f, !modern,
                                          particle_lighting);
                });
            if (night_life_ && modern)
                rec.add(*f, night_life_.get(), [&](const render::FrameInfo& fr) {
                    night_life_->draw(fr, vp, camera_.view(), particle_lighting);
                });
            if (switch_particles_ && in_game)
                rec.add(*f, switch_particles_.get(), [&](const render::FrameInfo& fr) {
                    switch_particles_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f,
                                            particle_lighting);
                });
            if (modern && fire_renderer_)
                rec.add(*f, fire_renderer_.get(), [&](const render::FrameInfo& fr) {
                    fire_renderer_->draw(fr, vp, camera_.position, t, frame_fire_list_, frame_lighting_,
                                         std::min(lit.far_plane, 1500.0f), render::kParticleGlow);
                });
            if (modern && spell_bolts_ && in_game)
                rec.add(*f, spell_bolts_.get(), [&](const render::FrameInfo& fr) {
                    spell_bolts_->draw(fr, vp, camera_.position, t, frame_lighting_, render::kParticleGlow);
                });
            if (actor_emitters_ && scene)
                rec.add(*f, actor_emitters_.get(), [&](const render::FrameInfo& fr) {
                    actor_emitters_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f,
                                          particle_lighting);
                });
            if (actor_glows_ && scene)
                rec.add(*f, actor_glows_.get(), [&](const render::FrameInfo& fr) {
                    actor_glows_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f,
                                       particle_lighting);
                });
            if (spell_particles_ && in_game)
                rec.add(*f, spell_particles_.get(), [&](const render::FrameInfo& fr) {
                    spell_particles_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f,
                                           particle_lighting);
                });
            lap.mark(translucent_section);
            scene_mark(*f, "translucent, weather, particles");
        };
        const auto finish = [&] {
            lap.begin("scene record");
            rec.flush(*f); // before the name plates read the characters' poses, and before the scene ends
            report_world_geometry();
            lap.mark("scene record");
            if (in_game) { // character select draws no target, names or picking
                if (ui_.visible()) {
                    lap.begin("nameplates");
                    if (nav_ && nav_->overlay())
                        nav_->draw_overlay(ui_.world_draw_list(), plain_vp,
                                           glm::vec4(view_area_.x, view_area_.y, view_area_.w, view_area_.h));
                    draw_nameplates(*f, plain_vp, vp, {f->extent.width, f->extent.height}, lit.far_plane, dt, t);
                    lap.mark("nameplates", "text overlay");
                    if (!chat_bubbles_.empty()) draw_chat_bubbles(plain_vp, now);
                    if (actor_renderer_) draw_group_indicators(plain_vp);
                    draw_text_overlay();
                    draw_resume_banner();
                    lap.mark("text overlay", "box windows");
                    draw_box_windows(); // (over the plates, under the display's own windows)
                    lap.mark("box windows");
                }
                lap.begin("scene other");
                // The camera as CCamera::GetScreenRay reads it, in the 3D view's window (mouse) coordinates. Picking
                // and its line of sight keep the true camera: the frame's shake is only in the image.
                camera_.position = unshaken_camera;
                set_pick_camera(static_cast<int>(f->extent.width), static_cast<int>(f->extent.height), plain_proj, reveal);
            }
        };
        choice_.scene().record({modern, blends_background, background_after_prepass, zone_late},
                                {draw_background, depth, draw_zone_colour, objects_and_decals, actors, markers,
                                 snapshot, foliage, translucent, effects, finish});
    }
    // Whatever the scene's branches did, the frame ends on the true camera (also when no picking ran above).
    camera_.position = unshaken_camera;
    lap.mark("scene other");
}

} // namespace hailstone::app::client_internal
