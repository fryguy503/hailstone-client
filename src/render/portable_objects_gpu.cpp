#include "render/portable_objects_gpu.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <utility>

#include "core/file_writer.h"
#include "core/log.h"
#include "render/actor_lamps.h"
#include "render/point_shadows.h"
#include "render/renderer.h"
#include "render/scene_lighting.h"
#include "render/texture_prepare.h"

namespace hailstone::render {

namespace {

// At most this many models on the file thread at once, as the draws' path's texture reads.
constexpr std::size_t kLoading = 4;

} // namespace

PortableObjects::Gpu::Gpu(Renderer& owner, core::FileWriter& reader) : renderer(owner), files(reader) {
    // Slot 0 is plain white, for anything that fails to load (ObjectRenderer's).
    const std::uint32_t white_pixel = 0xffffffffu;
    textures.push_back(renderer.texture(1, 1, std::as_bytes(std::span(&white_pixel, 1))));
}

PortableObjects::Gpu::~Gpu() {
    // A read still on the file thread owns its inputs and finishes into a future no one collects.
    for (const auto& model : models) {
        renderer.release(model.vertices);
        renderer.release(model.indices);
    }
    for (const auto texture : textures) renderer.release(texture);
    for (const auto buffer : grid_buffers) renderer.release(buffer);
}

int PortableObjects::Gpu::add(assets::Mesh mesh, FileReader read, float radius) {
    auto& model = models.emplace_back();
    model.bounds.radius = radius; // a scheduling hint until it is built
    waiting.push_back({models.size() - 1, std::move(mesh), std::move(read)});
    return static_cast<int>(models.size() - 1);
}

void PortableObjects::Gpu::start(Waiting job) {
    Loading next;
    next.model = job.model;
    // The keys reserved here, on the frame's thread; the bytes read and decoded on the file thread.
    std::vector<ObjectTextureSource> sources;
    list_object_texture_sources(job.mesh, slots, sources);
    for (const auto& s : sources) {
        if (s.color) reading.insert(s.key);
        if (s.maps) {
            reading.insert(s.normal_key);
            reading.insert(s.roughness_key);
        }
    }
    next.result = files.read([mesh = std::move(job.mesh), read = std::move(job.read),
                              sources = std::move(sources)]() mutable {
        Built built;
        built.geometry = build_object_geometry(mesh);
        std::vector<assets::Vertex>().swap(mesh.vertices); // only the packed vertices are needed from here on
        for (auto& s : sources) {
            try {
                if (read) s.bytes = read(s.name);
                s.decode(false); // the mip chain on the CPU, as the zone's for the module
            } catch (const std::exception& e) {
                log::warn("object texture {}: {}", s.name, e.what());
                s.bytes.reset();
            }
        }
        built.mesh = std::move(mesh);
        built.sources = std::move(sources);
        return built;
    });
    loading.push_back(std::move(next));
}

bool PortableObjects::Gpu::install(Loading& job) {
    if (!job.built) {
        if (job.result.wait_for(std::chrono::seconds{0}) != std::future_status::ready) return false;
        job.built = job.result.get();
        // Each texture into the next slot; one that failed, or past the module's table, stays on slot 0 (white).
        const auto put = [&](const std::string& key, std::optional<assets::Image>& image, bool prepared) {
            reading.erase(key);
            if (!image) return;
            if (!prepared)
                if (auto ready = prepare_texture_image(*image, TextureUse::Data, false)) image = std::move(ready);
            if (textures.size() < rhi::Objects::kMaxTextures && texture_image_complete(*image)) {
                slots[key] = static_cast<std::uint32_t>(textures.size());
                textures.push_back(renderer.image(std::move(*image)));
            }
            image.reset();
        };
        for (auto& s : job.built->sources) {
            if (s.color) {
                if (!s.image) log::warn("object texture {}: {}", s.name, s.error.empty() ? "not found" : s.error);
                put(s.key, s.image, true);
            }
            if (s.maps) {
                put(s.normal_key, s.normal, false);
                put(s.roughness_key, s.roughness, false);
            }
        }
    }
    auto& built = *job.built;
    // A key another model is still reading: its slot is not known yet, so the parts wait for it.
    bool deferred = false;
    auto built_parts = build_object_parts(built.mesh, [&](const std::string& key) {
        if (reading.contains(key)) deferred = true;
        const auto it = slots.find(key);
        return it == slots.end() ? 0u : it->second;
    });
    if (deferred) return false;
    auto& model = models[job.model];
    model.front_ccw = built.mesh.front_ccw;
    model.bounds = built.geometry.bounds;
    model.flames = std::move(built.geometry.flames);
    if (built.geometry.vertices.empty() || built.mesh.indices.empty() || built_parts.empty()) return true;
    model.vertices = renderer.raw(std::as_bytes(std::span(built.geometry.vertices)));
    model.indices = renderer.indices(built.mesh.indices);
    set_object_parts(model, std::move(built_parts));
    return true;
}

void PortableObjects::Gpu::advance() {
    std::erase_if(loading, [&](Loading& job) { return install(job); });
    // The placed models first, those in view before those out of it, the previewed and transient before all.
    while (loading.size() < kLoading && !waiting.empty()) {
        const auto next = std::max_element(waiting.begin(), waiting.end(), [&](const Waiting& a, const Waiting& b) {
            return models[a.model].priority < models[b.model].priority;
        });
        if (models[next->model].priority == 0) break;
        auto job = std::move(*next);
        waiting.erase(next);
        start(std::move(job));
    }
    pending_visible = 0;
    for (const auto& job : waiting)
        if (models[job.model].priority >= 2) ++pending_visible;
    for (const auto& job : loading)
        if (models[job.model].priority >= 2) ++pending_visible;
    for (auto& model : models) model.priority = 0;
}

void PortableObjects::Gpu::set_zone_lights(std::span<const assets::PointLight> lights) {
    const auto equal = [](const assets::PointLight& a, const assets::PointLight& b) {
        return a.position == b.position && a.color == b.color && a.radius == b.radius;
    };
    const bool same = lights.size() == zone_lights.size() &&
                      std::equal(lights.begin(), lights.end(), zone_lights.begin(), equal);
    if (same && (grid_buffers[0].id || lights.empty())) return;
    zone_lights.assign(lights.begin(), lights.end());
    for (auto& buffer : grid_buffers) renderer.release(std::exchange(buffer, {}));
    if (zone_lights.empty()) return;
    // As ZoneRenderer::prepare_light_grid, with no light's shadow key, as the characters' (render/portable_actors.cpp):
    // the frame gives each light's shadow entry by its number (render/lamp_shadow_plan.h).
    grid = build_light_grid(zone_lights);
    const std::vector<float> keys(zone_lights.size(), 0.0f);
    const auto header = light_grid_lights(grid, zone_lights, keys);
    pad_light_grid(grid);
    grid_buffers[0] = renderer.raw(header);
    grid_buffers[1] = renderer.raw(std::as_bytes(std::span(grid.cells)));
    grid_buffers[2] = renderer.raw(std::as_bytes(std::span(grid.indices)));
    lamp_shadows.assign(zone_lights.size(), kNoLampShadow);
}

const rhi::Objects* gpu_finish(PortableObjects::Gpu& g, const PortableObjectsScene& s) {
    using Objects = rhi::Objects;
    if (!s.lighting) {
        g.instances.clear();
        return nullptr;
    }
    g.matrices.resize(Objects::kMaxInstances);
    const auto model_for = [&](int handle) -> const ObjectModel* {
        const auto index = static_cast<std::size_t>(handle);
        return index < g.models.size() && g.models[index].drawable() ? &g.models[index] : nullptr;
    };
    plan_object_instances(g.instances, model_for, &s.view_proj, Objects::kMaxInstances, nullptr, g.matrices, {},
                          g.plan);
    g.instances.clear();
    if (g.plan.prepared.empty()) return nullptr;
    const auto ms = static_cast<std::uint64_t>(std::max(0.0, s.seconds) * 1000.0);
    const auto& lighting = *s.lighting;
    const bool modern = lighting.params.x > 0.5f;

    auto& parts = g.parts;
    parts.clear();
    const auto add = [&](const ObjectPart& part, const ObjectPrepared& p, const ObjectPush& push, ObjectPass pass) {
        const auto& model = static_cast<const PortableObjects::Gpu::Model&>(*p.model);
        auto& out = parts.emplace_back();
        out.vertices = model.vertices;
        out.indices = model.indices;
        out.first_index = part.first_index;
        out.index_count = part.index_count;
        static_assert(sizeof(push) == sizeof(out.push));
        std::memcpy(out.push, &push, sizeof(push));
        out.pass = static_cast<std::uint32_t>(pass);
        out.two_sided = part.two_sided ? 1u : 0u;
        out.front_ccw = model.front_ccw ? 1u : 0u;
    };
    const auto range_from = [&](std::size_t first) {
        return rhi::ObjectRange{static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(parts.size() - first)};
    };
    // The scene's passes as ObjectRenderer::draw_prepared orders them: the opaque parts of those in view, then the
    // blended ones back to front (the module's depth conventional) and the additive ones.
    plan_object_visible(g.plan.prepared, s.view_proj, ObjectPhase::All, false, g.visible, g.blended);
    const ObjectPush scene = object_scene_push(s.view_proj, s.eye, s.view, s.brightness);
    const auto pass_parts = [&](int pass, const std::vector<ObjectVisible>& order) {
        for (const auto& v : order) {
            const ObjectPrepared& p = *v.prepared;
            for (const auto& part : p.model->parts) {
                if (!object_part_drawn(part, pass, s.hide_flames)) continue;
                ObjectPush pc = scene;
                object_part_push(pc, part, p, s.view, modern, s.brightness, ms);
                add(part, p, pc, part.pass);
            }
        }
    };
    auto& o = g.objects;
    o = {};
    std::size_t first = parts.size();
    pass_parts(0, g.visible);
    o.opaque = range_from(first);
    first = parts.size();
    pass_parts(1, g.blended);
    pass_parts(2, g.visible);
    o.translucent = range_from(first);

    // The casters (ObjectRenderer::draw_layer): those that reach a layer, their opaque and alpha-tested parts.
    const auto casters = [&](ObjectPush pc) {
        for (const ObjectPrepared* p : g.casters)
            for (const auto& part : p->model->parts) {
                if (!part.casts(false)) continue;
                ObjectPush push = pc;
                object_caster_push(push, part, *p, ms);
                add(part, *p, push, ObjectPass::Opaque);
            }
    };
    // The sun's cascades: culled by each cascade's own volume, drawn with its matrix moved into its quarter.
    const auto cascades = std::min<std::size_t>(s.cascades.size(), Objects::kMaxCascades);
    for (std::size_t c = 0; c < cascades; ++c) {
        const auto& view = s.cascades[c];
        ObjectPush cull{};
        cull.view_proj = view.cull;
        plan_object_layer_casters(g.plan.prepared, lighting, std::min(view.cascade, Objects::kMaxCascades - 1), cull,
                                  g.casters);
        first = parts.size();
        ObjectPush pc{};
        pc.view_proj = view.view_proj;
        pc.fog = glm::vec4(kNoFogStart, kNoFogEnd, 0.0f, 1.0f);
        casters(pc);
        o.cascades[c] = {range_from(first), view.x, view.y, view.width, view.height};
    }
    o.cascade_count = static_cast<std::uint32_t>(cascades);
    // The reflection (ObjectRenderer::draw_reflection), with the reflection quality on.
    if (modern && s.reflections && s.mirror) {
        const ObjectPush pc = object_layer_push(lighting, 0, &s.mirror->view_proj, s.mirror->height);
        plan_object_layer_casters(g.plan.prepared, lighting, 0, pc, g.casters);
        first = parts.size();
        casters(pc);
        o.mirror = range_from(first);
    }

    // The lamps' live cubes and the moving lights' (ObjectRenderer::draw_point_shadow): face by face the casters whose
    // bounds reach the light and that face, their opaque and alpha-tested parts.
    for (const LampLive& live : s.lamp_live) {
        g.lamp_casters.clear();
        for (std::size_t i = 0; i < g.plan.prepared.size(); ++i) {
            const auto& p = g.plan.prepared[i];
            if (!p.casts() || !sphere_in_reach(p.bounds, live.light, live.radius)) continue;
            g.lamp_casters.add(i, point_shadow_faces(live.light, p.bounds.center, p.bounds.radius));
        }
        for (std::uint32_t face = 0; face < kPointShadowFaces; ++face) {
            if (g.lamp_casters[face].empty() || o.lamp_face_count == Objects::kMaxLampFaces) continue;
            ObjectPush pc{};
            pc.fog_color = glm::vec4(live.light, live.radius);
            pc.camera_pos = glm::vec4(kPointShadowFaceScale, kPointShadowNear, static_cast<float>(face), 0.0f);
            first = parts.size();
            for (const std::size_t i : g.lamp_casters[face]) {
                const auto& p = g.plan.prepared[i];
                for (const auto& part : p.model->parts) {
                    if (!part.casts(false)) continue;
                    ObjectPush push = pc;
                    object_caster_push(push, part, p, ms);
                    add(part, p, push, ObjectPass::Opaque);
                }
            }
            if (parts.size() > first) o.lamp_faces[o.lamp_face_count++] = {range_from(first), live.cube, face};
        }
    }

    // The zone's lamps, in the modern lighting (as the characters'): the grid and this frame's constants.
    if (modern && g.grid_buffers[0].id) {
        g.lamp_constants = actor_lamp_constants(g.zone_lights, lighting);
        for (int i = 0; i < 3; ++i) o.grid[i] = g.grid_buffers[i];
        std::fill(g.lamp_shadows.begin(), g.lamp_shadows.end(), kNoLampShadow);
        std::copy_n(s.lamp_shadows.begin(), std::min(s.lamp_shadows.size(), g.lamp_shadows.size()),
                    g.lamp_shadows.begin());
        o.lamp_shadows = g.lamp_shadows.data();
        o.lamp_shadow_bytes = static_cast<std::uint32_t>(g.lamp_shadows.size() * sizeof(std::int32_t));
        o.lamp_constants = g.lamp_constants.data();
        o.lamp_constant_bytes = static_cast<std::uint32_t>(g.lamp_constants.size() * sizeof(glm::vec4));
    }
    o.matrices = g.matrices.data();
    o.matrix_bytes = static_cast<std::uint32_t>(g.plan.prepared.size() * sizeof(glm::mat4));
    static_assert(sizeof(SceneLighting) % 16 == 0);
    o.lighting = s.lighting;
    o.lighting_bytes = sizeof(SceneLighting);
    o.textures = g.textures.data();
    o.texture_count = static_cast<std::uint32_t>(g.textures.size());
    o.parts = parts.data();
    o.part_count = static_cast<std::uint32_t>(parts.size());
    o.opaque_at = s.opaque_at;
    o.translucent_at = std::max(s.translucent_at, s.opaque_at);
    return o.part_count ? &o : nullptr;
}

} // namespace hailstone::render
