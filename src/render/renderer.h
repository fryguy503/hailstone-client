#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "render/rhi.h"

namespace hailstone::render {

// One owner for a draw-list module's device and its resource names. Names in scene batches and
// UI draw lists stay valid across a device reset. A backend sees only its own handles.
class Renderer {
public:
    Renderer(const rhi::Backend& backend, const rhi::DeviceOptions& options);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    std::string_view name() const;
    rhi::Buffer vertices(std::span<const rhi::Vertex> data);
    rhi::Buffer indices(std::span<const std::uint32_t> data);
    rhi::Texture texture(std::uint32_t width, std::uint32_t height, std::span<const std::byte> rgba);
    rhi::Texture material_texture(std::uint32_t width, std::uint32_t height, std::span<const std::byte> rgba);
    bool has_texture(rhi::Texture texture) const;
    void release(rhi::Buffer buffer);
    void release(rhi::Texture texture);

    // A false result means there was no usable surface this frame (e.g. minimized).
    // The optional capture is synchronous. It receives the exact frame presented.
    bool present(std::uint32_t width, std::uint32_t height, std::span<const rhi::Draw> draws,
                 const float (&clear)[4], std::span<std::uint8_t> capture = {},
                 const rhi::Effects* effects = nullptr, const rhi::Rings* rings = nullptr,
                 const rhi::Flora* flora = nullptr);
    void restart(bool vsync);
    // Live clients recover between frames. Standalone tools retry the submission once.
    void defer_recovery();
    const std::string& device_lost_reason() const;
    void set_msaa(std::uint32_t samples) { msaa_ = samples; }

private:
    std::uint32_t msaa_ = 1;
    struct State;
    std::unique_ptr<State> state_;
    rhi::Buffer buffer(rhi::BufferKind kind, std::span<const std::byte> bytes);
};

} // namespace hailstone::render
