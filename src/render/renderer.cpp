#include "render/renderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "assets/texture.h"
#include "core/file_writer.h"
#include "core/frame_sections.h"
#include "core/profile.h"
#include "core/worker_pool.h"
#include "render/device_status.h"
#include "render/point_shadows.h"
#include "render/texture_prepare.h"

namespace hailstone::render {
namespace {

std::size_t image_bytes(std::uint32_t w, std::uint32_t h) {
    if (!w || !h || std::numeric_limits<std::size_t>::max() / 4 / w < h)
        throw std::invalid_argument("Invalid renderer image extent");
    return static_cast<std::size_t>(w) * h * 4;
}

[[noreturn]] void fail(const char* stage, const rhi::Error& error) {
    const std::string reason(error.text, std::find(std::begin(error.text), std::end(error.text), '\0'));
    const auto message = std::string(stage) + ": " + reason;
    if (error.status == rhi::Status::DeviceLost) throw DeviceLost(message);
    throw std::runtime_error(message);
}

bool vertex_kind(rhi::BufferKind kind) {
    return kind == rhi::BufferKind::Vertex || kind == rhi::BufferKind::FrameVertex;
}

struct Resource {
    std::vector<std::byte> data; // empty for a FrameVertex buffer
    std::uint64_t bytes = 0;     // a buffer's
    std::uint32_t width = 0, height = 0; // A nonzero width denotes a texture.
    rhi::BufferKind kind = rhi::BufferKind::Vertex;
    std::uint64_t native = 0;
    bool material = false;
    std::uint32_t lowest = 0, highest = 0;
    assets::Image image; // Renderer::image's, its levels in place of `data`
};

bool block_format(assets::PixelFormat format) { return format != assets::PixelFormat::RGBA8; }

// The live resources by handle. A handle names its slot (the low 32 bits) and the slot's generation (the high ones,
// from 1, so no handle is 0 and none comes back after its release), so finding one is an index and a compare: the
// frame's checks and translations look up every zone run, object part, character part and draw. The interface is the
// map's that this replaced (find/end/->first/->second), entries by pointer.
class ResourceTable {
public:
    struct Entry {
        std::uint64_t first = 0; // the handle; 0 in a free slot
        Resource second;
    };
    using iterator = Entry*;

    iterator end() const { return nullptr; }
    iterator find(std::uint64_t id) {
        const auto slot = slot_of(id);
        return id && slot < entries_.size() && entries_[slot].first == id ? &entries_[slot] : nullptr;
    }
    const Entry* find(std::uint64_t id) const { return const_cast<ResourceTable*>(this)->find(id); }
    Resource& at(std::uint64_t id) {
        auto* e = find(id);
        if (!e) throw std::out_of_range("Unknown renderer handle");
        return e->second;
    }
    const Resource& at(std::uint64_t id) const { return const_cast<ResourceTable*>(this)->at(id); }
    // The new entry, valid until the next emplace.
    iterator emplace(Resource r) {
        std::uint32_t slot;
        if (!free_.empty()) {
            slot = free_.back();
            free_.pop_back();
        } else {
            if (entries_.size() >= kMaxSlots) throw std::length_error("Too many renderer resources");
            slot = static_cast<std::uint32_t>(entries_.size());
            entries_.emplace_back();
            generations_.push_back(0);
        }
        auto& e = entries_[slot];
        auto& generation = generations_[slot];
        generation = generation == kLastGeneration ? 1 : generation + 1; // never 0: an id is not 0
        e.first = (std::uint64_t{generation} << kSlotBits) | slot;
        e.second = std::move(r);
        return &e;
    }
    void erase(iterator e) {
        const auto slot = slot_of(e->first);
        e->first = 0;
        e->second = {};
        free_.push_back(slot);
    }
    template <class Fn> void each(Fn&& fn) {
        for (auto& e : entries_)
            if (e.first) fn(e.first, e.second);
    }

private:
    // An id is the slot with the slot's generation over it, so a released one is not taken for the next. A texture's id
    // also travels as a pointer in the UI (PortableUiTexture), so it fits one: 32 bits in the browser build.
    static constexpr bool kNarrow = sizeof(std::uintptr_t) < sizeof(std::uint64_t);
    static constexpr unsigned kSlotBits = kNarrow ? 20 : 32;
    static constexpr std::uint32_t kMaxSlots = kNarrow ? 1u << 20 : 0xffffffffu;
    static constexpr std::uint32_t kLastGeneration = kNarrow ? (1u << 12) - 1 : 0xffffffffu;
    static std::uint32_t slot_of(std::uint64_t id) {
        return static_cast<std::uint32_t>(id & ((std::uint64_t{1} << kSlotBits) - 1));
    }

    std::vector<Entry> entries_;
    std::vector<std::uint32_t> generations_;
    std::vector<std::uint32_t> free_;
};

} // namespace

struct Renderer::State {
    rhi::Backend backend;
    rhi::DeviceOptions options;
    std::unique_ptr<rhi::Device, void (*)(rhi::Device*)> device;
    bool defer_recovery = false;
    std::string loss;
    std::uint64_t shadow_epoch = 0; // Renderer::shadow_epoch
    // The module's kept HUD (Renderer::hud_cache_valid): painted, at this size, on this device.
    bool hud_valid = false;
    std::uint32_t hud_width = 0, hud_height = 0;
    PresentStats presents; // since the last take_present_stats
    // dump_next_frame's request, taken by the next present.
    std::filesystem::path dump_folder;
    std::vector<std::string> dump_header;
    // set_gpu_timing, the module's last table, and the sections made from it with their names kept.
    bool gpu_timing = false;
    std::uint32_t gpu_skip = 0; // set_gpu_skip
    // ask_lamp_read's request for the next present, and the last read the module gave back (take_lamp_read).
    std::optional<std::pair<std::uint32_t, std::uint64_t>> lamp_ask;
    std::vector<std::uint16_t> lamp_texels;
    std::uint64_t lamp_tag = 0;
    std::uint32_t lamp_size = 0;
    bool lamp_done = false;
    rhi::GpuPasses gpu_passes;
    std::uint64_t gpu_passes_seen = 0, gpu_serial = 0;
    std::vector<GpuSection> gpu_sections;
    std::set<std::string, std::less<>> gpu_names;
    // The module's recording of each pass on its thread (GpuPasses::cpu_ms), as frame sections "module record: <pass>"
    // (their names interned: frame_sections names a section by its address).
    std::vector<GpuSection> cpu_sections;
    // The module's prepare in parts (rhi::PrepareSteps), as "module prepare: <part>", while the passes are timed.
    rhi::PrepareSteps prepare_steps;
    // A new table from the module (gpu_passes' serial changed): its passes as sections, each name kept in gpu_names.
    // False when there is none.
    bool take_gpu_passes() {
        const auto& t = gpu_passes;
        if (t.serial == gpu_passes_seen || !t.count) return false;
        gpu_passes_seen = t.serial;
        gpu_sections.clear();
        cpu_sections.clear();
        const auto finite = [](float ms) { return std::isfinite(ms) ? std::max(ms, 0.0f) : 0.0f; };
        for (std::uint32_t i = 0; i < std::min(t.count, rhi::GpuPasses::kMax); ++i) {
            const std::string_view name(t.names[i], strnlen_bounded(t.names[i], rhi::GpuPasses::kNameBytes));
            auto it = gpu_names.find(name);
            if (it == gpu_names.end()) it = gpu_names.emplace(name).first;
            gpu_sections.push_back({it->c_str(), finite(t.ms[i])});
            if (const float cpu = finite(t.cpu_ms[i]); cpu > 0.0f) {
                std::string cpu_name = "module record: ";
                cpu_name += name;
                cpu_sections.push_back({core::frame_sections::intern(cpu_name), cpu});
            }
        }
        ++gpu_serial;
        return true;
    }
    static std::size_t strnlen_bounded(const char* text, std::size_t most) {
        std::size_t n = 0;
        while (n < most && text[n]) ++n;
        return n;
    }
    ResourceTable resources;
    std::vector<rhi::Draw> commands;

