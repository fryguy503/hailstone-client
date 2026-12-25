#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <volk.h>
#include <vk_mem_alloc.h>

#include "render/texture_prepare.h"

namespace hailstone::assets { struct Image; }

namespace hailstone::render {

class VkContext;
struct GpuSharedTexture;

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void destroy(VmaAllocator allocator);
};

struct Texture {
    Texture() = default;
    Texture(const Texture&) = default; // retirement callbacks intentionally retain shared imports
    Texture& operator=(const Texture&) = default;
    Texture(Texture&& other) noexcept { *this = std::move(other); }
    Texture& operator=(Texture&& other) noexcept {
        if (this != &other) {
            image = std::exchange(other.image, VK_NULL_HANDLE);
            allocation = std::exchange(other.allocation, VK_NULL_HANDLE);
            view = std::exchange(other.view, VK_NULL_HANDLE);
            width = std::exchange(other.width, 0);
            height = std::exchange(other.height, 0);
            shared = std::move(other.shared);
        }
        return *this;
    }
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    // An imported image has its own local Vulkan objects, with an external payload kept by this owner.
    std::shared_ptr<GpuSharedTexture> shared;
    void destroy(VkDevice device, VmaAllocator allocator);
};


// Collects uploads of device-local buffers and textures and performs them in
// one submission. submit() does not wait for it (VkContext::submit_upload): the
// frames submitted after it see the results, and its staging memory is freed
// once the GPU is done with it. A target destroyed soon after goes through
// VkContext::retire (or after VkContext::wait_idle).
class UploadBatch {
public:
    explicit UploadBatch(VkContext& vk) : vk_(vk) {}
    virtual ~UploadBatch();
    UploadBatch(const UploadBatch&) = delete;
    UploadBatch& operator=(const UploadBatch&) = delete;

    Buffer buffer(std::span<const std::byte> data, VkBufferUsageFlags usage);
    // A buffer filled in pieces: the target is created once, and each piece is staged and copied on its own, so
    // the staging holds one piece at a time. A zone's vertex buffer is as big as the zone's geometry, and staging
    // it whole would double that while the copy is made.
    Buffer buffer_pieces(std::span<const std::byte> data, VkBufferUsageFlags usage, std::size_t piece_bytes);
    // The same of `size` bytes made as they are staged: `piece` gives the `n` bytes from `at`, good until its next call.
    using Piece = std::function<std::span<const std::byte>(std::size_t at, std::size_t n)>;
    Buffer buffer_pieces(std::size_t size, const Piece& piece, VkBufferUsageFlags usage, std::size_t piece_bytes);

    // The staging this batch holds (host memory the GPU has not read yet).
    std::size_t staging_bytes() const { return staged_; }

    // BCn images are uploaded compressed when the device supports it and
    // decompressed otherwise. Single-level RGBA8 images get a full mip chain; single-level colour images of any format
    // get theirs from assets::build_color_mips, except those gpu_builds_mips() leaves to the GPU (blitted on an sRGB
    // view, the CPU chain again where the device cannot blit one: DeviceCaps::srgb_mip_blit).
    Texture texture(const assets::Image& image, TextureUse use = TextureUse::Data);
    // Only immutable assets: an available external cache can share their payload with other client processes.
    // Colour mips are finalized on the CPU before the external UNORM image is content-keyed and uploaded.
    // Mutable/UI uploads continue to use texture(). Unsupported images retain the normal private upload.
    Texture immutable_texture(const assets::Image& image, TextureUse use = TextureUse::Data);

    virtual void submit();
    void discard(); // release abandoned staging without submitting its commands

private:
    struct PendingBuffer {
        Buffer staging;
        Buffer target;
        VkDeviceSize target_offset = 0; // where in the target the staging goes
        VkDeviceSize size = 0;           // how many bytes (0: the staging's whole size)
    };
    struct PendingTexture {
        Buffer staging;
        VkImage image;
        std::vector<VkBufferImageCopy> regions;
        std::uint32_t mip_levels;
        std::uint32_t width, height;
        bool generate_mips; // the levels are blitted from level 0 (on an sRGB-typed image: in linear light)
    };

    template <class Write> Buffer staging(std::size_t bytes, Write write);
    void stage_buffer(std::span<const std::byte> bytes, Buffer target, std::size_t offset);
    std::size_t staged_ = 0;

    VkContext& vk_;
    std::vector<PendingBuffer> buffers_;
    std::vector<PendingTexture> textures_;
};

} // namespace hailstone::render
