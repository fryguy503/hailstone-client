#include "render/portable_objects.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <future>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "assets/texture_overrides.h"
#include "assets/zone_fires.h"
#include "core/file_writer.h"
#include "core/log.h"
#include "render/caster_bounds.h"
#include "render/culling.h"
#include "render/material_state.h"
#include "render/portable_objects_gpu.h"
#include "render/renderer.h"

namespace hailstone::render {
namespace {

using Preview = PortableObjects::Preview;
using TextureKey = std::tuple<std::string, assets::EqgShader, assets::BlendMode, bool>;

struct Source {
    PortableObjects::FileReader read;
    std::string name;
    MaterialState state;
    bool additive_by_alpha;

    assets::Image decode(Preview preview) const {
        const bool opaque = state.alpha_unused();
        std::optional<assets::Image> image;
        try {
            if (read && !name.empty()) {
                image = assets::decode_game_texture(name, read(name),
                    {.palette_index0_transparent = state.masked_texture, .wld_bmp_rows = true, .reads_alpha = !opaque});
            }
            if (image && image->format != assets::PixelFormat::RGBA8) *image = assets::to_rgba8(*image);
        } catch (const std::exception& e) {
            log::debug("Object texture {}: {}", name, e.what());
            image.reset();
        }
        if (!image || image->mips.empty() || !image->width || !image->height ||
            image->mips.front().size() != std::size_t{image->width} * image->height * 4) {
            image.emplace();
            image->width = image->height = 1;
            image->mips.emplace_back(4, std::byte{255});
        }
        image->mips.resize(1);
        if (opaque) assets::make_opaque(*image);
        else assets::remove_color_key(*image);

        // The renderer has a fixed cutout threshold and alpha-weighted additive blending. Bake the
        // authored alpha test, opacity and ONE/ONE additive convention into the texture.
        auto& pixels = image->mips.front();
        const bool solid = (state.pass == 2 && !additive_by_alpha) || (state.pass == 0 && state.alpha_ref > 0);
        const auto marker = preview == Preview::Allowed ? glm::vec3(0.04f, 0.8f, 0.16f)
                                                        : glm::vec3(0.85f, 0.035f, 0.02f);
        if (solid || state.alpha_ref > 0 || state.opacity != 1 || preview != Preview::None) {
            for (std::size_t i = 0; i < pixels.size(); i += 4) {
                const float a = std::to_integer<std::uint8_t>(pixels[i + 3]);
                pixels[i + 3] = a < state.alpha_ref * 255.0f ? std::byte{} : solid ? std::byte{255} :
                                static_cast<std::byte>(std::lround(a * state.opacity));
                // Match object.frag's placement cue without filling holes in a masked texture.
                if (preview != Preview::None) {
                    for (int c = 0; c < 3; ++c) {
                        const float v = std::to_integer<std::uint8_t>(pixels[i + c]) * 0.4f + marker[c] * 153.0f;
                        pixels[i + c] = static_cast<std::byte>(std::lround(v));
                    }
                }
            }
        }
        return std::move(*image);
    }
};

struct Texture {
    rhi::Texture gpu;
    bool pending = false;
};
struct Surface {
    std::shared_ptr<const Source> source;
    std::array<Texture, 3> variants{}; // Generate placement colours only for objects actually previewed.
    Texture& texture(Preview preview) { return variants[static_cast<std::size_t>(preview)]; }
};
struct Part {
    std::uint32_t first, count, delay;
    rhi::Blend blend;
    std::vector<Surface*> frames;
    float near_distance, far_distance;
    bool flame = false;
};
struct Model {
    float radius = 0;
    std::vector<rhi::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Part> parts;
    std::vector<assets::FlameBox> flames;
    rhi::Buffer vb, ib;
    int priority = 0;
    Preview preview = Preview::None;
};
struct Placement {
    std::size_t model;
    glm::mat4 transform;
    Preview preview;
    bool transient;
    bool visible = false;
};
struct Blended {
    rhi::Draw draw;
    float distance;
};
struct Read {
    Texture* target;
    std::future<assets::Image> result;
};

} // namespace

struct PortableObjects::Data {
    Data(Renderer& owner, core::FileWriter& reader) : renderer(owner), files(reader) {}
    ~Data() {
        for (const auto& model : models) {
            renderer.release(model.vb);
            renderer.release(model.ib);
        }
        for (const auto& entry : surfaces)
            for (const auto& texture : entry.second.variants) renderer.release(texture.gpu);
    }