    State(const rhi::Backend& b, const rhi::DeviceOptions& opts)
        : backend(b), options(opts), device(nullptr, backend.destroy) {
        create();
    }

    static void upload_image(rhi::Device& target, Resource& r, rhi::Error& error) {
        const assets::Image* image = &r.image;
        const bool blocks = block_format(image->format);
        assets::Image decoded;
        // D3D12 takes a block format only when level zero is whole blocks; anything else is decoded first.
        if (blocks && (!target.image || r.width % 4 || r.height % 4)) {
            decoded = assets::to_rgba8(*image);
            image = &decoded;
        }
        std::array<const std::uint8_t*, 32> levels{};
        for (std::size_t i = 0; i < image->mips.size(); ++i)
            levels[i] = reinterpret_cast<const std::uint8_t*>(image->mips[i].data());
        const auto count = static_cast<std::uint32_t>(image->mips.size());
        if (target.image)
            r.native = target.image(target.self, static_cast<rhi::TextureFormat>(image->format), r.width, r.height,
                                    levels.data(), count, error).id;
        else if (count > 1 && target.mipped_texture)
            r.native = target.mipped_texture(target.self, r.width, r.height, levels.data(), count, error).id;
        else
            r.native = target.texture(target.self, r.width, r.height, levels[0], error).id;
    }

    static void upload(rhi::Device& target, Resource& r, rhi::Error& error) {
        if (!r.image.mips.empty()) {
            upload_image(target, r, error);
        } else if (r.material && target.mipped_texture && (r.width > 1 || r.height > 1)) {
            // Use the same linear-light filter and cutout coverage as full Vulkan.
            // Retain only level zero for a device restart.
            assets::Image image;
            image.width = r.width;
            image.height = r.height;
            image.mips.emplace_back(r.data);
            assets::build_color_mips(image);
            std::array<const std::uint8_t*, 32> levels{};
            for (std::size_t i = 0; i < image.mips.size(); ++i)
                levels[i] = reinterpret_cast<const std::uint8_t*>(image.mips[i].data());
            r.native = target.mipped_texture(target.self, r.width, r.height, levels.data(),
                                             static_cast<std::uint32_t>(image.mips.size()), error).id;
        } else if (r.width) {
            const auto* pixels = reinterpret_cast<const std::uint8_t*>(r.data.data());
            r.native = target.texture(target.self, r.width, r.height, pixels, error).id;
        } else if (r.data.empty()) {
            // A frame's vertices, not kept: zeros draw nothing until the next frame replaces them.
            const std::vector<std::byte> zeros(static_cast<std::size_t>(r.bytes));
            r.native = target.buffer(target.self, r.kind, zeros.data(), r.bytes, error).id;
        } else {
            r.native = target.buffer(target.self, r.kind, r.data.data(), r.data.size(), error).id;
        }
    }

    // As add, but uploading `bytes` without keeping them (a frame's vertices).
    std::uint64_t add_unkept(Resource r, std::span<const std::byte> bytes) {
        if (!device && loss.empty()) throw DeviceLost("Renderer device is unavailable");
        auto it = resources.emplace(std::move(r));
        if (!loss.empty()) return it->first;
        rhi::Error error{};
        it->second.native = device->buffer(device->self, it->second.kind, bytes.data(), bytes.size(), error).id;
        if (!it->second.native) {
            // As add: a lost device keeps the handle (replayed as zeros) for the client's recovery.
            if (error.status == rhi::Status::DeviceLost && defer_recovery) {
                loss = "Device lost uploading renderer frame buffer";
                return it->first;
            }
            resources.erase(it);
            fail("Uploading renderer frame buffer", error);
        }
        return it->first;
    }

    void create() {
        // Release the old swapchain before creating another for the same window. Publish the
        // new device only after every live handle has been restored, including a failed upload.
        ++shadow_epoch; // a new device keeps nothing an earlier frame drew
        lamp_ask.reset(); // nor a read of it
        lamp_done = false;
        hud_valid = false;
        device.reset();
        rhi::Error error{};
        decltype(device) replacement(backend.create(options, error), backend.destroy);
        if (!replacement) fail("Creating renderer", error);
        if (!replacement->buffer || !replacement->texture || !replacement->release_buffer ||
            !replacement->release_texture || !replacement->submit)
            throw std::runtime_error("Incomplete renderer device");
        resources.each([&](std::uint64_t, Resource& r) {
            rhi::Error replay{};
            upload(*replacement, r, replay);
            if (!r.native) fail("Restoring renderer resource", replay);
        });
        device = std::move(replacement);
        loss.clear();
    }

    std::uint64_t add(Resource r) {
        if (!device && loss.empty()) throw DeviceLost("Renderer device is unavailable");
        auto it = resources.emplace(std::move(r));
        // Keep building the logical scene after a loss. The next restart
        // uploads all live handles, including the rest of this zone load.
        if (!loss.empty()) return it->first;
        try {
            rhi::Error error{};
            // The module's own time for an upload (its memory, the copy into it): the hitch log's "module uploads".
            const auto started = std::chrono::steady_clock::now();
            upload(*device, it->second, error);
            core::frame_sections::add(
                "module uploads",
                std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count());
            if (!it->second.native) {
                if (error.status != rhi::Status::DeviceLost) fail("Uploading renderer resource", error);
                if (defer_recovery) {
                    loss = "Device lost uploading renderer resource";
                    return it->first;
                }
                // A standalone tool replays once, never during recovery.
                create();
            }
        } catch (...) {
            resources.erase(it);
            throw;
        }
        return it->first;
    }

    void release(std::uint64_t id, bool texture) {
        if (!id) return;
        const auto it = resources.find(id);
        if (it == resources.end() || (it->second.width != 0) != texture) return;
        if (device && loss.empty()) {
            if (texture) device->release_texture(device->self, {it->second.native});
            else device->release_buffer(device->self, {it->second.native});
        }
        resources.erase(it);
    }

    // The flora's pictures, as the device names them (as record does a draw's texture).
    rhi::Flora flora_commands{};
    const rhi::Flora* record(const rhi::Flora* flora) {
        if (!flora || !flora->draw_count) return nullptr;
        flora_commands = *flora;
        for (std::uint32_t i = 0; i < flora->texture_count; ++i) {
            const auto it = resources.find(flora->textures[i].id);
            if (it == resources.end() || !it->second.width) throw std::invalid_argument("Invalid flora texture");
            flora_commands.textures[i].id = it->second.native;
        }
        return &flora_commands;
    }

    // The characters' parts and textures, as the device names them, after the checks present made.
    rhi::Actors actor_commands{};
    std::vector<rhi::ActorPart> actor_parts;
    std::vector<rhi::Texture> actor_textures;
    const rhi::Actors* record(const rhi::Actors* actors) {
        if (!actors || !actors->part_count) return nullptr;
        actor_commands = *actors;
        actor_parts.assign(actors->parts, actors->parts + actors->part_count);
        for (auto& part : actor_parts) {
            part.vertices.id = resources.at(part.vertices.id).native;
            part.indices.id = resources.at(part.indices.id).native;
        }
        actor_textures.assign(actors->textures, actors->textures + actors->texture_count);
        for (auto& texture : actor_textures) texture.id = resources.at(texture.id).native;
        for (auto& buffer : actor_commands.grid)
            if (buffer.id) buffer.id = resources.at(buffer.id).native;
        actor_commands.parts = actor_parts.data();
        actor_commands.textures = actor_textures.data();
        return &actor_commands;
    }

