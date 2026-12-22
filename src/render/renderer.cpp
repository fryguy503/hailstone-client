#include "render/renderer.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "assets/texture.h"
#include "render/device_status.h"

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

struct Resource {
    std::vector<std::byte> data;
    std::uint32_t width = 0, height = 0; // A nonzero width denotes a texture.
    rhi::BufferKind kind = rhi::BufferKind::Vertex;
    std::uint64_t native = 0;
    bool material = false;
    std::uint32_t lowest = 0, highest = 0;
};

} // namespace

struct Renderer::State {
    rhi::Backend backend;
    rhi::DeviceOptions options;
    std::unique_ptr<rhi::Device, void (*)(rhi::Device*)> device;
    std::uint64_t next = 1;
    bool defer_recovery = false;
    std::string loss;
    std::unordered_map<std::uint64_t, Resource> resources;
    std::vector<rhi::Draw> commands;

    State(const rhi::Backend& b, const rhi::DeviceOptions& opts)
        : backend(b), options(opts), device(nullptr, backend.destroy) {
        create();
    }

    static void upload(rhi::Device& target, Resource& r, rhi::Error& error) {
        if (r.material && target.mipped_texture && (r.width > 1 || r.height > 1)) {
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
        } else {
            r.native = target.buffer(target.self, r.kind, r.data.data(), r.data.size(), error).id;
        }
    }

    void create() {
        // Release the old swapchain before creating another for the same window. Publish the
        // new device only after every live handle has been restored, including a failed upload.
        device.reset();
        rhi::Error error{};
        decltype(device) replacement(backend.create(options, error), backend.destroy);
        if (!replacement) fail("Creating renderer", error);
        if (!replacement->buffer || !replacement->texture || !replacement->release_buffer ||
            !replacement->release_texture || !replacement->submit)
            throw std::runtime_error("Incomplete renderer device");
        for (auto& [id, r] : resources) {
            (void)id;
            rhi::Error replay{};
            upload(*replacement, r, replay);
            if (!r.native) fail("Restoring renderer resource", replay);
        }
        device = std::move(replacement);
        loss.clear();
    }

    std::uint64_t add(Resource r) {
        if (!device && loss.empty()) throw DeviceLost("Renderer device is unavailable");
        auto it = resources.emplace(next++, std::move(r)).first;
        // Keep building the logical scene after a loss. The next restart
        // uploads all live handles, including the rest of this zone load.
        if (!loss.empty()) return it->first;
        try {
            rhi::Error error{};
            upload(*device, it->second, error);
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

    void record(std::span<const rhi::Draw> draws) {
        commands.assign(draws.begin(), draws.end());
        for (auto& d : commands) {
            const auto& v = resources.at(d.vertices.id);
            const auto& i = resources.at(d.indices.id);
            const auto& t = resources.at(d.texture.id);
            if (v.width || i.width || !t.width || v.kind != rhi::BufferKind::Vertex ||
                i.kind != rhi::BufferKind::Index || d.blend > rhi::Blend::Overlay ||
                std::uint64_t(d.first_index) + d.index_count > i.data.size() / sizeof(std::uint32_t))
                throw std::invalid_argument("Invalid renderer draw");
            // Bounds for an entire mesh normally prove every sub-draw. For a sub-mesh
            // with a signed base vertex, check only its own range if needed.
            const auto fits = [&](std::uint32_t index) {
                const auto actual = std::int64_t(index) + d.vertex_offset;
                return actual >= 0 && static_cast<std::size_t>(actual) < v.data.size() / sizeof(rhi::Vertex);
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

rhi::Buffer Renderer::buffer(rhi::BufferKind kind, std::span<const std::byte> bytes) {
    if (bytes.empty()) throw std::invalid_argument("Empty renderer buffer");
    Resource r;
    r.kind = kind;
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
const std::string& Renderer::device_lost_reason() const { return state_->loss; }

bool Renderer::present(std::uint32_t width, std::uint32_t height, std::span<const rhi::Draw> draws,
                       const float (&clear)[4], std::span<std::uint8_t> capture, const rhi::Effects* effects,
                       const rhi::Rings* rings, const rhi::Flora* flora) {
    if (!width || !height) return false;
    if (draws.size() > std::numeric_limits<std::uint32_t>::max() ||
        (!capture.empty() && capture.size() != image_bytes(width, height)))
        throw std::invalid_argument("Invalid renderer frame size");
    auto& s = *state_;
    s.options.width = width;
    s.options.height = height;
    rhi::Frame frame{};
    if (effects) {
        const auto prefix = std::uint64_t{effects->shadow_count} + effects->reflection_count;
        if (prefix > draws.size() || (effects->shadow_count && !effects->shadow_size) || effects->shadow_size > 4096)
            throw std::invalid_argument("Invalid renderer pass range");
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
    frame.effects = effects;
    frame.rings = rings && rings->count ? rings : nullptr;
    frame.msaa = msaa_;
    frame.width = width;
    frame.height = height;
    std::copy_n(clear, 4, frame.clear);
    frame.capture = capture.empty() ? nullptr : capture.data();
    frame.count = static_cast<std::uint32_t>(draws.size());
    for (int attempt = 0;; ++attempt) {
        if (!s.loss.empty()) throw DeviceLost(s.loss);
        if (!s.device) throw DeviceLost("Renderer device is unavailable");
        s.record(draws);
        frame.draws = s.commands.data();
        frame.flora = s.record(flora);
        rhi::Error error{};
        const auto result = s.device->submit(s.device->self, frame, error);
        if (result == rhi::Status::Ok) return true;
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