    Renderer& renderer;
    core::FileWriter& files;
    std::vector<Model> models;
    std::map<TextureKey, Surface> surfaces;
    std::vector<Read> reads;
    std::vector<Placement> placements;
    std::vector<Blended> blended;
    std::vector<assets::ZoneFire> fires;
    std::size_t waiting = 0;

    // Only the frame touches GPU resources. Discarding a zone abandons packaged-task
    // futures without waiting. Queued reads have no pointers back into this object.
    void collect() {
        std::erase_if(reads, [&](Read& read) {
            if (read.result.wait_for(std::chrono::seconds{0}) != std::future_status::ready) return false;
            auto image = read.result.get();
            read.target->gpu = renderer.material_texture(image.width, image.height, image.mips.front());
            read.target->pending = false;
            return true;
        });
    }

    bool request(Model& model, Preview preview) {
        bool ready = true;
        for (const auto& part : model.parts) {
            for (auto* frame : part.frames) {
                auto& texture = frame->texture(preview);
                if (texture.gpu.id) continue;
                ready = false;
                if (texture.pending) continue;
                if (reads.size() >= 4) return false;
                std::weak_ptr<const Source> weak = frame->source;
                reads.push_back({&texture, files.read([weak, preview] {
                    auto source = weak.lock();
                    return source ? source->decode(preview) : assets::Image{};
                })});
                texture.pending = true;
            }
        }
        return ready;
    }