    // Whether `actors` is a frame's characters the device can draw: its buffers and textures live and of their kinds,
    // its parts' index ranges and vertices in their buffers, its records and ranges within their counts.
    bool valid(const rhi::Actors& a, std::size_t draws, const rhi::Effects* effects) const {
        using A = rhi::Actors;
        const auto buffer = [&](rhi::Buffer b, rhi::BufferKind kind) -> const Resource* {
            const auto it = resources.find(b.id);
            return it != resources.end() && !it->second.width && it->second.kind == kind ? &it->second : nullptr;
        };
        const auto range = [&](const rhi::ActorRange& r) { return std::uint64_t{r.first} + r.count <= a.part_count; };
        if (!a.parts || !a.bones || !a.bone_bytes || a.bone_bytes % A::kBoneBytes ||
            a.bone_bytes > std::uint64_t{A::kBoneBytes} * A::kMaxBones || !a.lighting || !a.lighting_bytes ||
            a.lighting_bytes % 16 || (a.lamps && (!a.lamp_bytes || a.lamp_bytes % 4)) || !a.views ||
            !a.view_count || a.view_count > A::kMaxViews || !a.textures || !a.texture_count ||
            a.texture_count > A::kMaxTextures || a.opaque_at > draws || a.translucent_at > draws ||
            a.opaque_at > a.translucent_at || !range(a.opaque) || !range(a.translucent) || !range(a.mirror) ||
            a.cascade_count > A::kMaxCascades || (a.mirror.count && !effects) ||
            (a.cascade_count && (!effects || !effects->shadow_size)))
            return false;
        if (a.grid[0].id) {
            for (const auto& g : a.grid)
                if (!buffer(g, rhi::BufferKind::Raw)) return false;
            if (!a.lamp_shadows || !a.lamp_shadow_bytes || a.lamp_shadow_bytes % 4 || !a.lamp_constants ||
                !a.lamp_constant_bytes || a.lamp_constant_bytes % 16)
                return false;
        } else if (a.grid[1].id || a.grid[2].id) {
            return false;
        }
        for (std::uint32_t i = 0; i < a.cascade_count; ++i) {
            const auto& c = a.cascades[i];
            if (!range(c.parts) || std::uint64_t{c.x} + c.width > effects->shadow_size ||
                std::uint64_t{c.y} + c.height > effects->shadow_size)
                return false;
        }
        // The lamps' live cubes' faces: within the map (rhi::Effects::lamp_cubes, a module's that draws one).
        if (a.lamp_face_count > A::kMaxLampFaces ||
            (a.lamp_face_count && (!effects || !effects->lamp_size || !effects->lamp_cubes)))
            return false;
        for (std::uint32_t i = 0; i < a.lamp_face_count; ++i) {
            const auto& f = a.lamp_faces[i];
            if (!range(f.parts) || f.cube >= effects->lamp_cubes || f.face >= 6) return false;
        }
        for (std::uint32_t i = 0; i < a.texture_count; ++i) {
            const auto it = resources.find(a.textures[i].id);
            if (it == resources.end() || !it->second.width) return false;
        }
        for (std::uint32_t i = 0; i < a.part_count; ++i) {
            const auto& part = a.parts[i];
            const auto* v = buffer(part.vertices, rhi::BufferKind::Raw);
            const auto* x = buffer(part.indices, rhi::BufferKind::Index);
            if (!v || !x || part.view >= a.view_count || part.pass > 2 || part.two_sided > 1 || part.front_ccw > 1 ||
                v->bytes % A::kVertexBytes ||
                std::uint64_t{part.first_index} + part.index_count > x->data.size() / sizeof(std::uint32_t))
                return false;
            // As a draw's: the whole buffer's bounds prove most parts, a part's own indices the rest.
            const auto count = v->bytes / A::kVertexBytes;
            if (x->highest >= count) {
                for (std::size_t j = 0; j < part.index_count; ++j) {
                    std::uint32_t index;
                    std::memcpy(&index, x->data.data() + (part.first_index + j) * sizeof(index), sizeof(index));
                    if (index >= count) return false;
                }
            }
        }
        return true;
    }

    // The zone's buffers and textures, as the device names them, after the checks present made.
    rhi::Zone zone_commands{};
    std::vector<rhi::Texture> zone_textures;
    const rhi::Zone* record(const rhi::Zone* zone) {
        if (!zone || !zone->run_count) return nullptr;
        zone_commands = *zone;
        for (auto* b : {&zone_commands.vertices, &zone_commands.instances, &zone_commands.indices})
            b->id = resources.at(b->id).native;
        for (auto& buffer : zone_commands.grid)
            if (buffer.id) buffer.id = resources.at(buffer.id).native;
        if (zone_commands.ground_layers.id)
            zone_commands.ground_layers.id = resources.at(zone_commands.ground_layers.id).native;
        zone_textures.assign(zone->textures, zone->textures + zone->texture_count);
        for (auto& texture : zone_textures) texture.id = resources.at(texture.id).native;
        zone_commands.textures = zone_textures.data();
        return &zone_commands;
    }

