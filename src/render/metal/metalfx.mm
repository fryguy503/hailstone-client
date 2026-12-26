#include "render/metal/metalfx.h"

#import <MetalFX/MetalFX.h>

#include <algorithm>
#include <array>
#include <glm/gtc/packing.hpp>
#include <numbers>
#include <string>

#include "core/env.h"
#include "core/log.h"
#include "render/metal/scale_targets.h"
#include "render/metal/native.h"

// The frame interpolator came with macOS 26, whose SDK the client does not need to be built: what it uses of it is
// written out here and looked up when the client runs (find_interpolator, missing_calls).
@protocol HailstoneInterpolatorDescriptor <NSObject>
@property(nonatomic) MTLPixelFormat colorTextureFormat;
@property(nonatomic) MTLPixelFormat outputTextureFormat;
@property(nonatomic) MTLPixelFormat depthTextureFormat;
@property(nonatomic) MTLPixelFormat motionTextureFormat;
@property(nonatomic) NSUInteger inputWidth;
@property(nonatomic) NSUInteger inputHeight;
@property(nonatomic) NSUInteger outputWidth;
@property(nonatomic) NSUInteger outputHeight;
- (id)newFrameInterpolatorWithDevice:(id<MTLDevice>)device;
@end

@protocol HailstoneInterpolator <NSObject>
@property(nonatomic, readonly) MTLTextureUsage colorTextureUsage;
@property(nonatomic, readonly) MTLTextureUsage outputTextureUsage;
@property(nonatomic, readonly) MTLTextureUsage depthTextureUsage;
@property(nonatomic, readonly) MTLTextureUsage motionTextureUsage;
@property(nonatomic, strong) id<MTLTexture> colorTexture;
@property(nonatomic, strong) id<MTLTexture> prevColorTexture;
@property(nonatomic, strong) id<MTLTexture> depthTexture;
@property(nonatomic, strong) id<MTLTexture> motionTexture;
@property(nonatomic, strong) id<MTLTexture> outputTexture;
@property(nonatomic) float motionVectorScaleX;
@property(nonatomic) float motionVectorScaleY;
@property(nonatomic) float deltaTime;
@property(nonatomic) float nearPlane;
@property(nonatomic) float farPlane;
@property(nonatomic) float fieldOfView;
@property(nonatomic) float aspectRatio;
@property(nonatomic) float jitterOffsetX;
@property(nonatomic) float jitterOffsetY;
@property(nonatomic) BOOL shouldResetHistory;
@property(nonatomic, getter=isDepthReversed) BOOL depthReversed;
- (void)encodeToCommandBuffer:(id<MTLCommandBuffer>)commands;
@end

namespace hailstone::render::metal {
namespace {

constexpr std::string_view kName = "metalfx", kLabel = "Apple MetalFX";

// MetalFX reads the motion from a texture of two channels; the scene's has two more, the client's own.
constexpr const char* kMotionSource = R"(#include <metal_stdlib>
using namespace metal;
kernel void motion(texture2d<half, access::read> scene [[texture(0)]],
                   texture2d<half, access::write> two [[texture(1)]],
                   uint2 at [[thread_position_in_grid]]) {
    two.write(scene.read(at), at);
}
)";

bool scaler_supported(id<MTLDevice> gpu) { return gpu && [MTLFXTemporalScalerDescriptor supportsDevice:gpu]; }

// The frame interpolator's descriptor class where this macOS and GPU have one.
Class find_interpolator(id<MTLDevice> gpu) {
    Class type = NSClassFromString(@"MTLFXFrameInterpolatorDescriptor");
    return type && [type supportsDevice:gpu] ? type : nil;
}

// The first of `calls` that `object` does not take, or nullptr.
const char* missing_call(id<NSObject> object, std::initializer_list<const char*> calls) {
    for (const char* call : calls)
        if (![object respondsToSelector:NSSelectorFromString([NSString stringWithUTF8String:call])]) return call;
    return nullptr;
}

// Whether MetalFX, which needs `needed` of it, can be given `texture`.
bool usable(id<MTLTexture> texture, MTLTextureUsage needed) { return texture && (texture.usage & needed) == needed; }

id<MTLTexture> texture_of(const HailstoneUpscalerImage& image) {
    return image.image ? reinterpret_cast<VkImage>(image.image)->texture : nil;
}

class MetalFx final : public UpscalerProvider {
public:
    MetalFx() : UpscalerProvider(std::string(kName), std::string(kLabel)) {}
    ~MetalFx() override { let_go(); }

