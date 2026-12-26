#include "render/portable_zone_gpu.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <span>
#include <utility>

#include "assets/zone.h"
#include "core/log.h"
#include "render/actor_lamps.h"
#include "render/culling.h"
#include "render/renderer.h"
#include "render/texture_prepare.h"
#include "render/weather_look.h"

namespace hailstone::render {

PortableZone::Gpu::~Gpu() {
    for (const auto b : {vertices, instances, indices, grid[0], grid[1], grid[2], ground_layers}) renderer.release(b);
    for (const auto t : textures) renderer.release(t);
}

namespace {

// The light grid (render/light_grid.h) as the build holds it, uploaded: its lights with the header, the cells, the
// cells' light numbers; and each light's shadow entry, none until a frame gives them.
void upload_light_grid(PortableZone::Gpu& gpu) {
    auto& renderer = gpu.renderer;
    const auto& b = gpu.build;
    for (auto& buffer : gpu.grid) renderer.release(std::exchange(buffer, {}));
    const auto& grid = b.particle_lamps.grid;
    gpu.grid[0] = renderer.raw(b.lights);
    gpu.grid[1] = renderer.raw(std::as_bytes(std::span(grid.cells)));
    gpu.grid[2] = renderer.raw(std::as_bytes(std::span(grid.indices)));
    gpu.lamp_shadows.assign(std::max<std::size_t>(b.particle_lamps.lights.size(), 1), kNoLampShadow);
}

} // namespace

void gpu_light_grid(PortableZone::Gpu& gpu, const assets::Zone& zone) {
    // As make_gpu's build: no shadow keys (the entries come by the lights' numbers, render/lamp_shadow_plan.h).
    build_zone_light_grid(gpu.build, zone, false);
    upload_light_grid(gpu);
}

std::unique_ptr<PortableZone::Gpu> make_gpu(Renderer& renderer, const assets::Zone& zone,
                                            const ZoneRenderOptions& options) {
    auto gpu = std::make_unique<PortableZone::Gpu>(renderer);
    auto& b = gpu->build;
    ZoneRenderOptions o = options;
    o.light_shadow_keys = false; // the lamps' shadow entries are found on the host (render/lamp_shadow_plan.h)
    // The ground reads its detail layers itself in both lightings, as the Vulkan renderer's (ZoneRenderer): the
    // layers it shows are not built as draws (render/ground_layers.h). Only where the module's shaders read them.
    o.ground_layers = renderer.reads_ground_layers();
    try {
        // A slot kept for the reflection (Zone::mirror_slot).
        // Leaf sheets' triangles that hold no leaf left out, as the Vulkan renderer's build does with one sample a
        // pixel (render/leaf_sheets.h); with more a sample on an edge can read just outside its triangle.
        const bool drop_empty_leaves = renderer.msaa() <= 1;
        if (!build_zone(b, zone, o, rhi::Zone::kMaxTextures - 1, {}, drop_empty_leaves)) return nullptr;
    } catch (const std::exception& e) {
        log::warn("zone build for the renderer module failed: {}", e.what());
        return nullptr;
    }
    if (b.draws.empty() || b.vertices.empty() || b.indices.empty()) return nullptr;
    if (b.instances.empty()) b.instances.emplace_back();
    gpu->vertices = renderer.raw(std::as_bytes(std::span(b.vertices)));
    gpu->instances = renderer.raw(std::as_bytes(std::span(b.instances)));
    gpu->indices = renderer.indices(b.indices);
    gpu->origins = zone_instance_origins(b.instances);
    gpu->ground_levels.assign(b.ground_cells.size(), 0);
    gpu->ground_limit = ground_pixel_limit();
    // The textures as the Vulkan renderer prepares them (the colour key, the chain on the CPU), BC kept where the
    // module takes it (Renderer::image).
    const std::uint32_t white_pixel = 0xffffffffu;
    const auto white = std::as_bytes(std::span(&white_pixel, 1));
    std::size_t refused = 0;
    gpu->textures.reserve(b.images.size() + 1);
    for (auto& image : b.images) {
        if (!texture_image_complete(image.image)) {
            ++refused;
            gpu->textures.push_back(renderer.texture(1, 1, white));
            continue;
        }
        auto prepared = prepare_texture_image(image.image, image.use, false);
        gpu->textures.push_back(renderer.image(prepared ? std::move(*prepared) : std::move(image.image)));
        image.image = {}; // freed as it goes
    }
    gpu->mirror_slot = static_cast<std::uint32_t>(gpu->textures.size());
    gpu->textures.push_back(renderer.texture(1, 1, white)); // the reflection's, until the module puts it there
    upload_light_grid(*gpu);
    static_assert(sizeof(GroundLayer) == rhi::Zone::kGroundLayerBytes);
    if (b.ground_layers.size() > 1) gpu->ground_layers = renderer.raw(std::as_bytes(std::span(b.ground_layers)));
    for (const auto& d : b.draws) {
        if (d.liquid == ZoneLiquid::Water) gpu->water.push_back(&d);
        if (d.animated_cutout) gpu->cutouts.push_back({d.frame_delay_ms, d.frame_slots.size()});
    }
    gpu->moving_casters = zone_moving_casters(b.solid, b.draws, b.chunks);
    gpu->blends_background = std::any_of(b.draws.begin(), b.draws.end(), zone_blends_background);
    std::vector<ZoneGpuVertex>().swap(b.vertices);
    std::vector<std::uint32_t>().swap(b.indices);
    std::vector<ZoneGpuInstance>().swap(b.instances);
    gpu->motion_rows.assign((b.motions.size() + 1) * 2, kZoneMotionIdentity);
    log::info("Renderer {} draws the zone: {} draws, {} chunks, {} textures ({} unreadable), {} lights",
              renderer.name(), b.draws.size(), b.chunks.size(), gpu->textures.size() - 1, refused,
              b.particle_lamps.lights.size());
    return gpu;
}

void gpu_scene_light(PortableZone::Gpu& gpu, const game::SceneLight& light) {
    gpu.light = light;
    gpu.lit = true;
}

std::optional<float> gpu_water_height(const PortableZone::Gpu& gpu, const glm::mat4& view_proj, const glm::vec3& eye) {
    float height = 0.0f;
    if (!zone_mirror_height(gpu.water, gpu.build.chunks, view_proj, eye, gpu.distant, height)) return std::nullopt;
    return height;
}

namespace {

// The zone's light pass (render/zone_light_pass.h), as ZoneRenderer::light_pass_ready and draw_light choose and draw
// it, after the pre-pass's runs are planned: where it runs and the lamp light in view pays for it, the lit opaque runs
// over the pre-pass are drawn once more into the light (kZonePassLight, at the option's rate) and read it
// (kZonePassFetched). The triangles a pixel it would draw are the pre-pass's over the scene's pixels.
void plan_light_pass(PortableZone::Gpu& gpu, const PortableZoneScene& s, const SceneLighting& lighting) {
    auto& runs = gpu.runs;
    auto& z = gpu.zone;
    gpu.light_switch.force = s.zone_light_force;
    ZoneLightConditions frame;
    frame.rate = s.zone_light;
    frame.shading_rate = s.shades_coarse;
    frame.samples = s.samples;
    frame.depth_prepass = z.depth.count > 0;
    frame.modern_lighting = s.modern;
    frame.light_pays = true;
    const std::uint64_t pixels = std::uint64_t{s.width} * s.height;
    // Where the pass cannot run, the next frame it can starts from off.
    if (!zone_light_pass_runs(frame) || !pixels || gpu.lit_runs.empty()) {
        gpu.light_switch.reset();
        return;
    }
    std::uint64_t triangles = 0;
    for (std::uint32_t i = z.depth.first; i < z.depth.first + z.depth.count; ++i)
        triangles += std::uint64_t{runs[i].index_count / 3} * runs[i].instance_count;
    const float per_pixel = static_cast<float>(triangles) / static_cast<float>(pixels);
    float needed = 0.0f;
    // Weighed heavier than Vulkan's: the module's per-pixel light costs more (kZoneLightModuleWeight).
    const float work =
        kZoneLightModuleWeight * zone_light_in_view(s.view_proj, gpu.build.particle_lamps.lights, lighting);
    if (gpu.light_switch.weigh(work, per_pixel, std::chrono::steady_clock::now(), &needed))
        log::info("zone light pass {}: {:.2f} lamps a pixel in view, {:.2f} needed",
                  gpu.light_switch.pays ? "on" : "off", work, needed);
    if (!gpu.light_switch.runs()) return;
    const auto first = static_cast<std::uint32_t>(runs.size());
    for (const std::uint32_t i : gpu.lit_runs) {
        runs[i].pass = rhi::kZonePassFetched;
        rhi::ZoneRun light = runs[i];
        light.pass = rhi::kZonePassLight;
        // Its light alone, as ZoneRenderer::draw_light's flags: the ground's layers are the colour pass's.
        ZonePush push;
        std::memcpy(&push, light.push, sizeof(push));
        push.tex2.z &= ~zone_flags::kGroundLayers;
        std::memcpy(light.push, &push, sizeof(push));
        runs.push_back(light);
    }
    z.light = {first, static_cast<std::uint32_t>(runs.size()) - first};
    const FragmentSize size = zone_light_fragment_size(s.zone_light);
    z.light_width = size.width;
    z.light_height = size.height;
}

} // namespace

const rhi::Zone* gpu_finish(PortableZone::Gpu& gpu, const PortableZoneScene& s) {
    if (!s.lighting) return nullptr;
    const auto& b = gpu.build;
    const auto ms = static_cast<std::uint64_t>(std::max(0.0, s.seconds) * 1000.0);

    // The Scene block as ZoneRenderer::begin_draw writes it: the classic light set_scene_light gave, the wind's clock a
    // frame ago, and the switches the scene options make.
    auto& block = gpu.scene;
    block.view_proj = s.view_proj;
    block.fog_color = glm::vec4(s.view.fog_color, 1.0f);
    block.fog = glm::vec4(s.view.fog_start, s.view.fog_end, effect_scroll_seconds(ms), s.view.fog_density);
    block.camera_pos = glm::vec4(s.eye, 1.0f);
    SceneLighting l = *s.lighting;
    if (gpu.lit) {
        // ambient.w: the smooth classic lighting (ZoneRenderer::set_classic_smooth).
        l.ambient = glm::vec4(gpu.light.ambient, s.classic_smooth ? 1.0f : 0.0f);
        l.special_ambient = glm::vec4(gpu.light.special_ambient, 0.0f);
        l.directional = glm::vec4(gpu.light.directional, 0.0f);
        l.direction = glm::vec4(gpu.light.direction, 0.0f);
        l.bounce = glm::vec4(gpu.light.bounce, 0.0f);
    }
    const bool consecutive = gpu.last_seconds && s.seconds >= *gpu.last_seconds && s.seconds - *gpu.last_seconds < 0.5;
    set_clock_before(l, consecutive && gpu.last_time <= l.time.x ? gpu.last_time : l.time.x);
    gpu.last_time = l.time.x;
    gpu.last_seconds = s.seconds;
    const bool mirrored = s.modern && s.reflections && s.mirror.has_value();
    l.bounce.w = s.materials && s.modern ? 1.0f : 0.0f;
    l.directional.w = s.atmosphere && s.modern ? (s.cloud_shadows ? 2.0f : 1.0f) : 0.0f;
    l.special_ambient.w = mirrored ? static_cast<float>(gpu.mirror_slot) : 0.0f;
    l.direction.w = mirrored ? s.mirror->height : 0.0f;
    block.lighting = l;
    // The cascades' runs place their casters with each cascade's matrix moved into its quarter of the atlas.
    gpu.casters = block;
    const auto cascades = std::min<std::size_t>(s.cascades.size(), rhi::Zone::kMaxCascades);
    // By the cascade each view is: a kept one has no view (PortableEffects::keep_shadows), and the shader reads the
    // matrix of the layer its push block names.
    for (std::size_t c = 0; c < cascades; ++c)
        if (s.cascades[c].cascade < rhi::Zone::kMaxCascades)
            gpu.casters.lighting.shadow_view_proj[s.cascades[c].cascade] = s.cascades[c].view_proj;

    auto& runs = gpu.runs;
    runs.clear();
    gpu.lit_runs.clear();
    // Far Smooth Ground coarser, as ZoneRenderer draws it: the scene, the mirror and the sun's cascades take each
    // block's level (a kept cascade holds the level it was drawn with).
    choose_ground_levels(b.ground_cells, s.eye, s.view_proj, static_cast<float>(s.height), gpu.ground_limit,
                         gpu.ground_levels);
    const ZoneLod lod{gpu.origins, s.eye, s.lod_scale, gpu.ground_levels};
    const auto add = [&](const ZoneDraw& d, const ZoneRun& r, const void* push, std::size_t bytes, std::uint32_t pass) {
        auto& out = runs.emplace_back();
        out.first_index = r.first_index;
        out.index_count = r.index_count;
        out.first_instance = r.instance;
        out.instance_count = r.instance_count;
        std::memcpy(out.push, push, bytes);
        out.pass = pass;
        out.two_sided = d.two_sided ? 1u : 0u;
        out.front_ccw = d.front_ccw ? 1u : 0u;
        out.ground_overlay = zone_blended_ground(d) ? 1u : 0u;
    };
    bool water_copies = false;
    // The depth pre-pass (ZoneRenderer::draw_depth), in the modern lighting: what it draws is coloured testing equal.
    // reveal_discard's test (lighting.glsl): whether the isometric camera cuts this frame.
    const bool prepass = s.modern && s.depth_prepass;
    const bool cut = l.reveal_origin.w > 0.0f || l.reveal_roof.w > 0.0f;
    // The ground that shows its detail layers itself (zone.frag kGroundLayers), only with the table up.
    const bool layered = gpu.ground_layers.id != 0;
    const auto scene_run = [&](const ZoneDraw& d, const ZoneRun& r, std::uint32_t copies) {
        const std::uint32_t ground = layered ? zone_ground_layers(d) : 0u;
        const ZonePush push = zone_push(d, zone_draw_flags(d, s.unlit, copies) | ground, ms, s.lod_scale, s.relief);
        const bool equal = prepass && zone_in_depth_prepass(d);
        if (equal && !copies && zone_in_light_pass(d, s.unlit))
            gpu.lit_runs.push_back(static_cast<std::uint32_t>(runs.size()));
        add(d, r, &push, sizeof(push),
            equal ? rhi::kZonePassEqual : static_cast<std::uint32_t>(zone_pipeline_pass(d, s.modern)));
        if (copies && d.liquid == ZoneLiquid::Water) water_copies = true;
    };
    // The scene's phases as ZoneRenderer::draw orders them (render/zone_draw_plan.h), the module's depth conventional.
    const Frustum frustum = frustum_from(s.view_proj);
    const auto seen = [&](const ZoneChunk& c) { return box_in_frustum(frustum, Box{c.box_min, c.box_max}); };
    const auto phase = [&](ZonePhase p, std::uint32_t copies) {
        const auto first = static_cast<std::uint32_t>(runs.size());
        zone_phase_order(b.draws, gpu.water, p, s.modern, s.hide_flames, gpu.order);
        zone_phase_walk(
            gpu.order, b.draws, b.chunks, frustum, s.view_proj, false, s.modern, lod, gpu.alpha,
            [&](const ZoneDraw& d) {
                if ((d.distant || d.land_trees) && !gpu.distant) return;
                zone_draw_runs(d, b.chunks, lod, kSceneLod, seen, [&](const ZoneRun& r) { scene_run(d, r, copies); });
            },
            [&](const ZoneDraw& d, const ZoneRun& r) { scene_run(d, r, copies); });
        return rhi::ZoneRange{first, static_cast<std::uint32_t>(runs.size()) - first};
    };
    auto& z = gpu.zone;
    z = {};
    // The classic scene draws the zone in one go, before the characters (ZonePhase::All).
    z.opaque = phase(s.modern ? ZonePhase::Opaque : ZonePhase::All, 0);
    if (s.modern) z.translucent = phase(ZonePhase::Translucent, zone_flags::kWaterCopies);
    z.water_copies = water_copies ? 1u : 0u;
    if (prepass) {
        // The solid draws first (no pixel shader), so more of the cut-outs behind them fail the depth test before
        // they are shaded; each at the level and in the chunks its colour pass draws.
        const auto first = static_cast<std::uint32_t>(runs.size());
        for (const bool solid : {true, false})
            for (const auto& d : b.draws) {
                if (!zone_in_prepass_round(d, solid, cut, s.hide_flames, gpu.distant)) continue;
                const ZonePush push = zone_push(d, zone_flags::kDepthOnlyFlags, ms, s.lod_scale, s.relief);
                const auto pass = solid ? rhi::kZonePassDepthSolid : rhi::kZonePassDepth;
                zone_draw_runs(d, b.chunks, lod, kSceneLod, seen,
                               [&](const ZoneRun& r) { add(d, r, &push, sizeof(push), pass); });
            }
        z.depth = {first, static_cast<std::uint32_t>(runs.size()) - first};
        z.colour_after_opaque = zone_colour_after_opaque(true, gpu.blends_background) ? 1u : 0u;
    }
    plan_light_pass(gpu, s, l);

    // The sun's cascades (ZoneRenderer::draw_shadow): the untextured casters, then the textured ones.
    for (std::size_t c = 0; c < cascades; ++c) {
        const auto& view = s.cascades[c];
        const auto layer = std::min(view.cascade, rhi::Zone::kMaxCascades - 1);
        const Frustum volume = frustum_from(view.cull);
        const auto keep = [&](const ZoneChunk& chunk) { return box_in_frustum(volume, Box{chunk.box_min, chunk.box_max}); };
        const auto first = static_cast<std::uint32_t>(runs.size());
        if (zone_shadow_solid(layer)) {
            const ZonePush push = zone_shadow_push(nullptr, layer, ms);
            zone_draw_runs(b.solid, b.chunks, lod, {}, keep,
                           [&](const ZoneRun& r) { add(b.solid, r, &push, sizeof(push), 0u); });
        }
        for (const auto& d : b.draws) {
            if (!zone_shadow_draw(d, layer)) continue;
            const ZonePush push = zone_shadow_push(&d, layer, ms);
            zone_draw_runs(d, b.chunks, lod, zone_shadow_lod(layer), keep,
                           [&](const ZoneRun& r) { add(d, r, &push, sizeof(push), 0u); });
        }
        z.cascades[c] = {{first, static_cast<std::uint32_t>(runs.size()) - first}, view.x, view.y, view.width,
                         view.height};
    }
    z.cascade_count = static_cast<std::uint32_t>(cascades);

    // The zone lights' cubes drawn this frame (render/lamp_shadow_plan.h; Vulkan's draw_point_shadows), as
    // ZoneRenderer::draw_point_shadow draws them: each cache's faces cleared, then the still casters in the light's
    // reach on their side (an animated object's parts left to the live cube); each live cube's faces, over the cache
    // copied into it, the animated parts at this frame's pose.
    const auto lamp_face = [&](std::span<const PointShadowChunk> chunks, std::uint32_t cube, const glm::vec3& light,
                               float radius, std::uint32_t face, bool clear) {
        if (z.lamp_face_count >= rhi::Zone::kMaxLampFaces) return;
        const auto first = static_cast<std::uint32_t>(runs.size());
        zone_point_face_runs(chunks, b.chunks, light, face, [&](std::uint32_t draw, const ZoneRun& r) {
            const ZoneDraw* d = draw == kZoneSolidDraw ? nullptr : &b.draws[draw];
            const ZonePush push = zone_point_shadow_push(d, face, light, radius, ms);
            add(d ? *d : b.solid, r, &push, sizeof(push), 0u);
        });
        const auto count = static_cast<std::uint32_t>(runs.size()) - first;
        if (clear || count) z.lamp_faces[z.lamp_face_count++] = {{first, count}, cube, face, clear ? 1u : 0u};
    };
    gpu.lamp_cutouts.resize(s.lamp_cubes.size());
    gpu.lamp_moving.resize(s.lamp_cubes.size());
    for (std::size_t i = 0; i < s.lamp_cubes.size(); ++i) {
        const LampCube& cube = s.lamp_cubes[i];
        auto& reach = gpu.lamp_reach;
        zone_point_reach(b.solid, b.draws, b.chunks, cube.light, cube.radius, reach, true);
        gpu.lamp_cutouts[i] = reach.cutouts;
        gpu.lamp_moving[i] = reach.moving;
        // This frame's faces of it (LampCube::first_face, face_count: a cube takes three frames).
        const std::uint32_t last = std::min(cube.first_face + cube.face_count, kPointShadowFaces);
        for (std::uint32_t face = cube.first_face; face < last; ++face)
            lamp_face(reach.chunks, cube.slot, cube.light, cube.radius, face, true);
    }
    // A moving light's cube has no cache: the zone round it, its animated parts at this frame's pose, cleared first.
    for (const LampLive& live : s.lamp_live) {
        if (live.moving_light) {
            auto& reach = gpu.lamp_reach;
            zone_point_reach(b.solid, b.draws, b.chunks, live.light, live.radius, reach, false);
            for (std::uint32_t face = 0; face < kPointShadowFaces; ++face)
                lamp_face(reach.chunks, live.cube, live.light, live.radius, face, true);
        } else if (!live.moving.empty()) {
            for (std::uint32_t face = 0; face < kPointShadowFaces; ++face)
                lamp_face(live.moving, live.cube, live.light, live.radius, face, false);
        }
    }

    // The reflection (ZoneRenderer::prepare_reflection): the plain draws above the water, from its mirrored view.
    if (mirrored) {
        const float height = s.mirror->height;
        const auto& reflected = s.mirror->view_proj;
        const Frustum volume = frustum_from(reflected);
        const auto first = static_cast<std::uint32_t>(runs.size());
        const glm::vec4 daylight = l.sky + l.light * 0.4f;
        for (const auto& d : b.draws) {
            if (!zone_mirror_draw(d, gpu.distant)) continue;
            const ZoneMirrorPush push{reflected, {height, static_cast<float>(d.frame_slots.front()), 0.0f, 0.0f},
                                      daylight};
            zone_draw_runs(d, b.chunks, lod, kSceneLod,
                           [&](const ZoneChunk& c) { return zone_mirror_chunk(c, height, volume); },
                           [&](const ZoneRun& r) { add(d, r, &push, sizeof(push), 0u); });
        }
        z.mirror = {first, static_cast<std::uint32_t>(runs.size()) - first};
        if (z.mirror.count) z.mirror_slot = gpu.mirror_slot;
    }
    if (!z.mirror.count) {
        // No reflection in the slot this frame: zone.frag reads none.
        gpu.scene.lighting.special_ambient.w = gpu.casters.lighting.special_ambient.w = 0.0f;
        gpu.scene.lighting.direction.w = gpu.casters.lighting.direction.w = 0.0f;
    }

    // The animated objects' motions and this frame's lamp constants (their flicker by the clock).
    if (!b.motions.empty())
        zone_motion_rows(b.motions, b.animations, ms, consecutive, gpu.poses, gpu.last_rows, gpu.motion_rows);
    gpu.lamp_constants = actor_lamp_constants(b.particle_lamps.lights, l);

    z.vertices = gpu.vertices;
    z.instances = gpu.instances;
    z.indices = gpu.indices;
    z.scene = &gpu.scene;
    z.scene_bytes = sizeof(gpu.scene);
    if (cascades) {
        z.caster_scene = &gpu.casters;
        z.caster_scene_bytes = sizeof(gpu.casters);
    }
    if (!b.motions.empty()) {
        z.motions = gpu.motion_rows.data();
        z.motion_bytes = static_cast<std::uint32_t>(gpu.motion_rows.size() * sizeof(ZoneMotionRow));
    }
    for (int i = 0; i < 3; ++i) z.grid[i] = gpu.grid[i];
    z.ground_layers = gpu.ground_layers;
    // This frame's shadow entries (none past those given), as the zone renderer's share_light_grid.
    std::fill(gpu.lamp_shadows.begin(), gpu.lamp_shadows.end(), kNoLampShadow);
    std::copy_n(s.lamp_shadows.begin(), std::min(s.lamp_shadows.size(), gpu.lamp_shadows.size()),
                gpu.lamp_shadows.begin());
    z.lamp_shadows = gpu.lamp_shadows.data();
    z.lamp_shadow_bytes = static_cast<std::uint32_t>(gpu.lamp_shadows.size() * sizeof(std::int32_t));
    z.lamp_constants = gpu.lamp_constants.data();
    z.lamp_constant_bytes = static_cast<std::uint32_t>(gpu.lamp_constants.size() * sizeof(glm::vec4));
    z.textures = gpu.textures.data();
    z.texture_count = static_cast<std::uint32_t>(gpu.textures.size());
    z.runs = runs.data();
    z.run_count = static_cast<std::uint32_t>(runs.size());
    z.opaque_at = s.opaque_at;
    z.translucent_at = std::max(s.translucent_at, s.opaque_at);
    return &z;
}

} // namespace hailstone::render
