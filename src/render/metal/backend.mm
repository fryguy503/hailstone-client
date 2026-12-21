// Native macOS implementation of the portable draw stream. A single ordered
// queue owns all passes. Its command buffers retain the resources used by a
// submission, so releasing a logical handle never waits for the GPU.
#include "render/rhi.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <memory>
#include <type_traits>
#include <unordered_map>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "platform/window_metal.h"

namespace hailstone::render::metal {
namespace {

using namespace rhi;
constexpr auto kOutput = MTLPixelFormatBGRA8Unorm;
constexpr auto kHdr = MTLPixelFormatRGBA16Float;
constexpr auto kDepth = MTLPixelFormatDepth32Float;
constexpr unsigned kFrames = 3;
static_assert(offsetof(Draw, light) == offsetof(Draw, transform) + sizeof(Draw::transform));

[[noreturn]] void fail(const char* what, NSError* detail = nil, Status status = Status::Failed) {
    Error error{};
    error.status = status;
    std::snprintf(error.text, sizeof(error.text), "Metal: %s%s%s", what, detail ? ": " : "",
                  detail ? detail.localizedDescription.UTF8String : "");
    throw error;
}

template<class T, class F>
T guarded(Error& error, T fallback, F call) noexcept {
    @autoreleasepool {
        error = {};
        try {
            return call();
        } catch (const Error& e) {
            error = e;
            if constexpr (std::is_same_v<T, Status>) return e.status;
        } catch (const std::exception& e) {
            std::snprintf(error.text, sizeof(error.text), "Metal: %s", e.what());
        } catch (...) {
            std::snprintf(error.text, sizeof(error.text), "Metal: unknown renderer error");
        }
        return fallback;
    }
}

bool valid_size(std::uint32_t w, std::uint32_t h) { return w && h && w <= 16384 && h <= 16384; }

std::uint64_t handle() {
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

struct Geometry {
    id<MTLBuffer> buffer;
    BufferKind kind;
};

struct Target {
    id<MTLTexture> color = nil;
    id<MTLTexture> depth = nil;
    id<MTLTexture> sampled_depth = nil;
};

enum class Pass : unsigned { Classic, Shadow, Scene, Post, Overlay };

class Renderer {
public:
    explicit Renderer(const DeviceOptions& options);
    ~Renderer();
    Device api{};
    Buffer buffer(BufferKind kind, const void* data, std::uint64_t bytes);
    Texture texture(std::uint32_t w, std::uint32_t h, const std::uint8_t* const* levels, std::uint32_t count);
    void release(Buffer b) { buffers_.erase(b.id); }
    void release(Texture t) { textures_.erase(t.id); }
    Status submit(const Frame& frame);

private:
    id<MTLFunction> function(NSString* name, bool modern, bool cutout, bool use_modern, bool use_cutout);
    id<MTLRenderPipelineState> pipeline(Pass pass, Blend blend);
    id<MTLDepthStencilState> depth_state(MTLCompareFunction compare, bool write);
    id<MTLSamplerState> sampler(bool repeat, bool linear, bool material = false);
    id<MTLTexture> attachment(NSUInteger width, NSUInteger height, MTLPixelFormat format, MTLTextureUsage usage);
    void resize(Target& target, NSUInteger width, NSUInteger height, bool hdr, bool sample_depth);
    void copy_depth(id<MTLCommandBuffer> commands, const Target& target);
    void draw(id<MTLRenderCommandEncoder> encoder, Pass pass, const Frame& frame,
              std::uint32_t first, std::uint32_t end, NSUInteger width, NSUInteger height);
    void render(id<MTLCommandBuffer> commands, Pass pass, const Frame& frame, const Target& target,
                std::uint32_t first, std::uint32_t end);
    void finish(id<MTLCommandBuffer> commands) const;
    std::uint32_t validate(const Frame& frame);

    platform::MetalWindow window_;
    CAMetalLayer* layer_ = nil;
    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLLibrary> library_ = nil;
    MTLVertexDescriptor* layout_ = nil;
    id<MTLRenderPipelineState> pipelines_[5][5]{};
    id<MTLComputePipelineState> depth_copy_ = nil;
    id<MTLDepthStencilState> depth_write_ = nil, depth_read_ = nil, depth_off_ = nil;
    id<MTLSamplerState> linear_ = nil, material_ = nil, point_ = nil, clamp_ = nil;
    id<MTLTexture> fallback_ = nil, hidden_color_ = nil;
    Target shadow_, mirror_, scene_, classic_;
    std::unordered_map<std::uint64_t, Geometry> buffers_;
    std::unordered_map<std::uint64_t, id<MTLTexture>> textures_;
    id<MTLCommandBuffer> pending_[kFrames]{};
    unsigned slot_ = 0;
};

Renderer::Renderer(const DeviceOptions& options) : window_(options.sdl_window), layer_(window_.layer()) {
    if (!layer_) fail("could not create SDL Metal view");
    device_ = MTLCreateSystemDefaultDevice();
    if (!device_) fail("no compatible Metal device");
    queue_ = [device_ newCommandQueue];
    if (!queue_) fail("could not create command queue");
    layer_.device = device_;
    layer_.pixelFormat = kOutput;
    layer_.framebufferOnly = NO; // The capture path blits out of the final colour attachment.
    layer_.displaySyncEnabled = options.vsync != 0;
    layer_.allowsNextDrawableTimeout = YES;
    if (!options.shader_directory) fail("missing shader directory");
    NSString* directory = [NSString stringWithUTF8String:options.shader_directory];
    if (!directory.length) fail("invalid shader directory");
    NSURL* url = [NSURL fileURLWithPath:[directory stringByAppendingPathComponent:@"hailstone.metallib"]];
    NSError* error = nil;
    library_ = [device_ newLibraryWithURL:url error:&error];
    if (!library_) fail("loading hailstone.metallib", error);
    auto depth = [library_ newFunctionWithName:@"rhi_depth"];
    if (!depth) fail("missing rhi_depth in hailstone.metallib");
    depth_copy_ = [device_ newComputePipelineStateWithFunction:depth error:&error];
    if (!depth_copy_) fail("creating depth conversion pipeline", error);

    // SPIRV-Cross binds the Draw push constants at vertex buffer zero.
    layout_ = [MTLVertexDescriptor vertexDescriptor];
    const auto attribute = [&](NSUInteger index, MTLVertexFormat format, NSUInteger offset) {
        layout_.attributes[index].format = format;
        layout_.attributes[index].offset = offset;
        layout_.attributes[index].bufferIndex = 1;
    };
    attribute(0, MTLVertexFormatFloat3, offsetof(Vertex, x));
    attribute(1, MTLVertexFormatFloat2, offsetof(Vertex, u));
    attribute(2, MTLVertexFormatUChar4Normalized, offsetof(Vertex, r));
    attribute(3, MTLVertexFormatFloat4, offsetof(Vertex, nx));
    layout_.layouts[1].stride = sizeof(Vertex);
    depth_write_ = depth_state(MTLCompareFunctionLessEqual, true);
    depth_read_ = depth_state(MTLCompareFunctionLessEqual, false);
    depth_off_ = depth_state(MTLCompareFunctionAlways, false);
    linear_ = sampler(true, true);
    material_ = sampler(true, true, true);
    point_ = sampler(false, false);
    clamp_ = sampler(false, true);
    const std::uint8_t white[]{255, 255, 255, 255};
    const std::uint8_t* level = white;
    const auto fallback = texture(1, 1, &level, 1);
    fallback_ = textures_.at(fallback.id);
    release(fallback);
    if (options.log) {
        NSString* name = device_.name;
        options.log(1, name.UTF8String, [name lengthOfBytesUsingEncoding:NSUTF8StringEncoding]);
    }
}

Renderer::~Renderer() {
    for (auto& commands : pending_) [commands waitUntilCompleted];
    layer_.device = nil;
}

id<MTLSamplerState> Renderer::sampler(bool repeat, bool linear, bool material) {
    auto desc = [MTLSamplerDescriptor new];
    desc.minFilter = desc.magFilter = linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    desc.sAddressMode = desc.tAddressMode = repeat ? MTLSamplerAddressModeRepeat : MTLSamplerAddressModeClampToEdge;
    if (material) {
        desc.mipFilter = MTLSamplerMipFilterLinear;
        desc.maxAnisotropy = 8;
    }
    auto state = [device_ newSamplerStateWithDescriptor:desc];
    if (!state) fail("creating sampler");
    return state;
}

id<MTLDepthStencilState> Renderer::depth_state(MTLCompareFunction compare, bool write) {
    auto desc = [MTLDepthStencilDescriptor new];
    desc.depthCompareFunction = compare;
    desc.depthWriteEnabled = write;
    auto state = [device_ newDepthStencilStateWithDescriptor:desc];
    if (!state) fail("creating depth state");
    return state;
}

id<MTLFunction> Renderer::function(NSString* name, bool modern, bool cutout, bool use_modern, bool use_cutout) {
    NSError* error = nil;
    id<MTLFunction> fn = nil;
    if (use_modern || use_cutout) {
        auto values = [MTLFunctionConstantValues new];
        if (use_cutout) [values setConstantValue:&cutout type:MTLDataTypeBool atIndex:0];
        if (use_modern) [values setConstantValue:&modern type:MTLDataTypeBool atIndex:1];
        fn = [library_ newFunctionWithName:name constantValues:values error:&error];
    } else {
        fn = [library_ newFunctionWithName:name];
    }
    if (!fn) fail(name.UTF8String, error);
    return fn;
}

id<MTLRenderPipelineState> Renderer::pipeline(Pass pass, Blend blend) {
    auto& cached = pipelines_[static_cast<unsigned>(pass)][static_cast<unsigned>(blend)];
    if (cached) return cached;
    const bool shadow = pass == Pass::Shadow, post = pass == Pass::Post;
    const bool scene = pass == Pass::Scene;
    const bool cutout = blend == Blend::Cutout;
    auto desc = [MTLRenderPipelineDescriptor new];
    if (!post) desc.vertexDescriptor = layout_;
    if (!post && pass != Pass::Overlay) desc.depthAttachmentPixelFormat = kDepth;
    desc.vertexFunction = function(shadow ? @"rhi_shadow_vert" : post ? @"rhi_post_vert" : @"rhi_vert",
                                   scene, false, !shadow && !post, false);
    desc.fragmentFunction = function(shadow ? @"rhi_shadow_frag" : post ? @"rhi_post_frag" : @"rhi_frag",
                                     scene, cutout, !shadow && !post, !post);
    if (!shadow) {
        auto color = desc.colorAttachments[0];
        color.pixelFormat = scene ? kHdr : kOutput;
        if (blend == Blend::Alpha || blend == Blend::Overlay || blend == Blend::Additive) {
            color.blendingEnabled = YES;
            color.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
            color.destinationRGBBlendFactor = blend == Blend::Additive ? MTLBlendFactorOne
                                                                       : MTLBlendFactorOneMinusSourceAlpha;
            color.sourceAlphaBlendFactor = MTLBlendFactorOne;
            color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        }
    }
    NSError* error = nil;
    cached = [device_ newRenderPipelineStateWithDescriptor:desc error:&error];
    if (!cached) fail("creating graphics pipeline", error);
    return cached;
}

Buffer Renderer::buffer(BufferKind kind, const void* data, std::uint64_t bytes) {
    const auto stride = kind == BufferKind::Vertex ? sizeof(Vertex) : sizeof(std::uint32_t);
    if ((kind != BufferKind::Vertex && kind != BufferKind::Index) || !data || !bytes || bytes % stride ||
        bytes > device_.maxBufferLength)
        fail("invalid buffer data");
    auto buffer = [device_ newBufferWithBytes:data length:static_cast<NSUInteger>(bytes)
                                     options:MTLResourceStorageModeShared];
    if (!buffer) fail("allocating geometry buffer");
    const auto key = handle();
    buffers_.emplace(key, Geometry{buffer, kind});
    return {key};
}

Texture Renderer::texture(std::uint32_t w, std::uint32_t h, const std::uint8_t* const* levels, std::uint32_t count) {
    if (!valid_size(w, h) || !levels || !count || count > static_cast<std::uint32_t>(std::bit_width(std::max(w, h))))
        fail("invalid RGBA mip chain");
    auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                  width:w height:h mipmapped:count > 1];
    desc.mipmapLevelCount = count;
    // Use Metal's CPU-writable default. Unified system memory alone doesn't
    // guarantee support for shared textures on Intel Macs.
    desc.usage = MTLTextureUsageShaderRead;
    auto texture = [device_ newTextureWithDescriptor:desc];
    if (!texture) fail("allocating texture");
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!levels[i]) fail("missing RGBA mip level");
        [texture replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:i withBytes:levels[i] bytesPerRow:w * 4u];
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    const auto key = handle();
    textures_.emplace(key, texture);
    return {key};
}

id<MTLTexture> Renderer::attachment(NSUInteger width, NSUInteger height, MTLPixelFormat format, MTLTextureUsage usage) {
    auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
    desc.storageMode = MTLStorageModePrivate;
    desc.usage = usage;
    auto result = [device_ newTextureWithDescriptor:desc];
    if (!result) fail("allocating render target");
    return result;
}

void Renderer::resize(Target& target, NSUInteger width, NSUInteger height, bool hdr, bool sample_depth) {
    if (target.depth.width == width && target.depth.height == height) return;
    // Build a complete replacement before letting go of the previous size.
    Target next;
    if (hdr) next.color = attachment(width, height, kHdr, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    MTLTextureUsage usage = MTLTextureUsageRenderTarget;
    if (sample_depth) {
        usage |= MTLTextureUsageShaderRead;
        next.sampled_depth = attachment(width, height, MTLPixelFormatR32Float,
                                       MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead);
    }
    next.depth = attachment(width, height, kDepth, usage);
    target = next;
}

void Renderer::copy_depth(id<MTLCommandBuffer> commands, const Target& target) {
    auto encoder = [commands computeCommandEncoder];
    if (!encoder) fail("starting depth copy", nil, Status::DeviceLost);
    [encoder setComputePipelineState:depth_copy_];
    [encoder setTexture:target.depth atIndex:0];
    [encoder setTexture:target.sampled_depth atIndex:1];
    const auto groups = MTLSizeMake((target.depth.width + 7) / 8, (target.depth.height + 7) / 8, 1);
    [encoder dispatchThreadgroups:groups threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [encoder endEncoding];
}

std::uint32_t Renderer::validate(const Frame& frame) {
    const auto* fx = frame.effects;
    if (!valid_size(frame.width, frame.height) || (frame.count && !frame.draws)) fail("invalid frame");
    if (fx && (std::uint64_t{fx->shadow_count} + fx->reflection_count > frame.count ||
               (fx->shadow_count && (!fx->shadow_size || fx->shadow_size > 4096))))
        fail("invalid pass ranges");
    if (fx) pipeline(Pass::Post, Blend::Opaque);
    auto overlay = frame.count;
    for (std::uint32_t i = 0; i < frame.count; ++i) {
        const auto& draw = frame.draws[i];
        const auto vb = buffers_.find(draw.vertices.id), ib = buffers_.find(draw.indices.id);
        if (vb == buffers_.end() || vb->second.kind != BufferKind::Vertex ||
            ib == buffers_.end() || ib->second.kind != BufferKind::Index || !textures_.contains(draw.texture.id) ||
            std::uint64_t{draw.first_index} + draw.index_count > ib->second.buffer.length / sizeof(std::uint32_t) ||
            draw.blend > Blend::Overlay)
            fail("invalid draw resources");
        Pass pass = Pass::Classic;
        if (fx) {
            if (draw.blend == Blend::Overlay) overlay = std::min(i, overlay);
            if ((i >= overlay && (i < fx->shadow_count + fx->reflection_count || draw.blend != Blend::Overlay)) ||
                (i < fx->shadow_count && draw.blend > Blend::Cutout))
                fail("invalid pass order");
            pass = i < fx->shadow_count ? Pass::Shadow : i < overlay ? Pass::Scene : Pass::Overlay;
        }
        pipeline(pass, draw.blend);
    }
    return overlay;
}

void Renderer::draw(id<MTLRenderCommandEncoder> encoder, Pass pass, const Frame& frame,
                    std::uint32_t first, std::uint32_t end, NSUInteger width, NSUInteger height) {
    const auto* fx = frame.effects;
    const bool shadow = pass == Pass::Shadow;
    if (!shadow) {
        // The mirror never samples itself. A disabled pass binds a valid
        // stand-in even when the shader branch that reads it is inactive.
        const bool lighting = pass == Pass::Scene && fx;
        const bool mirror = lighting && first < fx->shadow_count + fx->reflection_count;
        static constexpr Effects empty{};
        [encoder setFragmentBytes:(lighting ? fx->data : empty.data) length:sizeof(empty.data) atIndex:0];
        [encoder setFragmentTexture:(lighting && fx->shadow_count ? shadow_.sampled_depth : fallback_) atIndex:1];
        [encoder setFragmentTexture:(lighting && !mirror && fx->reflection_count ? mirror_.color : fallback_) atIndex:2];
        [encoder setFragmentSamplerState:point_ atIndex:1];
        [encoder setFragmentSamplerState:clamp_ atIndex:2];
    }
    const Draw* previous = nullptr;
    for (std::uint32_t i = first; i < end; ++i) {
        const auto& item = frame.draws[i];
        if (!item.index_count) continue;
        MTLScissorRect rect{0, 0, width, height};
        if (item.width && item.height) {
            if (item.x >= width || item.y >= height) continue;
            rect = {item.x, item.y, std::min<NSUInteger>(item.width, width - item.x),
                    std::min<NSUInteger>(item.height, height - item.y)};
        }
        [encoder setScissorRect:rect];
        if (!previous || previous->blend != item.blend) {
            [encoder setRenderPipelineState:pipeline(pass, item.blend)];
            const auto depth = item.blend == Blend::Overlay ? depth_off_
                             : item.blend <= Blend::Cutout ? depth_write_ : depth_read_;
            [encoder setDepthStencilState:depth];
        }
        if (!previous || previous->texture.id != item.texture.id) {
            auto texture = textures_.at(item.texture.id);
            [encoder setFragmentTexture:texture atIndex:0];
            [encoder setFragmentSamplerState:(texture.mipmapLevelCount > 1 ? material_ : linear_) atIndex:0];
        }
        if (!previous || previous->vertices.id != item.vertices.id)
            [encoder setVertexBuffer:buffers_.at(item.vertices.id).buffer offset:0 atIndex:1];
        const NSUInteger bytes = sizeof(item.transform) + (shadow ? 0 : sizeof(item.light));
        [encoder setVertexBytes:item.transform length:bytes atIndex:0];
        [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:item.index_count
                           indexType:MTLIndexTypeUInt32 indexBuffer:buffers_.at(item.indices.id).buffer
                   indexBufferOffset:NSUInteger{item.first_index} * sizeof(std::uint32_t)
                       instanceCount:1 baseVertex:item.vertex_offset baseInstance:0];
        previous = &item;
    }
}

void Renderer::render(id<MTLCommandBuffer> commands, Pass pass, const Frame& frame, const Target& target,
                      std::uint32_t first, std::uint32_t end) {
    auto desc = [MTLRenderPassDescriptor renderPassDescriptor];
    const auto* c = frame.clear;
    if (target.color) {
        auto color = desc.colorAttachments[0];
        color.texture = target.color;
        color.loadAction = pass == Pass::Post ? MTLLoadActionDontCare : MTLLoadActionClear;
        color.storeAction = MTLStoreActionStore;
        color.clearColor = pass == Pass::Scene ? MTLClearColorMake(c[0] * c[0], c[1] * c[1], c[2] * c[2], c[3])
                                               : MTLClearColorMake(c[0], c[1], c[2], c[3]);
    }
    if (target.depth) {
        desc.depthAttachment.texture = target.depth;
        desc.depthAttachment.loadAction = MTLLoadActionClear;
        desc.depthAttachment.storeAction = target.sampled_depth ? MTLStoreActionStore : MTLStoreActionDontCare;
        desc.depthAttachment.clearDepth = 1;
    }
    auto encoder = [commands renderCommandEncoderWithDescriptor:desc];
    if (!encoder) fail("starting render pass", nil, Status::DeviceLost);
    auto surface = target.color ? target.color : target.depth;
    [encoder setViewport:MTLViewport{0, 0, static_cast<double>(surface.width), static_cast<double>(surface.height), 0, 1}];
    [encoder setCullMode:MTLCullModeNone];
    if (pass == Pass::Post) {
        [encoder setRenderPipelineState:pipeline(pass, Blend::Opaque)];
        [encoder setFragmentBytes:frame.effects->data length:sizeof(frame.effects->data) atIndex:0];
        [encoder setFragmentTexture:scene_.sampled_depth atIndex:1];
        [encoder setFragmentTexture:scene_.color atIndex:2];
        [encoder setFragmentSamplerState:point_ atIndex:1];
        [encoder setFragmentSamplerState:clamp_ atIndex:2];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        pass = Pass::Overlay;
    }
    if (first != end) draw(encoder, pass, frame, first, end, surface.width, surface.height);
    [encoder endEncoding];
    if (target.sampled_depth) copy_depth(commands, target);
}

void Renderer::finish(id<MTLCommandBuffer> commands) const {
    if (!commands) return;
    [commands waitUntilCompleted];
    if (commands.status == MTLCommandBufferStatusError)
        fail("executing frame", commands.error, Status::DeviceLost);
}

Status Renderer::submit(const Frame& frame) {
    if (!frame.width || !frame.height || window_.minimized()) return Status::Skip;
    const auto overlay = validate(frame);
    finish(pending_[slot_]);
    pending_[slot_] = nil;
    const NSUInteger width = frame.width, height = frame.height;
    const auto size = CGSizeMake(static_cast<CGFloat>(width), static_cast<CGFloat>(height));
    if (!CGSizeEqualToSize(layer_.drawableSize, size)) layer_.drawableSize = size;

    // A hidden probe may have no drawable at all. Keep rendering it at
    // the requested size, including UI and readback.
    id<CAMetalDrawable> drawable = nil;
    if (!window_.hidden()) {
        drawable = [layer_ nextDrawable];
        if (!drawable || drawable.texture.width != width || drawable.texture.height != height) return Status::Skip;
    } else if (hidden_color_.width != width || hidden_color_.height != height) {
        hidden_color_ = attachment(width, height, kOutput, MTLTextureUsageRenderTarget);
    }
    Target output;
    output.color = drawable ? drawable.texture : hidden_color_;
    auto commands = [queue_ commandBuffer];
    if (!commands) fail("creating command buffer", nil, Status::DeviceLost);
    if (const auto* fx = frame.effects) {
        classic_ = {};
        if (fx->shadow_count) {
            resize(shadow_, fx->shadow_size, fx->shadow_size, false, true);
            render(commands, Pass::Shadow, frame, shadow_, 0, fx->shadow_count);
        }
        const auto start = fx->shadow_count + fx->reflection_count;
        if (fx->reflection_count) {
            resize(mirror_, std::max<NSUInteger>(1, width / 2), std::max<NSUInteger>(1, height / 2), true, false);
            render(commands, Pass::Scene, frame, mirror_, fx->shadow_count, start);
        }
        resize(scene_, width, height, true, true);
        render(commands, Pass::Scene, frame, scene_, start, overlay);
        render(commands, Pass::Post, frame, output, overlay, frame.count);
    } else {
        scene_ = {};
        mirror_ = {};
        shadow_ = {};
        resize(classic_, width, height, false, false);
        output.depth = classic_.depth;
        render(commands, Pass::Classic, frame, output, 0, frame.count);
    }
    id<MTLBuffer> readback = nil;
    const NSUInteger row = (width * 4 + 255) / 256 * 256;
    if (frame.capture) {
        readback = [device_ newBufferWithLength:row * height options:MTLResourceStorageModeShared];
        if (!readback) fail("allocating readback buffer");
        auto blit = [commands blitCommandEncoder];
        if (!blit) fail("starting readback", nil, Status::DeviceLost);
        [blit copyFromTexture:output.color sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(width, height, 1) toBuffer:readback destinationOffset:0
            destinationBytesPerRow:row destinationBytesPerImage:row * height];
        [blit endEncoding];
    }
    if (drawable) [commands presentDrawable:drawable];
    [commands commit];
    pending_[slot_] = commands;
    slot_ = (slot_ + 1) % kFrames;
    if (readback) {
        finish(commands);
        const auto* data = static_cast<const std::uint8_t*>(readback.contents);
        for (NSUInteger y = 0; y < height; ++y) {
            auto* dst = frame.capture + y * width * 4;
            const auto* src = data + y * row;
            for (NSUInteger x = 0; x < width; ++x, dst += 4, src += 4) {
                dst[0] = src[2];
                dst[1] = src[1];
                dst[2] = src[0];
                dst[3] = src[3];
            }
        }
    }
    return Status::Ok;
}

Device* create(const DeviceOptions& options, Error& error) {
    return guarded(error, static_cast<Device*>(nullptr), [&] {
        auto renderer = std::make_unique<Renderer>(options);
        renderer->api = {
            renderer.get(),
            [](void* self, BufferKind kind, const void* data, std::uint64_t bytes, Error& e) {
                return guarded(e, Buffer{}, [&] { return static_cast<Renderer*>(self)->buffer(kind, data, bytes); });
            },
            [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* data, Error& e) {
                return guarded(e, Texture{}, [&] { return static_cast<Renderer*>(self)->texture(w, h, &data, 1); });
            },
            [](void* self, Buffer b) { static_cast<Renderer*>(self)->release(b); },
            [](void* self, Texture t) { static_cast<Renderer*>(self)->release(t); },
            [](void* self, const Frame& frame, Error& e) {
                return guarded(e, Status::Failed, [&] { return static_cast<Renderer*>(self)->submit(frame); });
            },
            [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* const* levels,
               std::uint32_t count, Error& e) {
                return guarded(e, Texture{}, [&] { return static_cast<Renderer*>(self)->texture(w, h, levels, count); });
            }
        };
        return &renderer.release()->api;
    });
}

void destroy(Device* device) {
    @autoreleasepool {
        if (device) delete static_cast<Renderer*>(device->self);
    }
}

constexpr Backend kBackend{kAbi, sizeof(Backend), "metal", create, destroy, Surface::Metal};

} // namespace
} // namespace hailstone::render::metal

extern "C" __attribute__((visibility("default"))) const hailstone::render::rhi::Backend*
hailstone_renderer_v4() noexcept {
    return &hailstone::render::metal::kBackend;
}