    bool create(const HailstoneUpscalerDevice& device) override {
        @autoreleasepool {
            gpu_ = static_cast<VkDevice>(device.device)->gpu;
            if (!scaler_supported(gpu_)) {
                log::warn("MetalFX: this GPU does not run its temporal upscaler");
                return false;
            }
            auto one = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR16Float
                                                                          width:1 height:1 mipmapped:NO];
            one.storageMode = MTLStorageModeShared;
            one.usage = MTLTextureUsageShaderRead;
            for (auto& exposure : exposures_)
                if (exposure = [gpu_ newTextureWithDescriptor:one]; !exposure) return false;
            reactive_ = (device.flags & HAILSTONE_UPSCALER_DEVICE_REACTIVE) != 0;
            if (@available(macOS 14.0, *))
                most_ = [MTLFXTemporalScalerDescriptor supportedInputContentMaxScaleForDevice:gpu_];
            interpolator_type_ = find_interpolator(gpu_);
            log::info("MetalFX: enlarges up to {:.1f}x, frame interpolation {}", most_,
                      interpolator_type_ ? "available" : "not on this macOS or GPU");
            return true;
        }
    }

    float max_upscale() const override { return most_; }

    bool resize(VkExtent2D render, VkExtent2D view) override {
        @autoreleasepool {
            const bool same_view = view.width == view_.width && view.height == view_.height;
            const bool same_input = render.width == render_.width && render.height == render_.height;
            const bool keep = same_view && !core::env("METAL_NO_TARGET_CACHE") &&
                              target_budget(gpu_.recommendedMaxWorkingSetSize, gpu_.currentAllocatedSize) != 0;
            // Encoded work retains its resources. Let go of the scaler's last bindings
            // before retaining the scaler itself, so the cache doesn't pin old targets.
            if (scaler_) {
                scaler_.colorTexture = nil;
                scaler_.depthTexture = nil;
                scaler_.motionTexture = nil;
                scaler_.outputTexture = nil;
                if (@available(macOS 14.4, *)) scaler_.reactiveMaskTexture = nil;
            }
            if (!keep) spare_ = nil;
            if (same_view && same_input && scaler_) {
                interpolator_ = nil;
                depth_ = nil;
                reset_ = true;
                return true;
            }
            id<MTLFXTemporalScaler> cached = nil;
            if (keep) {
                if (spare_render_.width == render.width && spare_render_.height == render.height) cached = spare_;
                spare_ = scaler_;
                spare_render_ = render_;
            }
            scaler_ = cached;
            reset_ = true;
            depth_ = nil;
            interpolator_ = nil;
            motion_ = nil;
            render_ = render;
            view_ = view;
            if (scaler_) return true;
            auto desc = [MTLFXTemporalScalerDescriptor new];
            desc.colorTextureFormat = MTLPixelFormatRGBA16Float;
            desc.depthTextureFormat = MTLPixelFormatDepth32Float;
            desc.motionTextureFormat = MTLPixelFormatRG16Float;
            desc.outputTextureFormat = MTLPixelFormatRGBA16Float;
            desc.inputWidth = render.width;
            desc.inputHeight = render.height;
            desc.outputWidth = view.width;
            desc.outputHeight = view.height;
            desc.autoExposureEnabled = NO; // the client's own exposure goes with each frame
            if (@available(macOS 14.4, *)) {
                desc.reactiveMaskTextureEnabled = reactive_;
                if (reactive_) desc.reactiveMaskTextureFormat = MTLPixelFormatR8Unorm;
            }
            @try {
                scaler_ = [desc newTemporalScalerWithDevice:gpu_];
            } @catch (NSException* e) {
                log::warn("MetalFX: {}", e.reason ? e.reason.UTF8String : "its upscaler was refused");
            }
            return scaler_ != nil;
        }
    }