    // Whether `z` is a frame's zone the device can draw: its buffers and textures live and of their kinds, its runs'
    // indices, vertices and instances in their buffers, its blocks and ranges within their limits.
    bool valid(const rhi::Zone& z, std::size_t draws, const rhi::Effects* effects, bool shades_coarse,
               bool lamp_shadows) const {
        using Z = rhi::Zone;
        const auto buffer = [&](rhi::Buffer b, rhi::BufferKind kind) -> const Resource* {
            const auto it = resources.find(b.id);
            return it != resources.end() && !it->second.width && it->second.kind == kind ? &it->second : nullptr;
        };
        const auto range = [&](const rhi::ZoneRange& r) { return std::uint64_t{r.first} + r.count <= z.run_count; };
        const auto* v = buffer(z.vertices, rhi::BufferKind::Raw);
        const auto* n = buffer(z.instances, rhi::BufferKind::Raw);
        const auto* x = buffer(z.indices, rhi::BufferKind::Index);
        if (!v || !n || !x || !v->bytes || v->bytes % Z::kVertexBytes || !n->bytes || n->bytes % Z::kInstanceBytes ||
            !z.runs || !z.scene || !z.scene_bytes || z.scene_bytes % 16 || z.scene_bytes > Z::kMaxSceneBytes ||
            (z.motions && (!z.motion_bytes || z.motion_bytes % 16)) || !z.textures || !z.texture_count ||
            z.texture_count > Z::kMaxTextures || z.opaque_at > draws || z.translucent_at > draws ||
            z.opaque_at > z.translucent_at || !range(z.opaque) || !range(z.translucent) || !range(z.mirror) ||
            !range(z.depth) || z.colour_after_opaque > 1 || !range(z.light) || z.light_width > 2 ||
            z.light_height > 2 || (z.light.count != 0) != (z.light_width != 0) ||
            (z.light.count != 0) != (z.light_height != 0) ||
            (z.light.count && (!shades_coarse || !z.depth.count)) || (z.depth.count && !effects) || z.water_copies > 1 || z.cascade_count > Z::kMaxCascades || (z.mirror.count && !effects) ||
            z.mirror_slot >= z.texture_count || (z.cascade_count && (!effects || !effects->shadow_size)) ||
            (z.cascade_count && (!z.caster_scene || !z.caster_scene_bytes || z.caster_scene_bytes % 16 ||
                                 z.caster_scene_bytes > Z::kMaxSceneBytes)))
            return false;
        if (z.grid[0].id) {
            for (const auto& g : z.grid)
                if (!buffer(g, rhi::BufferKind::Raw)) return false;
            if (!z.lamp_shadows || !z.lamp_shadow_bytes || z.lamp_shadow_bytes % 4 || !z.lamp_constants ||
                !z.lamp_constant_bytes || z.lamp_constant_bytes % 16)
                return false;
        } else if (z.grid[1].id || z.grid[2].id) {
            return false;
        }
        if (z.ground_layers.id) {
            const auto* layers = buffer(z.ground_layers, rhi::BufferKind::Raw);
            if (!layers || !layers->bytes || layers->bytes % Z::kGroundLayerBytes) return false;
        }
        for (std::uint32_t i = 0; i < z.cascade_count; ++i) {
            const auto& c = z.cascades[i];
            if (!range(c.runs) || std::uint64_t{c.x} + c.width > effects->shadow_size ||
                std::uint64_t{c.y} + c.height > effects->shadow_size)
                return false;
        }
        // The lamp map's faces (rhi::Effects::lamp_cubes): within the map, of a module that keeps one.
        if (z.lamp_face_count > Z::kMaxLampFaces ||
            (z.lamp_face_count && (!effects || !effects->lamp_size || !effects->lamp_cubes || !lamp_shadows)))
            return false;
        for (std::uint32_t i = 0; i < z.lamp_face_count; ++i) {
            const auto& f = z.lamp_faces[i];
            if (!range(f.runs) || f.cube >= effects->lamp_cubes || f.face >= 6 || f.clear > 1) return false;
        }
        for (std::uint32_t i = 0; i < z.texture_count; ++i) {
            const auto it = resources.find(z.textures[i].id);
            if (it == resources.end() || !it->second.width) return false;
        }
        const auto vertices = v->bytes / Z::kVertexBytes, instances = n->bytes / Z::kInstanceBytes;
        const auto indices = x->data.size() / sizeof(std::uint32_t);
        for (std::uint32_t i = 0; i < z.run_count; ++i) {
            const auto& r = z.runs[i];
            if (r.pass >= rhi::kZonePasses || r.two_sided > 1 || r.front_ccw > 1 || r.ground_overlay > 1 || !r.instance_count ||
                std::uint64_t{r.first_index} + r.index_count > indices ||
                std::uint64_t{r.first_instance} + r.instance_count > instances)
                return false;
            // As a draw's: the whole buffer's bounds prove most runs, a run's own indices the rest.
            if (x->highest >= vertices) {
                for (std::size_t j = 0; j < r.index_count; ++j) {
                    std::uint32_t index;
                    std::memcpy(&index, x->data.data() + (r.first_index + j) * sizeof(index), sizeof(index));
                    if (index >= vertices) return false;
                }
            }
        }
        // The pre-pass's runs draw depth alone, and only they; the light pass's its light alone, and only they; a
        // scene's run draws colour, the light pass's reader only among the opaque runs and only with a light pass.
        enum class Kind { Depth, Light, Opaque, Translucent };
        const auto passes = [&](const rhi::ZoneRange& r, Kind kind) {
            for (std::uint32_t i = r.first; i < r.first + r.count; ++i) {
                const auto pass = z.runs[i].pass;
                if ((pass == rhi::kZonePassDepth || pass == rhi::kZonePassDepthSolid) != (kind == Kind::Depth) ||
                    (pass == rhi::kZonePassLight) != (kind == Kind::Light) ||
                    (pass == rhi::kZonePassFetched && (kind != Kind::Opaque || !z.light.count)))
                    return false;
            }
            return true;
        };
        return passes(z.depth, Kind::Depth) && passes(z.light, Kind::Light) && passes(z.opaque, Kind::Opaque) &&
               passes(z.translucent, Kind::Translucent);
    }

    // The objects' parts, buffers and textures, as the device names them, after the checks present made.
    // The particles' textures, as the device names them (the vertices and runs go as they are).
    rhi::Particles particle_commands{};
    std::vector<rhi::Texture> particle_textures;
    const rhi::Particles* record(const rhi::Particles* particles) {
        if (!particles || !particles->stream_count) return nullptr;
        particle_commands = *particles;
        particle_textures.assign(particles->textures, particles->textures + particles->texture_count);
        for (auto& texture : particle_textures) texture.id = resources.at(texture.id).native;
        particle_commands.textures = particle_textures.data();
        return &particle_commands;
    }

    // Whether `p` is a frame's particles the device can draw: its textures live, its runs within the vertices (whole
    // triangles) and its streams within the runs and the draws, and every vertex's texture slot within the textures.
    static bool valid_slots(const rhi::Particles& p) {
        const auto* bytes = static_cast<const std::byte*>(p.vertices);
        for (std::uint32_t i = 0; i < p.vertex_count; ++i) {
            std::uint32_t texture;
            std::memcpy(&texture, bytes + std::size_t{i} * rhi::Particles::kVertexBytes + 36, sizeof(texture));
            if ((texture & 0x0fffffffu) >= p.texture_count) return false;
        }
        return true;
    }
    bool valid(const rhi::Particles& p, std::size_t draws) const {
        using P = rhi::Particles;
        if (p.stream_count > P::kMaxStreams || !p.vertices || !p.vertex_count || p.vertex_count > P::kMaxVertices ||
            !p.runs || !p.run_count || !p.textures || !p.texture_count || p.texture_count > P::kMaxTextures)
            return false;
        for (std::uint32_t i = 0; i < p.run_count; ++i) {
            const auto& r = p.runs[i];
            if (r.pass > 2 || r.count % 3 || std::uint64_t{r.first} + r.count > p.vertex_count) return false;
        }
        for (std::uint32_t i = 0; i < p.stream_count; ++i) {
            const auto& stream = p.streams[i];
            if (stream.draw_at > draws || std::uint64_t{stream.first_run} + stream.run_count > p.run_count) return false;
        }
        for (std::uint32_t i = 0; i < p.texture_count; ++i) {
            const auto it = resources.find(p.textures[i].id);
            if (it == resources.end() || !it->second.width) return false;
        }
        return valid_slots(p);
    }

    rhi::Objects object_commands{};
    std::vector<rhi::ObjectPart> object_parts;
    std::vector<rhi::Texture> object_textures;
    const rhi::Objects* record(const rhi::Objects* objects) {
        if (!objects || !objects->part_count) return nullptr;
        object_commands = *objects;
        object_parts.assign(objects->parts, objects->parts + objects->part_count);
        for (auto& part : object_parts) {
            part.vertices.id = resources.at(part.vertices.id).native;
            part.indices.id = resources.at(part.indices.id).native;
        }
        object_textures.assign(objects->textures, objects->textures + objects->texture_count);
        for (auto& texture : object_textures) texture.id = resources.at(texture.id).native;
        for (auto& buffer : object_commands.grid)
            if (buffer.id) buffer.id = resources.at(buffer.id).native;
        object_commands.parts = object_parts.data();
        object_commands.textures = object_textures.data();
        return &object_commands;
    }