    void advance() {
        collect();
        waiting = 0;
        int uploads = 0;
        // Prioritise in-view missiles and the placement ghost, then visible models and finally
        // other active placements. A model with hundreds of copies still consumes one slot.
        for (int priority = 3; priority > 0; --priority) {
            for (auto& model : models) {
                if (model.priority != priority) continue;
                const bool preview_ready = model.preview == Preview::None || request(model, model.preview);
                if (!model.ib.id && uploads < 2 && request(model, Preview::None)) {
                    if (!model.vb.id) model.vb = renderer.vertices(model.vertices);
                    model.ib = renderer.indices(model.indices);
                    // Renderer keeps recovery copies for a device restart.
                    std::vector<rhi::Vertex>().swap(model.vertices);
                    std::vector<std::uint32_t>().swap(model.indices);
                    ++uploads;
                }
                if (priority > 1 && (!model.ib.id || !preview_ready)) ++waiting;
                model.priority = 0;
                model.preview = Preview::None;
            }
        }
    }
};

PortableObjects::PortableObjects(Renderer& renderer) : PortableObjects(renderer, core::file_writer()) {}
PortableObjects::PortableObjects(Renderer& renderer, core::FileWriter& files)
    : data_(std::make_unique<Data>(renderer, files)) {
    if (renderer.draws_objects()) gpu_ = std::make_unique<Gpu>(renderer, files);
}
PortableObjects::~PortableObjects() = default;

void PortableObjects::clear_models() {
    if (gpu_) gpu_ = std::make_unique<Gpu>(data_->renderer, data_->files);
    data_ = std::make_unique<Data>(data_->renderer, data_->files);
}

bool PortableObjects::drawable(int handle) const {
    if (handle < 0) return false;
    const auto index = static_cast<std::size_t>(handle);
    if (gpu_) return index < gpu_->models.size() && gpu_->models[index].drawable();
    return index < data_->models.size() && data_->models[index].ib.id != 0;
}

std::size_t PortableObjects::visible_pending() const { return gpu_ ? gpu_->pending_visible : data_->waiting; }

void PortableObjects::set_zone_lights(std::span<const assets::PointLight> lights) {
    if (gpu_) gpu_->set_zone_lights(lights);
}

const rhi::Objects* PortableObjects::finish(const PortableObjectsScene& scene) {
    return gpu_ ? gpu_finish(*gpu_, scene) : nullptr;
}

int PortableObjects::stream_model(assets::Mesh mesh, FileReader read, float radius) {
    if (gpu_) {
        if (mesh.indices.empty() || mesh.vertices.empty() ||
            gpu_->models.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()))
            return -1;
        return gpu_->add(std::move(mesh), std::move(read), radius);
    }
    if (mesh.indices.empty() || mesh.vertices.empty() || data_->models.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return -1;
    Model model;
    model.radius = radius;
    // mesh_flames consumes complete triangle ranges, so remove malformed parts first.
    std::erase_if(mesh.parts, [&](const auto& p) {
        return p.material >= mesh.materials.size() || !p.index_count || p.index_count % 3 ||
               std::uint64_t{p.first_index} + p.index_count > mesh.indices.size();
    });
    for (const auto& p : mesh.parts) {
        const auto& m = mesh.materials[p.material];
        const auto state = material_state(m);
        if (!state.draw || m.blend == assets::BlendMode::Invisible || m.effect.empty_overlay || m.frames.empty())
            continue;
        const auto first = mesh.indices.begin() + p.first_index;
        if (std::any_of(first, first + p.index_count, [&](auto index) { return index >= mesh.vertices.size(); }))
            continue;
        const auto blend = state.pass == 2 ? rhi::Blend::Additive : state.pass == 1 ? rhi::Blend::Alpha :
                           state.alpha_ref > 0 ? rhi::Blend::Cutout : rhi::Blend::Opaque;
        Part part{p.first_index, p.index_count, m.frame_delay_ms, blend, {}, p.lod_near, p.lod_far};
        part.flame = assets::flame_material_hue(m) != assets::FlameHue::None;
        for (const auto& name : m.frames) {
            auto [it, created] = data_->surfaces.try_emplace(
                TextureKey{assets::texture_identity(name, m.item_archive), m.eqg_shader, m.blend, m.additive_by_alpha});
            if (created) it->second.source = std::make_shared<Source>(Source{read, name, state, m.additive_by_alpha});
            part.frames.push_back(&it->second);
        }
        model.parts.push_back(std::move(part));
    }
    if (model.parts.empty()) return -1;
    if (std::any_of(model.parts.begin(), model.parts.end(), [](const Part& p) { return p.flame; }))
        model.flames = assets::mesh_flames(mesh);
    model.vertices.reserve(mesh.vertices.size());
    for (const auto& v : mesh.vertices) {
        model.vertices.push_back({v.position.x, v.position.y, v.position.z, v.uv.x, v.uv.y, 255, 255, 255, 255,
                                  v.normal.x, v.normal.y, v.normal.z, 1.0f});
        model.radius = std::max(model.radius, glm::length(v.position));
    }
    model.indices = std::move(mesh.indices);
    data_->models.push_back(std::move(model));
    return static_cast<int>(data_->models.size() - 1);
}

void PortableObjects::place(int handle, const glm::mat4& transform, Preview preview, bool transient) {
    const auto count = gpu_ ? gpu_->models.size() : data_->models.size();
    if (handle < 0 || static_cast<std::size_t>(handle) >= count) return;
    data_->placements.push_back({static_cast<std::size_t>(handle), transform, preview, transient});
}

bool PortableObjects::in_lamp_reach(const glm::vec3& light, float radius) const {
    if (!gpu_) return false;
    return std::any_of(gpu_->instances.begin(), gpu_->instances.end(), [&](const auto& instance) {
        const auto& model = gpu_->models[static_cast<std::size_t>(instance.model)];
        return instance.placement_preview == ObjectPlacementPreview::None && model.casts &&
               sphere_in_reach(transform_sphere(instance.transform, model.bounds), light, radius);
    });
}

std::uint64_t PortableObjects::shadow_signature(const Frustum& view, double seconds) const {
    if (!gpu_) return 0;
    const auto ms = static_cast<std::uint64_t>(std::max(0.0, seconds) * 1000.0);
    std::uint64_t signature = 0;
    for (const auto& instance : gpu_->instances) {
        const auto& model = gpu_->models[static_cast<std::size_t>(instance.model)];
        if (instance.placement_preview != ObjectPlacementPreview::None || !model.casts) continue;
        const auto bounds = transform_sphere(instance.transform, model.bounds);
        if (box_in_frustum(view, sphere_box(bounds.center, bounds.radius)))
            signature += object_shadow_hash(model, instance.transform, ms);
    }
    return signature;
}

void PortableObjects::append(std::vector<rhi::Draw>& draws, const glm::mat4& vp, const glm::vec3& eye, double seconds,
                             bool modern) {
    auto& d = *data_;
    const auto frustum = frustum_from(vp);
    if (gpu_) {
        // The module draws them (finish): rank the models to read, read them, and keep the placements for finish.
        auto& g = *gpu_;
        d.fires.clear();
        for (const auto& p : d.placements) {
            auto& model = g.models[p.model];
            const auto bounds = transform_sphere(p.transform, model.bounds);
            const bool visible = box_in_frustum(frustum, sphere_box(bounds.center, bounds.radius));
            const bool urgent = p.transient || p.preview != Preview::None;
            model.priority = std::max(model.priority, !visible ? 1 : urgent ? 3 : 2);
        }
        g.advance();
        g.instances.clear();
        for (const auto& p : d.placements) {
            const auto& model = g.models[p.model];
            if (!model.drawable()) continue;
            // Offscreen torches can light visible walls. The placement ghost glows only by itself.
            if (modern) {
                for (const auto& box : model.flames) {
                    auto& fire = d.fires.emplace_back(assets::place_flame(box, p.transform));
                    fire.visual_only = p.preview != Preview::None;
                }
            }
            ObjectInstance instance;
            instance.model = static_cast<int>(p.model);
            instance.transform = p.transform;
            instance.placement_preview = static_cast<ObjectPlacementPreview>(p.preview);
            instance.transient = p.transient;
            g.instances.push_back(instance);
        }
        d.placements.clear();
        return;
    }
    for (auto& p : d.placements) {
        auto& model = d.models[p.model];
        const auto bounds = transform_sphere(p.transform, {glm::vec3(0), model.radius});
        p.visible = box_in_frustum(frustum, sphere_box(bounds.center, bounds.radius));
        if (model.ib.id && p.preview == Preview::None) continue;
        const bool urgent = p.transient || p.preview != Preview::None;
        model.priority = std::max(model.priority, !p.visible ? 1 : urgent ? 3 : 2);
        if (p.preview != Preview::None) model.preview = p.preview;
    }
    d.advance();
    const auto ms = static_cast<std::uint64_t>(std::max(0.0, seconds) * 1000.0);
    d.blended.clear();
    d.fires.clear();
    for (const auto& p : d.placements) {
        const auto& model = d.models[p.model];
        if (!model.ib.id) continue;
        // Offscreen torches can light visible walls. The placement ghost glows only by itself.
        if (modern) {
            for (const auto& box : model.flames) {
                auto& fire = d.fires.emplace_back(assets::place_flame(box, p.transform));
                fire.visual_only = p.preview != Preview::None;
            }
        }
        if (!p.visible) continue;
        const glm::mat4 transform = vp * p.transform;
        const auto delta = glm::vec3(p.transform[3]) - eye;
        const float distance = glm::dot(delta, delta);
        for (const auto& part : model.parts) {
            if (modern && part.flame) continue;
            if (distance < part.near_distance * part.near_distance ||
                (part.far_distance > 0 && distance >= part.far_distance * part.far_distance)) continue;
            auto* frame = part.frames[texture_frame(ms, part.delay, part.frames.size())];
            const auto texture = frame->texture(p.preview).gpu;
            if (!texture.id) continue;
            const bool blended = part.blend == rhi::Blend::Alpha || part.blend == rhi::Blend::Additive;
            auto& draw = blended ? d.blended.emplace_back(Blended{{}, distance}).draw : draws.emplace_back();
            draw.vertices = model.vb;
            draw.indices = model.ib;
            draw.texture = texture;
            draw.first_index = part.first;
            draw.index_count = part.count;
            draw.blend = part.blend;
            if (modern) {
                // In local space the first three light vectors carry the model rows.
                for (int j = 0; j < 3; ++j)
                    for (int k = 0; k < 4; ++k) draw.light[j * 4 + k] = p.transform[k][j];
                draw.light[15] = 10.0f;
            }
            std::copy_n(glm::value_ptr(transform), 16, draw.transform);
        }
    }
    std::sort(d.blended.begin(), d.blended.end(), [](const Blended& a, const Blended& b) {
        return a.distance > b.distance;
    });
    for (const auto& entry : d.blended) draws.push_back(entry.draw);
    d.placements.clear();
}

void PortableObjects::prepared_fires(std::vector<assets::ZoneFire>& out) const {
    out.insert(out.end(), data_->fires.begin(), data_->fires.end());
}

} // namespace hailstone::render