    bool evaluate(const HailstoneUpscalerFrame& f) override {
        @autoreleasepool {
            ++frame_;
            const auto commands = outside_passes(static_cast<VkCommandBuffer>(f.command_buffer));
            const auto color = texture_of(f.color), depth = texture_of(f.depth), motion = texture_of(f.motion),
                       output = texture_of(f.output);
            if (!commands || !scaler_ || !motion || f.frame_slot >= exposures_.size()) return false;
            const bool direct = motion.pixelFormat == MTLPixelFormatRG16Float &&
                                usable(motion, scaler_.motionTextureUsage);
            if (!direct && !motion_ && !make_conversion()) return false;
            if (direct) motion_ = nil;
            const auto vectors = direct ? motion : motion_;
            if (!usable(color, scaler_.colorTextureUsage) || !usable(depth, scaler_.depthTextureUsage) ||
                !usable(vectors, scaler_.motionTextureUsage) || !usable(output, scaler_.outputTextureUsage)) {
                log::warn("MetalFX: it asks for textures the scene does not have");
                return false;
            }
            if (!direct) {
                id<MTLComputeCommandEncoder> pass = [commands computeCommandEncoder];
                if (!pass) return false;
                [pass setComputePipelineState:two_channels_];
                [pass setTexture:motion atIndex:0];
                [pass setTexture:motion_ atIndex:1];
                [pass dispatchThreads:MTLSizeMake(render_.width, render_.height, 1)
                    threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
                [pass endEncoding];
            }

            // Each frame in flight has its own: the GPU may still be reading the last frame's.
            const std::uint16_t exposure = glm::packHalf1x16(f.exposure);
            [exposures_[f.frame_slot] replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0
                                          withBytes:&exposure bytesPerRow:sizeof exposure];
            scaler_.exposureTexture = exposures_[f.frame_slot];
            scaler_.colorTexture = color;
            scaler_.depthTexture = depth;
            scaler_.motionTexture = vectors;
            scaler_.outputTexture = output;
            if (@available(macOS 14.4, *)) scaler_.reactiveMaskTexture = reactive_ ? texture_of(f.reactive) : nil;
            scaler_.depthReversed = YES;
            // As FSR's: the jitter in render pixels, and the way back to where a pixel was a frame ago.
            scaler_.jitterOffsetX = f.jitter_x;
            scaler_.jitterOffsetY = f.jitter_y;
            scaler_.motionVectorScaleX = f.motion_scale_x;
            scaler_.motionVectorScaleY = f.motion_scale_y;
            scaler_.reset = reset_ || (f.flags & HAILSTONE_UPSCALER_FRAME_RESET) != 0;
            reset_ = false;
            [scaler_ encodeToCommandBuffer:commands];

            depth_ = depth;
            last_ = f;
            return true;
        }
    }

    bool interpolates() const override { return interpolator_type_ != nil; }

    bool interpolate(const InBetween& b) override {
        @autoreleasepool {
            if (!interpolator_ && !make_interpolator()) {
                interpolator_type_ = nil; // the client's own from here on
                return false;
            }
            const auto commands = outside_passes(b.commands);
            const auto previous = b.previous->texture, current = b.current->texture, output = b.output->texture;
            if (!commands || !usable(current, interpolator_.colorTextureUsage) ||
                !usable(previous, interpolator_.colorTextureUsage) ||
                !usable(output, interpolator_.outputTextureUsage) ||
                !usable(depth_, interpolator_.depthTextureUsage) ||
                !usable(motion_, interpolator_.motionTextureUsage)) {
                log::warn("MetalFX: its frame interpolation asks for textures the scene does not have");
                interpolator_ = nil;
                interpolator_type_ = nil;
                return false;
            }
            interpolator_.colorTexture = current;
            interpolator_.prevColorTexture = previous;
            interpolator_.depthTexture = depth_;
            interpolator_.motionTexture = motion_;
            interpolator_.outputTexture = output;
            interpolator_.motionVectorScaleX = last_.motion_scale_x;
            interpolator_.motionVectorScaleY = last_.motion_scale_y;
            interpolator_.jitterOffsetX = last_.jitter_x;
            interpolator_.jitterOffsetY = last_.jitter_y;
            interpolator_.deltaTime = last_.frame_seconds;
            interpolator_.nearPlane = last_.near_plane;
            interpolator_.farPlane = last_.far_plane;
            interpolator_.fieldOfView = last_.fov_y * 180.0f / std::numbers::pi_v<float>;
            interpolator_.aspectRatio = static_cast<float>(view_.width) / static_cast<float>(std::max(view_.height, 1u));
            interpolator_.depthReversed = YES;
            // What it kept is of the frame before only when it made one then too.
            interpolator_.shouldResetHistory = interpolated_ + 1 != frame_;
            [interpolator_ encodeToCommandBuffer:commands];
            interpolated_ = frame_;
            return true;
        }
    }

    void destroy() override { let_go(); }

private:
    bool make_interpolator() {
        id<HailstoneInterpolatorDescriptor> desc = [[interpolator_type_ alloc] init];
        const char* missing = missing_call(
            desc, {"setColorTextureFormat:", "setOutputTextureFormat:", "setDepthTextureFormat:",
                   "setMotionTextureFormat:", "setInputWidth:", "setInputHeight:", "setOutputWidth:",
                   "setOutputHeight:", "newFrameInterpolatorWithDevice:"});
        if (!missing) {
            desc.colorTextureFormat = MTLPixelFormatRGB10A2Unorm; // kUpscaleFormat
            desc.outputTextureFormat = MTLPixelFormatRGB10A2Unorm;
            desc.depthTextureFormat = MTLPixelFormatDepth32Float;
            desc.motionTextureFormat = MTLPixelFormatRG16Float;
            desc.inputWidth = render_.width;
            desc.inputHeight = render_.height;
            desc.outputWidth = view_.width;
            desc.outputHeight = view_.height;
            @try {
                interpolator_ = [desc newFrameInterpolatorWithDevice:gpu_];
            } @catch (NSException* e) {
                log::warn("MetalFX: {}", e.reason ? e.reason.UTF8String : "its frame interpolator was refused");
            }
            if (interpolator_)
                missing = missing_call(
                    interpolator_,
                    {"colorTextureUsage", "outputTextureUsage", "depthTextureUsage", "motionTextureUsage",
                     "setColorTexture:", "setPrevColorTexture:", "setDepthTexture:", "setMotionTexture:",
                     "setOutputTexture:", "setMotionVectorScaleX:", "setMotionVectorScaleY:", "setDeltaTime:",
                     "setNearPlane:", "setFarPlane:", "setFieldOfView:", "setAspectRatio:", "setJitterOffsetX:",
                     "setJitterOffsetY:", "setShouldResetHistory:", "setDepthReversed:", "encodeToCommandBuffer:"});
        }
        if (missing) interpolator_ = nil;
        if (!interpolator_)
            log::warn("MetalFX: no frame interpolation ({}{}); the client makes the frames between itself",
                      missing ? "this macOS lacks " : "it was refused", missing ? missing : "");
        else
            log::info("MetalFX: frame interpolation is ready");
        interpolated_ = 0;
        return interpolator_ != nil;
    }

    // Only the four-channel fallback needs the conversion kernel and its private target.
    bool make_conversion() {
        if (!two_channels_) {
            NSError* error = nil;
            id<MTLLibrary> library = [gpu_ newLibraryWithSource:[NSString stringWithUTF8String:kMotionSource]
                                                        options:nil error:&error];
            id<MTLFunction> kernel = [library newFunctionWithName:@"motion"];
            if (kernel) two_channels_ = [gpu_ newComputePipelineStateWithFunction:kernel error:&error];
            if (!two_channels_) {
                log::warn("MetalFX: its motion pass was not made: {}",
                          error ? error.localizedDescription.UTF8String : "unknown error");
                return false;
            }
        }
        auto two = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRG16Float
                                                                      width:render_.width height:render_.height
                                                                  mipmapped:NO];
        two.storageMode = MTLStorageModePrivate;
        two.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        motion_ = [gpu_ newTextureWithDescriptor:two];
        return motion_ != nil;
    }