    // Whether `o` is a frame's objects the device can draw: its buffers and textures live and of their kinds, its
    // parts' indices and vertices in their buffers, the matrices and texture slots their push blocks name within the
    // frame's, its blocks and ranges within their limits.
    bool valid(const rhi::Objects& o, std::size_t draws, const rhi::Effects* effects) const {
        using O = rhi::Objects;
        const auto buffer = [&](rhi::Buffer b, rhi::BufferKind kind) -> const Resource* {
            const auto it = resources.find(b.id);
            return it != resources.end() && !it->second.width && it->second.kind == kind ? &it->second : nullptr;
        };
        const auto range = [&](const rhi::ObjectRange& r) { return std::uint64_t{r.first} + r.count <= o.part_count; };
        if (!o.parts || !o.matrices || !o.matrix_bytes || o.matrix_bytes % O::kMatrixBytes ||
            o.matrix_bytes > std::uint64_t{O::kMatrixBytes} * O::kMaxInstances || !o.lighting || !o.lighting_bytes ||
            o.lighting_bytes % 16 || !o.textures || !o.texture_count || o.texture_count > O::kMaxTextures ||
            o.opaque_at > draws || o.translucent_at > draws || o.opaque_at > o.translucent_at || !range(o.opaque) ||
            !range(o.translucent) || !range(o.mirror) || o.cascade_count > O::kMaxCascades ||
            (o.mirror.count && !effects) ||
            (o.cascade_count && (!effects || !effects->shadow_size)))
            return false;
        if (o.grid[0].id) {
            for (const auto& g : o.grid)
                if (!buffer(g, rhi::BufferKind::Raw)) return false;
            if (!o.lamp_shadows || !o.lamp_shadow_bytes || o.lamp_shadow_bytes % 4 || !o.lamp_constants ||
                !o.lamp_constant_bytes || o.lamp_constant_bytes % 16)
                return false;
        } else if (o.grid[1].id || o.grid[2].id) {
            return false;
        }
        for (std::uint32_t i = 0; i < o.cascade_count; ++i) {
            const auto& c = o.cascades[i];
            if (!range(c.parts) || std::uint64_t{c.x} + c.width > effects->shadow_size ||
                std::uint64_t{c.y} + c.height > effects->shadow_size)
                return false;
        }
        // The lamps' live cubes' faces: within the map (rhi::Effects::lamp_cubes, a module's that draws one).
        if (o.lamp_face_count > O::kMaxLampFaces ||
            (o.lamp_face_count && (!effects || !effects->lamp_size || !effects->lamp_cubes)))
            return false;
        for (std::uint32_t i = 0; i < o.lamp_face_count; ++i) {
            const auto& f = o.lamp_faces[i];
            if (!range(f.parts) || f.cube >= effects->lamp_cubes || f.face >= 6) return false;
        }
        for (std::uint32_t i = 0; i < o.texture_count; ++i) {
            const auto it = resources.find(o.textures[i].id);
            if (it == resources.end() || !it->second.width) return false;
        }
        const auto matrices = o.matrix_bytes / O::kMatrixBytes;
        const auto slot = [&](std::uint32_t word) {
            return (word & 0xffffu) < o.texture_count && (word >> 16) < o.texture_count;
        };
        for (std::uint32_t i = 0; i < o.part_count; ++i) {
            const auto& part = o.parts[i];
            const auto* v = buffer(part.vertices, rhi::BufferKind::Raw);
            const auto* x = buffer(part.indices, rhi::BufferKind::Index);
            if (!v || !x || !v->bytes || v->bytes % O::kVertexBytes || part.pass > 2 || part.two_sided > 1 ||
                part.front_ccw > 1 || part.push[O::kPushInstance] >= matrices || !slot(part.push[O::kPushTexture]) ||
                !slot(part.push[O::kPushMaps]) ||
                std::uint64_t{part.first_index} + part.index_count > x->data.size() / sizeof(std::uint32_t))
                return false;
            // As a draw's: the whole buffer's bounds prove most parts, a part's own indices the rest.
            const auto count = v->bytes / O::kVertexBytes;
            if (x->highest >= count) {
                for (std::size_t j = 0; j < part.index_count; ++j) {
                    std::uint32_t index;
                    std::memcpy(&index, x->data.data() + (part.first_index + j) * sizeof(index), sizeof(index));
                    if (index >= count) return false;
                }
            }
        }
        return true;
    }

