// The shared scene allocates through VMA and ImGui binds dedicated allocations directly.
// Both front ends own ordinary Metal resources here, with no Vulkan device or allocator.
#include "render/metal/native.h"
#include "render/metal/scale_targets.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <new>

struct VkDeviceMemory_T {
    VkDeviceSize size = 0;
    std::uint32_t type = 0;
    id<MTLResource> resource = nil;
    void* mapped = nullptr;
};

struct VmaAllocator_T {
    VkDevice device = nullptr;
    VkPhysicalDeviceMemoryProperties properties{};
    std::atomic<VkDeviceSize> bytes{};
    std::atomic<std::uint32_t> count{};
};

struct VmaAllocation_T {
    VkDeviceMemory_T memory;
};

namespace hailstone::render::metal {
namespace {

struct Format {
    MTLPixelFormat pixel;
    NSUInteger bytes;
    NSUInteger block = 1;
};

constexpr Format format_info(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R8_UNORM: return {MTLPixelFormatR8Unorm, 1};
    case VK_FORMAT_R8G8_UNORM: return {MTLPixelFormatRG8Unorm, 2};
    case VK_FORMAT_R8G8B8A8_UNORM: return {MTLPixelFormatRGBA8Unorm, 4};
    case VK_FORMAT_R8G8B8A8_SNORM: return {MTLPixelFormatRGBA8Snorm, 4};
    case VK_FORMAT_R8G8B8A8_SRGB: return {MTLPixelFormatRGBA8Unorm_sRGB, 4};
    case VK_FORMAT_B8G8R8A8_UNORM: return {MTLPixelFormatBGRA8Unorm, 4};
    case VK_FORMAT_B8G8R8A8_SRGB: return {MTLPixelFormatBGRA8Unorm_sRGB, 4};
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return {MTLPixelFormatRGB10A2Unorm, 4};
    case VK_FORMAT_R16_SFLOAT: return {MTLPixelFormatR16Float, 2};
    case VK_FORMAT_R16_SNORM: return {MTLPixelFormatR16Snorm, 2};
    case VK_FORMAT_R16G16_SFLOAT: return {MTLPixelFormatRG16Float, 4};
    case VK_FORMAT_R16G16_SNORM: return {MTLPixelFormatRG16Snorm, 4};
    case VK_FORMAT_R16G16B16A16_SFLOAT: return {MTLPixelFormatRGBA16Float, 8};
    case VK_FORMAT_R16G16B16A16_UINT: return {MTLPixelFormatRGBA16Uint, 8};
    case VK_FORMAT_R32_SFLOAT: return {MTLPixelFormatR32Float, 4};
    case VK_FORMAT_R32_UINT: return {MTLPixelFormatR32Uint, 4};
    case VK_FORMAT_R32G32_SFLOAT: return {MTLPixelFormatRG32Float, 8};
    case VK_FORMAT_R32G32_UINT: return {MTLPixelFormatRG32Uint, 8};
    case VK_FORMAT_R32G32B32A32_SFLOAT: return {MTLPixelFormatRGBA32Float, 16};
    case VK_FORMAT_D16_UNORM: return {MTLPixelFormatDepth16Unorm, 2};
    case VK_FORMAT_D32_SFLOAT: return {MTLPixelFormatDepth32Float, 4};
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return {MTLPixelFormatBC1_RGBA, 8, 4};
    case VK_FORMAT_BC2_UNORM_BLOCK: return {MTLPixelFormatBC2_RGBA, 16, 4};
    case VK_FORMAT_BC3_UNORM_BLOCK: return {MTLPixelFormatBC3_RGBA, 16, 4};
    case VK_FORMAT_BC4_UNORM_BLOCK: return {MTLPixelFormatBC4_RUnorm, 8, 4};
    case VK_FORMAT_BC5_UNORM_BLOCK: return {MTLPixelFormatBC5_RGUnorm, 16, 4};
    case VK_FORMAT_BC7_UNORM_BLOCK: return {MTLPixelFormatBC7_RGBAUnorm, 16, 4};
    default: return {MTLPixelFormatInvalid, 0};
    }
}

constexpr NSUInteger blocks(std::uint32_t pixels, NSUInteger block) {
    return (pixels + block - 1) / block;
}
static_assert(blocks(1, 4) == 1 && blocks(4, 4) == 1 && blocks(5, 4) == 2);

constexpr std::uint32_t kPrivate = 0, kShared = 1;

void memory_properties(VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties* out) {
    *out = {};
    out->memoryHeapCount = 1;
    out->memoryHeaps[0] = {device->gpu.recommendedMaxWorkingSetSize, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    out->memoryTypeCount = 2;
    out->memoryTypes[kPrivate] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0};
    out->memoryTypes[kShared] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                 VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0};
}

