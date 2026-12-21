#include "ui/web_textures.h"

#include <cstring>

#include <imgui_impl_vulkan.h>

#include "core/log.h"
#include "render/vk_context.h"
#include "render/vk_util.h"
#include "ui/imgui_vk_textures.h"
#include "ui/ui_textures.h"
#include "web/browser_host.h"

namespace hailstone::ui {

namespace {

// A retired texture is destroyed this many frames later: the frame that drew it last, and those in flight with it.
constexpr std::uint64_t kRetireFrames = render::VkContext::kFramesInFlight + 1;

} // namespace

struct WebTextures::Portable {
    struct Page {
        PortableUiTexture texture;
        std::uint16_t width = 0, height = 0;
        std::uint64_t retry_frame = 0;
    };
    explicit Portable(render::Renderer& owner) : renderer(owner) {}
    render::Renderer& renderer;
    std::map<Key, Page> pages;
    std::vector<std::byte> rgba;
    std::uint64_t frame = 0;
};

WebTextures::WebTextures(render::Renderer& renderer) : portable_(std::make_unique<Portable>(renderer)) {}

WebTextures::WebTextures(render::VkContext& vk) : vk_(&vk), staging_(render::VkContext::kFramesInFlight) {
    VkSamplerCreateInfo s{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    s.magFilter = s.minFilter = VK_FILTER_LINEAR;
    s.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    s.addressModeU = s.addressModeV = s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    s.maxLod = 0.0f;
    render::vk_check(vkCreateSampler(vk_->device(), &s, nullptr, &sampler_), "vkCreateSampler");
}

WebTextures::~WebTextures() {
    if (!vk_) return;
    vk_->wait_idle();
    for (auto& [key, e] : entries_) destroy(e);
    for (auto& [frame, e] : retired_) destroy(e);
    for (Staging& s : staging_) s.buffer.destroy(vk_->allocator());
    vkDestroySampler(vk_->device(), sampler_, nullptr);
}

WebTextures::View WebTextures::texture(std::uint32_t tab, web::Layer layer) const {
    if (portable_) {
        const auto it = portable_->pages.find({tab, layer});
        if (it == portable_->pages.end()) return {};
        const auto& page = it->second;
        return {page.texture.id(), page.width, page.height};
    }
    auto it = entries_.find({tab, layer});
    // No set (none could be made: record tries again each frame): nothing to draw yet.
    if (it == entries_.end() || !it->second.ready || !it->second.set) return {};
    return {it->second.set, it->second.width, it->second.height};
}

WebTextures::Entry WebTextures::make(std::uint16_t width, std::uint16_t height) {
    Entry e;
    e.width = width;
    e.height = height;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_B8G8R8A8_UNORM; // CEF's pixels as they come; a format every device samples
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    render::vk_check(vmaCreateImage(vk_->allocator(), &info, &ai, &e.image, &e.allocation, nullptr), "create web image");
    try {
        e.view = render::create_image_view(vk_->device(), e.image, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 1);
    } catch (...) {
        destroy(e);
        throw;
    }
    return e;
}

void WebTextures::destroy(Entry& e) {
    if (e.set) ui::remove_imgui_texture(e.set);
    if (e.view) vkDestroyImageView(vk_->device(), e.view, nullptr);
    if (e.image) vmaDestroyImage(vk_->allocator(), e.image, e.allocation);
    e = Entry{};
}

// Counted in the renderer's frames, not in record() calls, so a frame that does not record the tabs still counts.
void WebTextures::retire(Entry e) { retired_.emplace_back(vk_->frames_begun() + kRetireFrames, e); }

void WebTextures::collect() {
    if (retired_.empty()) return;
    const std::uint64_t now = vk_->frames_begun();
    std::erase_if(retired_, [&](auto& r) {
        if (r.first > now) return false;
        destroy(r.second);
        return true;
    });
}

void WebTextures::record(web::BrowserHost& host) {
    if (!portable_) return;
    auto& cache = *portable_;
    ++cache.frame;
    std::erase_if(cache.pages, [&](const auto& entry) {
        const web::Tab* tab = host.tab(entry.first.first);
        if (!tab) return true;
        const auto& image = entry.first.second == web::Layer::Popup ? tab->popup : tab->view;
        return !image.width || !image.height;
    });
    for (const auto id : host.tabs()) {
        const auto* tab = host.tab(id);
        if (!tab) continue;
        for (auto layer : {web::Layer::View, web::Layer::Popup}) {
            const auto& image = layer == web::Layer::Popup ? tab->popup : tab->view;
            if (!image.width || !image.height) continue;
            auto& page = cache.pages[{id, layer}];
            if (cache.frame < page.retry_frame) continue;
            if (image.dirty.empty() && page.texture.id() && !page.retry_frame &&
                page.width == image.width && page.height == image.height) continue;
            // The helper has already patched the complete BGRA image. RHI v1 textures are immutable,
            // so replace just the changed layers, reusing one RGBA conversion buffer across tabs.
            const auto pixels = std::size_t{image.width} * image.height;
            if (image.bgra.size() % 4 || image.bgra.size() / 4 != pixels) continue;
            try {
                cache.rgba.resize(image.bgra.size());
                for (std::size_t i = 0; i < cache.rgba.size(); i += 4) {
                    cache.rgba[i] = image.bgra[i + 2];
                    cache.rgba[i + 1] = image.bgra[i + 1];
                    cache.rgba[i + 2] = image.bgra[i];
                    cache.rgba[i + 3] = image.bgra[i + 3];
                }
                page.texture.upload(cache.renderer, image.width, image.height, cache.rgba);
                page.width = image.width;
                page.height = image.height;
                page.retry_frame = 0;
                host.take_dirty(id, layer);
            } catch (const std::exception& error) {
                page.retry_frame = cache.frame + 60;
                log::warn("browser: texture update deferred: {}", error.what());
            }
        }
    }
}

void WebTextures::record(const render::FrameInfo& frame, web::BrowserHost& host) {
    if (portable_) return record(host);
    collect();

    // Tabs that are gone, or have no image any more.
    for (auto it = entries_.begin(); it != entries_.end();) {
        const web::Tab* t = host.tab(it->first.first);
        const web::Image* img = t ? (it->first.second == web::Layer::Popup ? &t->popup : &t->view) : nullptr;
        if (!img || img->width == 0) {
            retire(it->second);
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }

    // What each tab changed, packed into this slot's staging buffer.
    struct Job {
        Entry* entry;
        const web::Image* image;
        std::vector<VkBufferImageCopy> regions;
    };
    std::vector<Job> jobs;
    VkDeviceSize total = 0;
    for (std::uint32_t id : host.tabs()) {
        const web::Tab* t = host.tab(id);
        for (web::Layer layer : {web::Layer::View, web::Layer::Popup}) {
            const web::Image& img = layer == web::Layer::Popup ? t->popup : t->view;
            std::vector<web::Image::Rect> dirty = host.take_dirty(id, layer);
            if (img.width == 0 || img.height == 0) continue;
            if (!web_image_fits(img.width, img.height, vk_->caps().max_image_2d)) {
                if (!too_large_logged_)
                    log::warn("browser: a {}x{} page is larger than this GPU's textures ({}); not shown", img.width,
                              img.height, vk_->caps().max_image_2d);
                too_large_logged_ = true;
                continue;
            }
            Entry& e = entries_[{id, layer}];
            if (vk_->frames_begun() < e.retry_frame) continue;
            if (e.width != img.width || e.height != img.height) {
                // Reserve before creating a replacement. A failed resize must leave a single owner of the old view.
                try {
                    if (e.image) retired_.reserve(retired_.size() + 1);
                    Entry next = make(img.width, img.height);
                    if (e.image) retire(e);
                    e = next;
                } catch (const render::DeviceLost& error) {
                    vk_->note_device_lost(error.what());
                    return;
                } catch (const std::exception& error) {
                    e.retry_frame = vk_->frames_begun() + 60;
                    e.refresh = true;
                    log::warn("browser: resize deferred: {}", error.what());
                    continue;
                }
            }
            // add_imgui_texture found no descriptor set (out of memory for a pool): tried again until one is made.
            if (e.image && !e.set) e.set = ui::add_imgui_texture(e.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            if (!e.ready || e.refresh) dirty = {{0, 0, img.width, img.height}};
            if (dirty.empty()) continue;
            Job job{&e, &img, {}};
            for (const web::Image::Rect& r : dirty) {
                if (r.width == 0 || r.height == 0 || r.x + r.width > img.width || r.y + r.height > img.height) continue;
                VkBufferImageCopy c{};
                c.bufferOffset = total;
                c.bufferRowLength = r.width;
                c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                c.imageOffset = {r.x, r.y, 0};
                c.imageExtent = {r.width, r.height, 1};
                job.regions.push_back(c);
                total += VkDeviceSize{r.width} * r.height * 4;
            }
            if (!job.regions.empty()) jobs.push_back(std::move(job));
        }
    }
    if (jobs.empty()) return;

    const auto defer = [&](VkResult failure, const char* operation) {
        // take_dirty consumed the rectangles. Preserve the last picture and refresh the entire page on retry.
        for (Job& job : jobs) {
            job.entry->refresh = true;
            job.entry->retry_frame = vk_->frames_begun() + 60;
        }
        if (failure == VK_ERROR_DEVICE_LOST) vk_->note_device_lost(operation);
        log::warn("browser: {} failed (VkResult {})", operation, static_cast<int>(failure));
    };

    Staging& s = staging_[frame.frame_slot]; // this slot's last frame is done (begin_frame_commands waited for it)
    if (s.buffer.size < total) {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = std::max<VkDeviceSize>(total, VkDeviceSize{4} << 20);
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        render::Buffer next;
        VkResult result = vmaCreateBuffer(vk_->allocator(), &info, &ai, &next.buffer, &next.allocation, &out);
        if (result != VK_SUCCESS) return defer(result, "create web staging buffer");
        s.buffer.destroy(vk_->allocator());
        s.buffer = next;
        s.buffer.size = info.size;
        s.mapped = out.pMappedData;
    }
    auto* dst = static_cast<std::byte*>(s.mapped);
    for (const Job& job : jobs) {
        const std::size_t stride = std::size_t{job.image->width} * 4;
        for (const VkBufferImageCopy& c : job.regions) {
            const std::size_t row = std::size_t{c.imageExtent.width} * 4;
            for (std::uint32_t y = 0; y < c.imageExtent.height; ++y)
                std::memcpy(dst + c.bufferOffset + y * row,
                            job.image->bgra.data() + (static_cast<std::size_t>(c.imageOffset.y) + y) * stride +
                                static_cast<std::size_t>(c.imageOffset.x) * 4,
                            row);
        }
    }
    if (VkResult result = vmaFlushAllocation(vk_->allocator(), s.buffer.allocation, 0, total); result != VK_SUCCESS)
        return defer(result, "flush browser pixels");

    using render::image_barrier;
    for (Job& job : jobs) {
        Entry& e = *job.entry;
        // The frames before may still sample it: their reads come first (a write-after-read: no access to make
        // visible).
        image_barrier(frame.cmd, e.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      e.ready ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_NONE,
                      VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vkCmdCopyBufferToImage(frame.cmd, s.buffer.buffer, e.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               static_cast<std::uint32_t>(job.regions.size()), job.regions.data());
        image_barrier(frame.cmd, e.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        e.ready = true;
        e.refresh = false;
    }
}

} // namespace hailstone::ui