    void record(std::span<const rhi::Draw> draws) {
        commands.assign(draws.begin(), draws.end());
        for (auto& d : commands) {
            const auto& v = resources.at(d.vertices.id);
            const auto& i = resources.at(d.indices.id);
            const auto& t = resources.at(d.texture.id);
            if (v.width || i.width || !t.width || !vertex_kind(v.kind) || vertex_kind(i.kind) ||
                d.blend > rhi::Blend::Overlay ||
                std::uint64_t(d.first_index) + d.index_count > i.data.size() / sizeof(std::uint32_t))
                throw std::invalid_argument("Invalid renderer draw");
            // Bounds for an entire mesh normally prove every sub-draw. For a sub-mesh
            // with a signed base vertex, check only its own range if needed.
            const auto fits = [&](std::uint32_t index) {
                const auto actual = std::int64_t(index) + d.vertex_offset;
                return actual >= 0 && static_cast<std::uint64_t>(actual) < v.bytes / sizeof(rhi::Vertex);
            };
            if (!fits(i.lowest) || !fits(i.highest)) {
                for (std::size_t j = 0; j < d.index_count; ++j) {
                    std::uint32_t index;
                    std::memcpy(&index, i.data.data() + (d.first_index + j) * sizeof(index), sizeof(index));
                    if (!fits(index)) throw std::invalid_argument("Renderer vertex index out of bounds");
                }
            }
            d.vertices.id = v.native;
            d.indices.id = i.native;
            d.texture.id = t.native;
        }
    }
};

Renderer::Renderer(const rhi::Backend& backend, const rhi::DeviceOptions& options)
    : state_(std::make_unique<State>(backend, options)) {}
Renderer::~Renderer() = default;
std::string_view Renderer::name() const { return state_->backend.name; }
bool Renderer::draws_actors() const { return (state_->backend.features & rhi::kDrawsActors) != 0; }
bool Renderer::draws_zone() const { return (state_->backend.features & rhi::kDrawsZone) != 0; }
bool Renderer::reads_ground_layers() const { return (state_->backend.features & rhi::kReadsGroundLayers) != 0; }
bool Renderer::draws_objects() const { return (state_->backend.features & rhi::kDrawsObjects) != 0; }
bool Renderer::draws_particles() const { return (state_->backend.features & rhi::kDrawsParticles) != 0; }
bool Renderer::caches_hud() const { return (state_->backend.features & rhi::kCachesHud) != 0; }
bool Renderer::depth_tests_plates() const { return (state_->backend.features & rhi::kDepthTestsPlates) != 0; }
bool Renderer::shades_coarse() const {
    return state_->device && (state_->device->abilities & rhi::kShadesCoarse) != 0;
}
bool Renderer::hud_cache_valid() const { return state_->hud_valid; }
void Renderer::invalidate_hud_cache() { state_->hud_valid = false; }
PresentStats Renderer::take_present_stats() { return std::exchange(state_->presents, {}); }

MemoryReport module_memory_report(const rhi::Memory& memory) {
    MemoryReport report;
    report.budget_known = memory.from_driver != 0;
    for (std::uint32_t i = 0; i < std::min(memory.heap_count, rhi::Memory::kMaxHeaps); ++i) {
        const auto& h = memory.heaps[i];
        report.heaps.push_back({h.device_local != 0, h.usage, h.budget, h.allocated, h.allocations});
    }
    for (std::uint32_t i = 0; i < std::min(memory.item_count, rhi::Memory::kMaxItems); ++i) {
        const char* name = memory.names[i];
        const auto end = std::find(name, name + rhi::Memory::kNameBytes, '\0');
        report.items.push_back({std::string(name, end), memory.bytes[i]});
    }
    return report;
}

std::uint32_t Renderer::shadow_atlas_max() const {
    const rhi::Device* device = state_->device.get();
    return device && device->shadow_atlas_max ? std::max(device->shadow_atlas_max, 4096u) : 4096u;
}

std::optional<MemoryReport> Renderer::memory() const {
    const rhi::Device* device = state_->device.get();
    if (!device || !device->memory) return std::nullopt;
    rhi::Memory memory;
    device->memory(device->self, memory);
    return module_memory_report(memory);
}

void Renderer::dump_next_frame(std::filesystem::path folder, std::vector<std::string> header) {
    state_->dump_folder = std::move(folder);
    state_->dump_header = std::move(header);
}

bool Renderer::dump_pending() const { return !state_->dump_folder.empty(); }

void Renderer::dump_note(std::string line) {
    if (!state_->dump_folder.empty()) state_->dump_header.push_back(std::move(line));
}
void Renderer::set_gpu_timing(bool on) { state_->gpu_timing = on; }
void Renderer::set_gpu_skip(std::uint32_t passes) { state_->gpu_skip = passes; }
std::uint32_t Renderer::gpu_skip() const { return state_->gpu_skip; }
std::span<const std::pair<std::string_view, std::uint32_t>> Renderer::gpu_skip_names() {
    static constexpr std::array<std::pair<std::string_view, std::uint32_t>, 11> kNames{{
        {"actors", rhi::kSkipActors},       {"actor_shadows", rhi::kSkipActorShadows},
        {"actor_mirror", rhi::kSkipActorMirror}, {"sky", rhi::kSkipSky},
        {"clouds", rhi::kSkipClouds},       {"zone", rhi::kSkipZone},
        {"objects", rhi::kSkipObjects},     {"flora", rhi::kSkipFlora},
        {"particles", rhi::kSkipParticles}, {"shadows", rhi::kSkipShadows},
        {"reflection", rhi::kSkipReflection}}};
    return kNames;
}
std::uint32_t Renderer::gpu_skip_bit(std::string_view name) {
    for (const auto& [n, bit] : gpu_skip_names())
        if (n == name) return bit;
    return 0;
}
std::span<const GpuSection> Renderer::gpu_sections() const { return state_->gpu_sections; }
std::uint64_t Renderer::gpu_sections_serial() const { return state_->gpu_serial; }
bool Renderer::keeps_shadows() const { return (state_->backend.features & rhi::kKeepsShadows) != 0; }
bool Renderer::draws_lamp_shadows() const { return (state_->backend.features & rhi::kDrawsLampShadows) != 0; }
void Renderer::ask_lamp_read(std::uint32_t cube, std::uint64_t tag) {
    if (draws_lamp_shadows()) state_->lamp_ask = std::pair{cube, tag};
}
std::optional<Renderer::LampTexels> Renderer::take_lamp_read() {
    auto& s = *state_;
    if (!s.lamp_done) return std::nullopt;
    s.lamp_done = false;
    return LampTexels{s.lamp_tag, s.lamp_size, s.lamp_texels};
}
std::uint64_t Renderer::shadow_epoch() const { return state_->shadow_epoch; }

rhi::Buffer Renderer::buffer(rhi::BufferKind kind, std::span<const std::byte> bytes) {
    if (bytes.empty()) throw std::invalid_argument("Empty renderer buffer");
    Resource r;
    r.kind = kind;
    r.bytes = bytes.size();
    r.data.assign(bytes.begin(), bytes.end());
    return {state_->add(std::move(r))};
}
rhi::Buffer Renderer::vertices(std::span<const rhi::Vertex> data) {
    return buffer(rhi::BufferKind::Vertex, std::as_bytes(data));
}
rhi::Buffer Renderer::indices(std::span<const std::uint32_t> data) {
    const auto handle = buffer(rhi::BufferKind::Index, std::as_bytes(data));
    auto& resource = state_->resources.at(handle.id);
    const auto bounds = std::minmax_element(data.begin(), data.end());
    resource.lowest = *bounds.first;
    resource.highest = *bounds.second;
    return handle;
}
rhi::Buffer Renderer::frame_vertices(std::span<const rhi::Vertex> data) {
    if (data.empty()) throw std::invalid_argument("Empty renderer buffer");
    Resource r;
    r.kind = rhi::BufferKind::FrameVertex;
    r.bytes = data.size_bytes();
    return {state_->add_unkept(std::move(r), std::as_bytes(data))};
}
rhi::Buffer Renderer::frame_indices(std::span<const std::uint32_t> data) {
    // The indices are kept: a draw's bounds are checked against them (record), and they are few.
    const auto handle = buffer(rhi::BufferKind::FrameIndex, std::as_bytes(data));
    auto& resource = state_->resources.at(handle.id);
    const auto bounds = std::minmax_element(data.begin(), data.end());
    resource.lowest = *bounds.first;
    resource.highest = *bounds.second;
    return handle;
}

rhi::Buffer Renderer::raw(std::span<const std::byte> bytes) {
    if (bytes.size() % 4) throw std::invalid_argument("Renderer raw buffer is not whole words");
    return buffer(rhi::BufferKind::Raw, bytes);
}

rhi::Texture Renderer::texture(std::uint32_t width, std::uint32_t height, std::span<const std::byte> rgba) {
    if (rgba.size() != image_bytes(width, height)) throw std::invalid_argument("Invalid renderer texture size");
    Resource r;
    r.width = width;
    r.height = height;
    r.data.assign(rgba.begin(), rgba.end());
    return {state_->add(std::move(r))};
}
rhi::Texture Renderer::material_texture(std::uint32_t width, std::uint32_t height, std::span<const std::byte> rgba) {
    if (rgba.size() != image_bytes(width, height)) throw std::invalid_argument("Invalid renderer material size");
    Resource r;
    r.width = width;
    r.height = height;
    r.material = true;
    r.data.assign(rgba.begin(), rgba.end());
    return {state_->add(std::move(r))};
}
rhi::Texture Renderer::image(const assets::Image& image) { return this->image(assets::Image(image)); }
rhi::Texture Renderer::image(assets::Image&& image) {
    if (!texture_image_complete(image)) throw std::invalid_argument("Incomplete renderer image");
    static_assert(static_cast<std::uint32_t>(assets::PixelFormat::BC7) == static_cast<std::uint32_t>(rhi::TextureFormat::BC7));
    Resource r;
    r.width = image.width;
    r.height = image.height;
    // Moved, not copied: a character's or a zone's textures with their mips are megabytes, uploaded on the frame's
    // thread (the module copies them once more into its upload memory).
    r.image = std::move(image);
    return {state_->add(std::move(r))};
}
bool Renderer::has_texture(rhi::Texture texture) const {
    const auto it = state_->resources.find(texture.id);
    return it != state_->resources.end() && it->second.width != 0;
}
void Renderer::release(rhi::Buffer buffer) { state_->release(buffer.id, false); }
void Renderer::release(rhi::Texture texture) { state_->release(texture.id, true); }

void Renderer::restart(bool vsync) {
    auto& s = *state_;
    s.options.vsync = vsync ? 1 : 0;
    try {
        s.create();
    } catch (const std::exception& e) {
        if (!s.defer_recovery) throw;
        s.loss = std::string("Restarting renderer: ") + e.what();
        throw DeviceLost(s.loss);
    }
}

void Renderer::defer_recovery() { state_->defer_recovery = true; }
void Renderer::wait_frame() {
    auto& s = *state_;
    if (!s.device || !s.loss.empty() || !s.device->wait_frame) return;
    const core::profile::Zone zone("module wait for frame");
    s.device->wait_frame(s.device->self);
}
const std::string& Renderer::device_lost_reason() const { return state_->loss; }

bool Renderer::present(std::uint32_t width, std::uint32_t height, std::span<const rhi::Draw> draws,
                       const float (&clear)[4], std::span<std::uint8_t> capture, const rhi::Effects* effects,
                       const rhi::Rings* rings, const rhi::Flora* flora, const rhi::Actors* actors,
                       const rhi::Zone* zone, const rhi::Objects* objects, const rhi::Particles* particles,
                       const rhi::Hud& hud) {
    auto& s = *state_;
    // A frame that was not drawn (no surface, refused, lost) leaves the atlas without what the host planned for it.
    struct Drawn {
        State& state;
        bool ok = false;
        ~Drawn() {
            if (ok) return;
            ++state.shadow_epoch;
            state.hud_valid = false;
        }
    } drawn{s};
    if (!width || !height) return false;
    const auto checking = std::chrono::steady_clock::now();
    if (draws.size() > std::numeric_limits<std::uint32_t>::max() ||
        (!capture.empty() && capture.size() != image_bytes(width, height)))
        throw std::invalid_argument("Invalid renderer frame size");
    s.options.width = width;
    s.options.height = height;
    rhi::Frame frame{};
    if (effects) {
        const auto prefix = std::uint64_t{effects->shadow_count} + effects->reflection_count;
        if (prefix > draws.size() || (effects->shadow_count && !effects->shadow_size) ||
            effects->shadow_size > shadow_atlas_max())
            throw std::invalid_argument("Invalid renderer pass range");
        if (effects->shadow_keep && (!keeps_shadows() || effects->shadow_keep > 15 || !effects->shadow_size))
            throw std::invalid_argument("Invalid renderer kept cascades");
        if (effects->let_go & ~(rhi::kLetGoSunAtlas | rhi::kLetGoWaterCopy))
            throw std::invalid_argument("Invalid renderer targets to let go");
        if ((effects->warm &
             ~(rhi::kWarmReflection | rhi::kWarmSunAtlas | rhi::kWarmLampShadows | rhi::kWarmZoneLight)) ||
            ((effects->warm & rhi::kWarmSunAtlas) &&
             (!effects->warm_shadow_size || effects->warm_shadow_size > shadow_atlas_max())))
            throw std::invalid_argument("Invalid renderer targets to make ahead");
        // The lamp map's size as VkContext bounds it (128..1024 texels a face side), its cubes PointShadows' at most.
        if ((effects->lamp_size || effects->lamp_cubes) &&
            (!draws_lamp_shadows() || effects->lamp_size < 128 || effects->lamp_size > 1024 || !effects->lamp_cubes ||
             effects->lamp_cubes > 2 * kMaxPointShadows))
            throw std::invalid_argument("Invalid renderer lamp shadow map");
        if (effects->lamp_copy_count > rhi::Effects::kMaxLampCopies ||
            (effects->lamp_copy_count && !effects->lamp_cubes))
            throw std::invalid_argument("Invalid renderer lamp shadow copies");
        // Each cube once among them: the module moves a copy's layers out of depth writing and back.
        std::uint32_t copied = 0;
        for (std::uint32_t i = 0; i < effects->lamp_copy_count; ++i) {
            const auto& c = effects->lamp_copies[i];
            if (c.from >= effects->lamp_cubes || c.to >= effects->lamp_cubes || c.from == c.to ||
                (copied & ((1u << c.from) | (1u << c.to))))
                throw std::invalid_argument("Invalid renderer lamp shadow copy");
            copied |= (1u << c.from) | (1u << c.to);
        }
        bool overlay = false;
        for (std::size_t i = 0; i < draws.size(); ++i) {
            const auto blend = draws[i].blend;
            if (blend == rhi::Blend::Overlay) overlay = true;
            if ((overlay && (i < prefix || blend != rhi::Blend::Overlay)) ||
                (i < effects->shadow_count && blend != rhi::Blend::Opaque && blend != rhi::Blend::Cutout))
                throw std::invalid_argument("Invalid renderer pass order");
        }
    }
    if (rings && (rings->count > rhi::Rings::kMax || rings->world_end > draws.size() ||
                  rings->draw_at > draws.size() || rings->world_end > rings->draw_at))
        throw std::invalid_argument("Invalid renderer rings");
    if (flora && flora->draw_count) {
        bool valid = flora->draw_count <= rhi::Flora::kMaxDraws && flora->texture_count <= rhi::Flora::kMaxTextures &&
                     flora->draw_at <= draws.size() && flora->lighting && flora->lighting_bytes &&
                     flora->lighting_bytes % 4 == 0 && flora->frame && flora->frame_bytes >= 24 &&
                     flora->frame_bytes % 4 == 0 && flora->plants && flora->plant_count;
        for (std::uint32_t i = 0; valid && i < flora->draw_count; ++i) {
            const auto& d = flora->draws[i];
            valid = d.lawn <= 1 && d.vertices && std::uint64_t{d.first} + d.count <= flora->plant_count;
        }
        if (!valid) throw std::invalid_argument("Invalid renderer flora");
    }
    if (actors && actors->part_count && (!draws_actors() || !s.valid(*actors, draws.size(), effects)))
        throw std::invalid_argument("Invalid renderer actors");
    if (zone && zone->run_count &&
        (!draws_zone() || !s.valid(*zone, draws.size(), effects, shades_coarse(), draws_lamp_shadows())))
        throw std::invalid_argument("Invalid renderer zone");
    if (objects && objects->part_count && (!draws_objects() || !s.valid(*objects, draws.size(), effects)))
        throw std::invalid_argument("Invalid renderer objects");
    if (particles && particles->stream_count && (!draws_particles() || !s.valid(*particles, draws.size())))
        throw std::invalid_argument("Invalid renderer particles");
    if (hud.mode != rhi::kHudDirect) {
        // The HUD's draws are UI overlays, and so is everything after them (the live foreground).
        bool valid = caches_hud() && hud.mode <= rhi::kHudReuse && hud.first <= draws.size() &&
                     std::uint64_t{hud.first} + hud.count <= draws.size() && (hud.mode == rhi::kHudRepaint || !hud.count);
        for (std::size_t i = hud.first; valid && i < draws.size(); ++i) valid = draws[i].blend == rhi::Blend::Overlay;
        if (!valid) throw std::invalid_argument("Invalid renderer HUD");
    }
    frame.hud = hud;
    if (hud.mode == rhi::kHudReuse && (!s.hud_valid || s.hud_width != width || s.hud_height != height)) {
        // Nothing kept to show (a new device, a failed frame, another size): no HUD this frame, the next repaints.
        frame.hud.mode = rhi::kHudDirect;
        s.hud_valid = false;
    }
    frame.effects = effects;
    frame.rings = rings && rings->count ? rings : nullptr;
    frame.msaa = msaa_;
    frame.width = width;
    frame.height = height;
    std::copy_n(clear, 4, frame.clear);
    frame.capture = capture.empty() ? nullptr : capture.data();
    // The frame's workers (core/worker_pool.h), for the module's recording.
    if (const core::WorkerPool* pool = core::workers(); pool && pool->workers() > 0) {
        frame.parallel = [](void*, std::uint32_t count, void (*job)(void*, std::uint32_t), void* data) {
            core::parallel_for(count, 1, [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i) job(data, static_cast<std::uint32_t>(i));
            });
        };
        frame.parallel_lanes = pool->workers() + 1;
    }
    frame.count = static_cast<std::uint32_t>(draws.size());
    float timings[rhi::kTimings]{};
    frame.timings = timings;
    if (s.gpu_timing) {
        frame.gpu_passes = &s.gpu_passes;
        s.prepare_steps.count = 0;
        frame.prepare_steps = &s.prepare_steps;
    }
    frame.skip = s.gpu_skip;
    // dump_next_frame: this frame's log and images, written once submit has returned.
    struct Dump {
        std::filesystem::path folder;
        std::string text;
    } dump;
    rhi::FrameDump dump_calls;
    if (!s.dump_folder.empty()) {
        dump.folder = std::exchange(s.dump_folder, {});
        for (const auto& line : std::exchange(s.dump_header, {})) dump.text += line + '\n';
        dump_calls.context = &dump;
        dump_calls.line = [](void* context, const char* text, std::uint64_t size) {
            auto& d = *static_cast<Dump*>(context);
            d.text.append(text, static_cast<std::size_t>(size));
            d.text += '\n';
        };
        dump_calls.image = [](void* context, const char* name, std::uint32_t w, std::uint32_t h, const float* rows,
                              std::uint32_t pitch) {
            auto& d = *static_cast<Dump*>(context);
            if (!name || !rows || !w || !h || pitch < w) return;
            std::string bytes(static_cast<std::size_t>(w) * h * sizeof(float), '\0');
            for (std::uint32_t y = 0; y < h; ++y)
                std::memcpy(bytes.data() + static_cast<std::size_t>(y) * w * sizeof(float),
                            rows + static_cast<std::size_t>(y) * pitch, static_cast<std::size_t>(w) * sizeof(float));
            const std::string file = std::string(name) + ".f32";
            d.text += std::format("image {} {} {} {}\n", name, w, h, file);
            core::file_writer().replace(d.folder / file, std::move(bytes));
        };
        frame.dump = &dump_calls;
    }
    // The log once the frame is done, whatever became of it.
    struct WriteDump {
        Dump& dump;
        ~WriteDump() {
            if (!dump.folder.empty()) core::file_writer().replace(dump.folder / "frame.txt", std::move(dump.text));
        }
    } write_dump{dump};
    for (int attempt = 0;; ++attempt) {
        if (!s.loss.empty()) throw DeviceLost(s.loss);
        if (!s.device) throw DeviceLost("Renderer device is unavailable");
        s.record(draws);
        frame.draws = s.commands.data();
        frame.flora = s.record(flora);
        frame.actors = s.record(actors);
        frame.zone = s.record(zone);
        frame.objects = s.record(objects);
        frame.particles = s.record(particles);
        // The lamp cache asked for (ask_lamp_read), this present's alone, and a read the module gives back.
        rhi::LampRead lamp_read{};
        if (s.lamp_ask) {
            lamp_read.ask = 1;
            lamp_read.cube = s.lamp_ask->first;
            lamp_read.tag = s.lamp_ask->second;
            s.lamp_ask.reset();
        }
        frame.lamp_read = &lamp_read;
        rhi::Error error{};
        const auto submitting = std::chrono::steady_clock::now();
        const auto result = [&] {
            const core::profile::Zone timed("module frame");
            return s.device->submit(s.device->self, frame, error);
        }();
        // Copied: the module's texels last only until its next submit. Its size is one the host's maps take.
        if (lamp_read.done && lamp_read.texels && lamp_read.size >= 128 && lamp_read.size <= 1024) {
            const auto count = std::size_t{kPointShadowFaces} * lamp_read.size * lamp_read.size;
            s.lamp_texels.assign(lamp_read.texels, lamp_read.texels + count);
            s.lamp_tag = lamp_read.done_tag;
            s.lamp_size = lamp_read.size;
            s.lamp_done = true;
        }
        if (result == rhi::Status::Ok) {
            drawn.ok = true;
            if (frame.hud.mode == rhi::kHudRepaint) {
                s.hud_valid = true;
                s.hud_width = width;
                s.hud_height = height;
            }
            // /perf's frame sections (core/frame_sections.h): the host's checks and translation, then the module's.
            namespace sections = core::frame_sections;
            sections::add("renderer checks", std::chrono::duration<float, std::milli>(submitting - checking).count());
            sections::add("module wait for GPU", timings[rhi::kTimingWait]);
            sections::add("module prepare", timings[rhi::kTimingPrepare]);
            sections::add("module record", timings[rhi::kTimingRecord]);
            sections::add("module execute and present", timings[rhi::kTimingPresent]);
            if (timings[rhi::kTimingGpu] > 0.0f) sections::add("module GPU frame", timings[rhi::kTimingGpu]);
            if (frame.gpu_passes && s.take_gpu_passes())
                for (const auto& pass : s.cpu_sections) sections::add(pass.name, pass.ms); // (none: no rows)
            if (frame.prepare_steps) {
                const auto& steps = s.prepare_steps;
                for (std::uint32_t i = 0; i < std::min(steps.count, rhi::PrepareSteps::kMax); ++i) {
                    if (!std::isfinite(steps.ms[i]) || steps.ms[i] <= 0.0f) continue;
                    std::string name = "module prepare: ";
                    name.append(steps.names[i], State::strnlen_bounded(steps.names[i], rhi::PrepareSteps::kNameBytes));
                    sections::add(core::frame_sections::intern(name), steps.ms[i]);
                }
            }
            if (const float interval = timings[rhi::kTimingInterval]; interval > 0.0f) {
                auto& p = s.presents;
                ++p.presents;
                ++p.intervals[std::min<std::size_t>(PresentStats::kBuckets - 1, static_cast<std::size_t>(interval * 10.0f))];
                p.total_ms += interval;
                p.slowest_ms = std::max(p.slowest_ms, interval);
                if (timings[rhi::kTimingRefreshes] > 1.01f) ++p.held;
                p.most_refreshes = std::max(p.most_refreshes, timings[rhi::kTimingRefreshes]);
                p.gpu_slowest_ms = std::max(p.gpu_slowest_ms, timings[rhi::kTimingGpu]);
                // Among the slowest, in order: what this frame's submit spent its time on.
                const PresentStats::Slow slow{interval, timings[rhi::kTimingWait], timings[rhi::kTimingPrepare],
                                              timings[rhi::kTimingRecord], timings[rhi::kTimingPresent],
                                              timings[rhi::kTimingGpu], timings[rhi::kTimingRefreshes]};
                auto at = p.slow_count;
                while (at > 0 && p.slowest[at - 1].interval < interval) --at;
                if (at < PresentStats::kSlowest) {
                    const auto last = std::min(p.slow_count, PresentStats::kSlowest - 1);
                    for (auto i = last; i > at; --i) p.slowest[i] = p.slowest[i - 1];
                    p.slowest[at] = slow;
                    p.slow_count = std::min(p.slow_count + 1, PresentStats::kSlowest);
                }
            }
            // Not milliseconds: the display's refreshes per shown frame, beside the times (its slowest: the worst).
            if (timings[rhi::kTimingRefreshes] > 0.0f)
                sections::add("module refreshes per shown frame (count)", timings[rhi::kTimingRefreshes]);
            return true;
        }
        if (result == rhi::Status::Skip) return false;
        if (result != rhi::Status::DeviceLost) fail("Presenting renderer frame", error);
        if (s.defer_recovery) s.loss = "Device lost presenting renderer frame";
        if (attempt != 0 || s.defer_recovery) {
            error.status = result;
            fail("Presenting renderer frame", error);
        }
        restart(s.options.vsync != 0);
    }
}

} // namespace hailstone::render