    void let_go() {
        scaler_ = nil;
        spare_ = nil;
        interpolator_ = nil;
        interpolator_type_ = nil;
        motion_ = nil;
        depth_ = nil;
        exposures_ = {};
        two_channels_ = nil;
        gpu_ = nil;
    }

    id<MTLDevice> gpu_ = nil;
    id<MTLComputePipelineState> two_channels_ = nil;
    id<MTLFXTemporalScaler> scaler_ = nil;
    id<MTLFXTemporalScaler> spare_ = nil;
    VkExtent2D spare_render_{};
    Class interpolator_type_ = nil;
    id<HailstoneInterpolator> interpolator_ = nil;
    id<MTLTexture> motion_ = nil; // the frame's, in two channels
    id<MTLTexture> depth_ = nil;  // the frame's
    std::array<id<MTLTexture>, 4> exposures_{};
    HailstoneUpscalerFrame last_{};
    VkExtent2D render_{}, view_{};
    std::uint64_t frame_ = 0, interpolated_ = 0;
    float most_ = 0.0f;
    bool reactive_ = false;
    bool reset_ = true;
};

} // namespace

std::vector<BuiltInUpscaler> built_in_upscalers() {
    @autoreleasepool {
        if (!scaler_supported(select_gpu())) return {};
        return {{std::string(kName), std::string(kLabel)}};
    }
}

std::unique_ptr<UpscalerProvider> load_upscaler(std::string_view name, const std::filesystem::path&,
                                                const std::filesystem::path&) {
    if (name == kName) return std::make_unique<MetalFx>();
    if (upscaler_from_setting(name) == Upscaler::External)
        log::warn("upscaler {}: add-on upscalers are for Vulkan; the client's own is used instead", name);
    return nullptr;
}

} // namespace hailstone::render::metal