void format_properties(VkPhysicalDevice device, VkFormat format, VkFormatProperties* out) {
    *out = {};
    const auto f = format_info(format);
    if (!f.bytes || (f.block > 1 && !device->gpu.supportsBCTextureCompression)) return;
    auto& flags = out->optimalTilingFeatures;
    flags = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if (format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_D16_UNORM) {
        // The shadow sampler uses hardware depth comparison.
        flags |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        return;
    }
    const bool integer = format == VK_FORMAT_R32_UINT || format == VK_FORMAT_R32G32_UINT ||
                         format == VK_FORMAT_R16G16B16A16_UINT;
    const bool float32 = format == VK_FORMAT_R32_SFLOAT || format == VK_FORMAT_R32G32_SFLOAT ||
                         format == VK_FORMAT_R32G32B32A32_SFLOAT;
    if (!integer && (!float32 || device->gpu.supports32BitFloatFiltering))
        flags |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (f.block > 1) return;
    flags |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if (format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_R8G8B8A8_UNORM)
        flags |= VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if (format != VK_FORMAT_R8G8B8A8_SRGB && format != VK_FORMAT_B8G8R8A8_SRGB)
        flags |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
}

VkResult image_properties(VkPhysicalDevice device, VkFormat format, VkImageType type, VkImageTiling tiling,
                          VkImageUsageFlags usage, VkImageCreateFlags, VkImageFormatProperties* out) {
    *out = {};
    VkFormatProperties properties{};
    format_properties(device, format, &properties);
    const auto features = properties.optimalTilingFeatures;
    if (!features || tiling != VK_IMAGE_TILING_OPTIMAL || (type != VK_IMAGE_TYPE_2D && type != VK_IMAGE_TYPE_3D) ||
        ((usage & VK_IMAGE_USAGE_STORAGE_BIT) && !(features & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) ||
        ((usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && !(features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) ||
        ((usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
         !(features & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    // Apple Silicon, Metal feature set tables, texture dimensions and array length.
    const bool volume = type == VK_IMAGE_TYPE_3D;
    out->maxExtent = volume ? VkExtent3D{2048, 2048, 2048} : VkExtent3D{16384, 16384, 1};
    out->maxArrayLayers = volume ? 1 : 2048;
    out->maxMipLevels = static_cast<std::uint32_t>(std::bit_width(out->maxExtent.width));
    out->maxResourceSize = device->gpu.recommendedMaxWorkingSetSize;
    out->sampleCounts = VK_SAMPLE_COUNT_1_BIT;
    if (!volume && (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)))
        for (auto count : {2u, 4u, 8u})
            if ([device->gpu supportsTextureSampleCount:count]) out->sampleCounts |= count;
    return VK_SUCCESS;
}

VkResult buffer(VkDevice device, const VkBufferCreateInfo& info, MTLResourceOptions options, VkBuffer* out) {
    if (!info.size || info.size > device->gpu.maxBufferLength) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto native = [device->gpu newBufferWithLength:static_cast<NSUInteger>(info.size) options:options];
    if (!native) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *out = new (std::nothrow) VkBuffer_T{native};
    return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}

VkResult image(VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks*, VkImage* out) {
    const auto format = format_info(info->format);
    if (format.pixel == MTLPixelFormatInvalid || (format.block > 1 && !device->gpu.supportsBCTextureCompression))
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    auto desc = [MTLTextureDescriptor new];
    desc.pixelFormat = format.pixel;
    desc.width = info->extent.width;
    desc.height = info->extent.height;
    desc.depth = info->extent.depth;
    desc.arrayLength = info->arrayLayers;
    desc.mipmapLevelCount = info->mipLevels;
    desc.sampleCount = info->samples;
    desc.storageMode = MTLStorageModePrivate;
    if (info->imageType == VK_IMAGE_TYPE_3D) desc.textureType = MTLTextureType3D;
    else if (info->samples != VK_SAMPLE_COUNT_1_BIT) desc.textureType = MTLTextureType2DMultisample;
    else desc.textureType = info->arrayLayers > 1 ? MTLTextureType2DArray : MTLTextureType2D;

    MTLTextureUsage usage = MTLTextureUsageUnknown;
    if (info->usage & VK_IMAGE_USAGE_SAMPLED_BIT) usage |= MTLTextureUsageShaderRead;
    if (info->usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
        usage |= MTLTextureUsageRenderTarget;
    if (info->usage & VK_IMAGE_USAGE_STORAGE_BIT) {
        usage |= MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        if (info->format == VK_FORMAT_R32_UINT) {
            if (@available(macOS 14.0, *)) usage |= MTLTextureUsageShaderAtomic;
            else return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        // Frame generation and FSR clear storage images with a render pass load action.
        if (info->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) usage |= MTLTextureUsageRenderTarget;
    }
    if (info->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) usage |= MTLTextureUsagePixelFormatView;
    desc.usage = usage;
    auto native = [device->gpu newTextureWithDescriptor:desc];
    if (!native) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *out = new (std::nothrow) VkImage_T{native, info->format, nullptr, info->usage};
    return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}

VkResult view(VkDevice, const VkImageViewCreateInfo* info, const VkAllocationCallbacks*, VkImageView* out) {
    auto texture = info->image->texture;
    if (!texture) {
        // A drawable's texture becomes available only on acquire.
        auto* empty = new (std::nothrow) VkImageView_T{};
        if (!empty) return VK_ERROR_OUT_OF_HOST_MEMORY;
        info->image->drawable_view = *out = empty;
        return VK_SUCCESS;
    }
    const auto format = pixel_format(info->format);
    if (format == MTLPixelFormatInvalid) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    const auto& range = info->subresourceRange;
    if (range.baseMipLevel >= texture.mipmapLevelCount || range.baseArrayLayer >= texture.arrayLength)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto levels = range.levelCount == VK_REMAINING_MIP_LEVELS
                      ? texture.mipmapLevelCount - range.baseMipLevel : range.levelCount;
    const auto slices = range.layerCount == VK_REMAINING_ARRAY_LAYERS
                      ? texture.arrayLength - range.baseArrayLayer : range.layerCount;
    if (!levels || levels + range.baseMipLevel > texture.mipmapLevelCount ||
        !slices || slices + range.baseArrayLayer > texture.arrayLength) return VK_ERROR_INITIALIZATION_FAILED;
    // Views of FSR mips and individual shadow faces start at zero in their own coordinate space.
    MTLTextureType type = texture.textureType;
    if (type == MTLTextureType2DArray && info->viewType == VK_IMAGE_VIEW_TYPE_2D) type = MTLTextureType2D;
    else if (type == MTLTextureType2D && info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY) type = MTLTextureType2DArray;
    if (format != texture.pixelFormat || type != texture.textureType || levels != texture.mipmapLevelCount ||
        slices != texture.arrayLength) {
        texture = [texture newTextureViewWithPixelFormat:format textureType:type
                                                  levels:NSMakeRange(range.baseMipLevel, levels)
                                                  slices:NSMakeRange(range.baseArrayLayer, slices)];
        if (!texture) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    *out = new (std::nothrow) VkImageView_T{texture};
    return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}

MTLSamplerAddressMode address(VkSamplerAddressMode mode) {
    switch (mode) {
    case VK_SAMPLER_ADDRESS_MODE_REPEAT: return MTLSamplerAddressModeRepeat;
    case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT: return MTLSamplerAddressModeMirrorRepeat;
    case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER: return MTLSamplerAddressModeClampToBorderColor;
    default: return MTLSamplerAddressModeClampToEdge;
    }
}

VkResult sampler(VkDevice device, const VkSamplerCreateInfo* info, const VkAllocationCallbacks*, VkSampler* out) {
    const auto filter = [](VkFilter f) {
        return f == VK_FILTER_LINEAR ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    };
    auto desc = [MTLSamplerDescriptor new];
    desc.supportArgumentBuffers = YES;
    desc.sAddressMode = address(info->addressModeU);
    desc.tAddressMode = address(info->addressModeV);
    desc.rAddressMode = address(info->addressModeW);
    if (info->borderColor == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE) desc.borderColor = MTLSamplerBorderColorOpaqueWhite;
    desc.minFilter = filter(info->minFilter);
    desc.magFilter = filter(info->magFilter);
    desc.mipFilter = info->maxLod <= 0.0f ? MTLSamplerMipFilterNotMipmapped
        : info->mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
    desc.lodMinClamp = std::max(0.0f, info->minLod);
    desc.lodMaxClamp = std::max(desc.lodMinClamp, info->maxLod);
    if (info->anisotropyEnable) desc.maxAnisotropy = static_cast<NSUInteger>(std::clamp(info->maxAnisotropy, 1.0f, 16.0f));
    if (info->compareEnable) desc.compareFunction = static_cast<MTLCompareFunction>(info->compareOp);
    auto native = [device->gpu newSamplerStateWithDescriptor:desc];
    if (!native) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *out = new (std::nothrow) VkSampler_T{native};
    return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}

bool valid_range(VkDeviceSize capacity, VkDeviceSize offset, VkDeviceSize size) {
    return offset <= capacity && (size == VK_WHOLE_SIZE || size <= capacity - offset);
}

// Metal's shared buffers are coherent. Command-buffer completion still gates CPU readback.
VkResult check_ranges(VkDevice, std::uint32_t count, const VkMappedMemoryRange* ranges) {
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& r = ranges[i];
        if (!r.memory->mapped || !valid_range(r.memory->size, r.offset, r.size)) return VK_ERROR_MEMORY_MAP_FAILED;
    }
    return VK_SUCCESS;
}

} // namespace

MTLPixelFormat pixel_format(VkFormat format) { return format_info(format).pixel; }

NSUInteger row_bytes(VkFormat format, std::uint32_t width) {
    const auto f = format_info(format);
    return blocks(width, f.block) * f.bytes;
}

NSUInteger rows(VkFormat format, std::uint32_t height) { return blocks(height, format_info(format).block); }

void install_resources() {
    vkGetPhysicalDeviceMemoryProperties = memory_properties;
    vkGetPhysicalDeviceFormatProperties = format_properties;
    vkGetPhysicalDeviceImageFormatProperties = image_properties;
    vkGetPhysicalDeviceImageFormatProperties2 = [](VkPhysicalDevice device, const VkPhysicalDeviceImageFormatInfo2* info,
                                                   VkImageFormatProperties2* out) {
        // The external-memory broker has no transport in this module.
        if (info->pNext) return VK_ERROR_FORMAT_NOT_SUPPORTED;
        return image_properties(device, info->format, info->type, info->tiling, info->usage, info->flags,
                                &out->imageFormatProperties);
    };
    vkCreateImage = image;
    vkDestroyImage = [](VkDevice, VkImage object, const VkAllocationCallbacks*) { delete object; };
    vkCreateImageView = view;
    vkDestroyImageView = [](VkDevice, VkImageView object, const VkAllocationCallbacks*) { delete object; };
    vkCreateSampler = sampler;
    vkDestroySampler = [](VkDevice, VkSampler object, const VkAllocationCallbacks*) { delete object; };

    // ImGui binds a whole buffer or atlas per allocation. The Metal object already owns its backing store.
    vkCreateBuffer = [](VkDevice device, const VkBufferCreateInfo* info, const VkAllocationCallbacks*, VkBuffer* out) {
        return buffer(device, *info, MTLResourceStorageModeShared, out);
    };
    vkDestroyBuffer = [](VkDevice, VkBuffer object, const VkAllocationCallbacks*) { delete object; };
    vkGetBufferMemoryRequirements = [](VkDevice, VkBuffer b, VkMemoryRequirements* out) {
        *out = {b->buffer.length, 16, 1u << kShared};
    };
    vkGetImageMemoryRequirements = [](VkDevice, VkImage i, VkMemoryRequirements* out) {
        *out = {i->texture.allocatedSize, 1, 1u << kPrivate};
    };
    vkAllocateMemory = [](VkDevice, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks*, VkDeviceMemory* out) {
        *out = new (std::nothrow) VkDeviceMemory_T{info->allocationSize, info->memoryTypeIndex};
        return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
    };
    vkFreeMemory = [](VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks*) { delete memory; };
    vkBindBufferMemory = [](VkDevice, VkBuffer b, VkDeviceMemory memory, VkDeviceSize offset) {
        if (offset || memory->type != kShared || b->buffer.length > memory->size) return VK_ERROR_MEMORY_MAP_FAILED;
        memory->resource = b->buffer;
        memory->mapped = b->buffer.contents;
        memory->size = b->buffer.length;
        return VK_SUCCESS;
    };
    vkBindImageMemory = [](VkDevice, VkImage i, VkDeviceMemory memory, VkDeviceSize offset) {
        if (offset || memory->type != kPrivate || i->texture.allocatedSize > memory->size)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        memory->resource = i->texture;
        return VK_SUCCESS;
    };
    vkMapMemory = [](VkDevice, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags,
                     void** data) {
        if (!memory->mapped || !valid_range(memory->size, offset, size)) return VK_ERROR_MEMORY_MAP_FAILED;
        *data = static_cast<std::byte*>(memory->mapped) + offset;
        return VK_SUCCESS;
    };
    vkUnmapMemory = [](VkDevice, VkDeviceMemory) {};
    vkFlushMappedMemoryRanges = check_ranges;
    vkInvalidateMappedMemoryRanges = check_ranges;
}

bool matches_target(VkImage image, VkFormat format, VkImageUsageFlags usage, VkExtent2D extent) {
    return image->format == format && image->usage == usage && image->texture.sampleCount == 1 &&
           image->texture.width == extent.width && image->texture.height == extent.height;
}

VkDeviceSize target_bytes(VkImage image) { return image->texture.allocatedSize; }

VkDeviceSize scale_budget(VkDevice device) {
    return target_budget(device->gpu.recommendedMaxWorkingSetSize, device->gpu.currentAllocatedSize);
}

} // namespace hailstone::render::metal

namespace {

namespace native = hailstone::render::metal;

void track(VmaAllocator allocator, VmaAllocation allocation, VmaAllocationInfo* info) {
    allocator->bytes.fetch_add(allocation->memory.size, std::memory_order_relaxed);
    allocator->count.fetch_add(1, std::memory_order_relaxed);
    if (info) vmaGetAllocationInfo(allocator, allocation, info);
}

void release(VmaAllocator allocator, VmaAllocation allocation) {
    if (!allocation) return;
    allocator->bytes.fetch_sub(allocation->memory.size, std::memory_order_relaxed);
    allocator->count.fetch_sub(1, std::memory_order_relaxed);
    delete allocation;
}

} // namespace

extern "C" {

VkResult vmaCreateAllocator(const VmaAllocatorCreateInfo* info, VmaAllocator* out) {
    auto* allocator = new (std::nothrow) VmaAllocator_T{};
    if (!allocator) return VK_ERROR_OUT_OF_HOST_MEMORY;
    allocator->device = info->device;
    native::memory_properties(info->physicalDevice, &allocator->properties);
    *out = allocator;
    return VK_SUCCESS;
}

void vmaDestroyAllocator(VmaAllocator allocator) { delete allocator; }

// There is no pool to age. Query Metal's live budget when requested.
void vmaSetCurrentFrameIndex(VmaAllocator, std::uint32_t) {}

void vmaGetMemoryProperties(VmaAllocator allocator, const VkPhysicalDeviceMemoryProperties** out) {
    *out = &allocator->properties;
}

void vmaGetHeapBudgets(VmaAllocator allocator, VmaBudget* out) {
    const auto bytes = allocator->bytes.load(std::memory_order_relaxed);
    const auto count = allocator->count.load(std::memory_order_relaxed);
    out->statistics = {count, count, bytes, bytes};
    out->usage = allocator->device->gpu.currentAllocatedSize;
    out->budget = allocator->device->gpu.recommendedMaxWorkingSetSize;
}

void vmaGetAllocationInfo(VmaAllocator, VmaAllocation allocation, VmaAllocationInfo* info) {
    *info = {};
    info->memoryType = allocation->memory.type;
    info->size = allocation->memory.size;
    info->deviceMemory = &allocation->memory;
    info->pMappedData = allocation->memory.mapped;
}

VkResult vmaCreateBuffer(VmaAllocator allocator, const VkBufferCreateInfo* info, const VmaAllocationCreateInfo* request,
                         VkBuffer* out, VmaAllocation* allocation, VmaAllocationInfo* details) {
    const bool mapped = (request->flags & VMA_ALLOCATION_CREATE_MAPPED_BIT) != 0;
    MTLResourceOptions options = mapped ? MTLResourceStorageModeShared : MTLResourceStorageModePrivate;
    if (mapped && (request->flags & VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT))
        options |= MTLResourceCPUCacheModeWriteCombined;
    VkBuffer object = nullptr;
    const auto status = native::buffer(allocator->device, *info, options, &object);
    if (status != VK_SUCCESS) return status;
    auto* record = new (std::nothrow) VmaAllocation_T{};
    if (!record) {
        delete object;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    record->memory.size = object->buffer.length;
    record->memory.type = mapped ? native::kShared : native::kPrivate;
    record->memory.resource = object->buffer;
    if (mapped) record->memory.mapped = object->buffer.contents;
    track(allocator, record, details);
    *allocation = record;
    *out = object;
    return VK_SUCCESS;
}

void vmaDestroyBuffer(VmaAllocator allocator, VkBuffer object, VmaAllocation allocation) {
    delete object;
    release(allocator, allocation);
}

VkResult vmaCreateImage(VmaAllocator allocator, const VkImageCreateInfo* info, const VmaAllocationCreateInfo*,
                        VkImage* out, VmaAllocation* allocation, VmaAllocationInfo* details) {
    VkImage object = nullptr;
    const auto status = native::image(allocator->device, info, nullptr, &object);
    if (status != VK_SUCCESS) return status;
    auto* record = new (std::nothrow) VmaAllocation_T{};
    if (!record) {
        delete object;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    record->memory.size = object->texture.allocatedSize;
    record->memory.type = native::kPrivate;
    record->memory.resource = object->texture;
    track(allocator, record, details);
    *allocation = record;
    *out = object;
    return VK_SUCCESS;
}

void vmaDestroyImage(VmaAllocator allocator, VkImage object, VmaAllocation allocation) {
    delete object;
    release(allocator, allocation);
}

VkResult vmaFlushAllocation(VmaAllocator, VmaAllocation allocation, VkDeviceSize offset, VkDeviceSize size) {
    return native::valid_range(allocation->memory.size, offset, size) ? VK_SUCCESS : VK_ERROR_MEMORY_MAP_FAILED;
}

VkResult vmaInvalidateAllocation(VmaAllocator allocator, VmaAllocation allocation, VkDeviceSize offset, VkDeviceSize size) {
    return vmaFlushAllocation(allocator, allocation, offset, size);
}

} // extern "C"
