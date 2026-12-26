// The scene records primary commands once, then submits them to one ordered Metal queue.
// Encode as the scene records. No replay list or CPU round trip for a draw or dispatch.
#include "render/metal/native.h"
#include "render/metal/depth_pass.h"
#include "render/metal/frame_time.h"
#include "render/metal/pass_times.h"
#include "render/metal/sample_pass.h"
#include "render/metal/zone_icb.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/log.h"
#include "render/debug_labels.h"

namespace hailstone::render::metal {
namespace {
void open_depth_encoder(VkCommandBuffer cmd);
}

// Kept by one fenced command buffer only. The next use can rewrite the entire list without a CPU wait.
struct ZoneIcb {
    id<MTLIndirectCommandBuffer> list = nil;
    id<MTLBuffer> arguments = nil;
    std::uint32_t capacity = 0;
    bool failed = false, logged = false;

    id<MTLBuffer> source = nil, indices = nil;
    std::uint32_t chunks = 0;
    bool declared = false;

    void reset() {
        source = indices = nil;
        chunks = 0;
        declared = false;
    }
    bool reserve(VkDevice device, std::uint32_t count);
    void encode(VkCommandBuffer cmd, std::uint32_t count);
    bool execute(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, std::uint32_t count, std::uint32_t stride);
};

static MTLStoreAction store_action(SampleStore s) {
    if (s.store) return s.resolve ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionStore;
    return s.resolve ? MTLStoreActionMultisampleResolve : MTLStoreActionDontCare;
}

// When a frame's encoders ran on the GPU (pass_times.h), where the GPU can say so at their stages' ends: four counter
// samples a render encoder, two another. Read once the frame slot's fence has completed.
struct PassClock {
    static constexpr NSUInteger kSamples = 1024, kUntimed = ~NSUInteger{0};
    struct Pass {
        const char* name;
        NSUInteger first;
        bool render;
        bool external_after = false;
    };
    id<MTLCounterSampleBuffer> samples = nil;
    NSUInteger used = 0;
    bool failed = false;
    std::vector<Pass> passes;
    ClockPair baseline;
    double tick_ns = 0.0;
    unsigned until_sample = 0;

    static ClockPair sample(id<MTLDevice> gpu) {
        MTLTimestamp cpu_time = 0, gpu_time = 0;
        [gpu sampleTimestamps:&cpu_time gpuTimestamp:&gpu_time];
        return {cpu_time, gpu_time};
    }

    // The first of `count` samples for the next encoder, kUntimed when it is not timed.
    NSUInteger take(VkDevice device, const char* name, bool render) {
        if (!device->timestamps || failed) return kUntimed;
        if (!samples) {
            auto desc = [MTLCounterSampleBufferDescriptor new];
            desc.counterSet = device->timestamps;
            desc.storageMode = MTLStorageModeShared;
            desc.sampleCount = kSamples;
            samples = [device->gpu newCounterSampleBufferWithDescriptor:desc error:nil];
            failed = !samples;
            if (failed) return kUntimed;
        }
        const NSUInteger count = render ? 4 : 2;
        if (used + count > kSamples) return kUntimed;
        if (!used && !until_sample) baseline = sample(device->gpu);
        passes.push_back({name, used, render});
        return std::exchange(used, used + count);
    }

    void read(id<MTLDevice> gpu, std::vector<GpuSection>& out) {
        out.clear();
        if (!used) return;
        // Sampling can enter the kernel. Calibrate on the first timed frame, then occasionally per slot.
        if (!until_sample) {
            tick_ns = baseline.tick_ns(sample(gpu));
            if (tick_ns > 0.0) until_sample = 64;
        } else --until_sample;
        @autoreleasepool {
            NSData* data = [samples resolveCounterRange:NSMakeRange(0, used)];
            if (data.length >= used * sizeof(MTLCounterResultTimestamp)) {
                const auto* ticks = static_cast<const MTLCounterResultTimestamp*>(data.bytes);
                const auto tick = [&](NSUInteger i) {
                    const auto t = ticks[i].timestamp;
                    return t == MTLCounterErrorValue ? std::uint64_t{0} : std::uint64_t{t};
                };
                std::vector<PassTimes> times;
                times.reserve(passes.size());
                for (const auto& p : passes) {
                    PassTimes& t = times.emplace_back(PassTimes{p.name});
                    t.external_after = p.external_after;
                    const NSUInteger pixels = p.render ? p.first + 2 : p.first;
                    if (p.render) {
                        t.vertex_begin = tick(p.first);
                        // A begin that was not read would stretch the stage back to the clock's start.
                        t.vertex_end = t.vertex_begin ? tick(p.first + 1) : 0;
                    }
                    t.pixel_begin = tick(pixels);
                    t.pixel_end = t.pixel_begin ? tick(pixels + 1) : 0;
                }
                share_pass_times(times, out, tick_ns);
            }
        }
        used = 0;
        passes.clear();
    }
};

} // namespace hailstone::render::metal

struct VkCommandBuffer_T {
    VkDevice device = nullptr;
    id<MTLCommandBuffer> commands = nil;
    id<MTLRenderCommandEncoder> render = nil;
    VkImageView_T pending_depth{};
    std::uint32_t pending_layers = 1;
    id<MTLComputeCommandEncoder> compute = nil;
    const char* compute_name = nullptr;
    id<MTLBlitCommandEncoder> blit = nil;
    VkResult status = VK_SUCCESS;
    bool time_frame = false;
    hailstone::render::metal::Bindings bindings;
    std::unique_ptr<hailstone::render::metal::ZoneIcb> zone_icb;
    VkPipeline graphics = nullptr, kernel = nullptr;
    id<MTLBuffer> indices = nil;
    NSUInteger index_offset = 0;
    MTLIndexType index_type = MTLIndexTypeUInt32;
    MTLCullMode cull = MTLCullModeNone;
    MTLWinding winding = MTLWindingClockwise;
    VkCompareOp compare = VK_COMPARE_OP_ALWAYS;
    float bias = 0, slope = 0, clamp = 0;
    bool flip = false, clipped = false, dirty = true, raster_dirty = true;
    VkRect2D area{}, scissor{};
    VkViewport viewport{};
    id<MTLBuffer> vertices[hailstone::render::metal::kVertexBuffers]{};
    NSUInteger vertex_offsets[hailstone::render::metal::kVertexBuffers]{};
    id<MTLBuffer> staging = nil;
    NSUInteger used = 0;
    // The samples a pixel of the open render encoder's targets. What its multisampled ones store waits for the
    // encoder's end (sample_pass.h): the first three colours', then the depth's.
    NSUInteger samples = 1;
    struct LateStore {
        bool open = false;
        hailstone::render::metal::SampleStore begun;
    };
    static constexpr std::size_t kLateDepth = 3;
    std::array<LateStore, kLateDepth + 1> late{};
    hailstone::render::metal::SampleUse sample_use = hailstone::render::metal::SampleUse::AsBegun;
    // The open labels (render/debug_labels.h), the outermost first, and the next encoder's own name (name_pass).
    std::array<const char*, 4> labels{};
    std::size_t label_count = 0;
    const char* pass_name = nullptr;
    hailstone::render::metal::PassClock clock;

    void end_render() {
        namespace metal = hailstone::render::metal;
        for (std::size_t i = 0; i < late.size(); ++i) {
            if (!late[i].open) continue;
            const auto action = metal::store_action(metal::sample_store(late[i].begun, sample_use, i == kLateDepth));
            if (i == kLateDepth) [render setDepthStoreAction:action];
            else [render setColorStoreAction:action atIndex:i];
        }
        late = {};
        sample_use = metal::SampleUse::AsBegun;
        if (zone_icb) zone_icb->declared = false;
        [render endEncoding];
    }

    // The name of the encoder about to open, from name_pass or from the outermost open label.
    const char* next_name() const { return pass_name ? pass_name : label_count ? labels[0] : "other passes"; }
    const char* encoder_name() {
        const char* name = next_name();
        pass_name = nullptr;
        return name;
    }

    void finish() {
        if (pending_depth.texture) pending_depth = {};
        if (!render && !compute && !blit) return;
        @autoreleasepool {
            if (render) end_render();
            [compute endEncoding];
            [blit endEncoding];
            render = nil;
            compute = nil;
            blit = nil;
        }
    }

    void reset() {
        finish();
        auto* owner = device;
        auto reusable = staging;
        auto times = std::move(clock); // the last frame's, read by begin_frame_timing
        auto zone = std::move(zone_icb);
        if (zone) zone->reset();
        *this = VkCommandBuffer_T{};
        zone_icb = std::move(zone);
        device = owner;
        staging = reusable;
        clock = std::move(times);
    }

    void transfer() {
        if (!blit) {
            finish();
            @autoreleasepool {
                auto desc = [MTLBlitPassDescriptor blitPassDescriptor];
                const char* name = encoder_name();
                using hailstone::render::metal::PassClock;
                if (const auto first = time_frame ? clock.take(device, name, false) : PassClock::kUntimed;
                    first != PassClock::kUntimed) {
                    auto at = desc.sampleBufferAttachments[0];
                    at.sampleBuffer = clock.samples;
                    at.startOfEncoderSampleIndex = first;
                    at.endOfEncoderSampleIndex = first + 1;
                }
                blit = [commands blitCommandEncoderWithDescriptor:desc];
                if (time_frame || device->validation) blit.label = [NSString stringWithUTF8String:name];
            }
            if (!blit) status = VK_ERROR_DEVICE_LOST;
        }
    }

    // A frame slot's fence is complete before its command buffer resets. Reuse
    // that slot's small uploads, leaving each copy's source intact until then.
    void update(VkBuffer dst, NSUInteger offset, NSUInteger bytes, const void* data, std::uint32_t word) {
        if (bytes > staging.length - used) {
            const auto capacity = std::max<NSUInteger>(4096, used + bytes);
            // A command buffer retains any earlier allocation when this one grows.
            staging = [device->gpu newBufferWithLength:capacity options:MTLResourceStorageModeShared];
            used = 0;
            if (!staging) {
                status = VK_ERROR_OUT_OF_DEVICE_MEMORY;
                return;
            }
        }
        auto* start = static_cast<std::byte*>(staging.contents) + used;
        if (data) std::memcpy(start, data, bytes);
        else std::fill_n(reinterpret_cast<std::uint32_t*>(start), bytes / sizeof(word), word);
        transfer();
        [blit copyFromBuffer:staging sourceOffset:used toBuffer:dst->buffer destinationOffset:offset size:bytes];
        used += bytes;
    }

    bool draw() {
        if (clipped || status != VK_SUCCESS) return false;
        if (!render && pending_depth.texture) {
            hailstone::render::metal::open_depth_encoder(this);
            if (!render) return false;
        }
        if (!render || !graphics) {
            status = VK_ERROR_INITIALIZATION_FAILED;
            return false;
        }
        if (dirty) {
            const auto* p = graphics;
            const bool single = p->samples > 1 && samples == 1;
            auto state = hailstone::render::metal::pipeline_state(device, graphics, single, flip);
            if (!state) {
                status = VK_ERROR_INITIALIZATION_FAILED;
                return false;
            }
            [render setRenderPipelineState:state];
            // None in a pass without depth, where the encoder keeps its own: always, nothing written.
            if (auto depth = p->depths[p->dynamic_compare ? compare : p->compare]) [render setDepthStencilState:depth];
            [render setDepthBias:(p->bias ? bias : 0.0f) slopeScale:(p->bias ? slope : 0.0f)
                           clamp:(p->bias ? clamp : 0.0f)];
            dirty = false;
            raster_dirty = true;
        }
        if (raster_dirty) {
            [render setCullMode:(graphics->dynamic_cull ? cull : graphics->cull)];
            [render setFrontFacingWinding:(graphics->dynamic_winding ? winding : graphics->winding)];
            raster_dirty = false;
        }
        bindings.apply(render, graphics);
        return true;
    }
};

struct VkCommandPool_T {
    std::vector<std::unique_ptr<VkCommandBuffer_T>> buffers;
    ~VkCommandPool_T() {
        for (auto& cmd : buffers) cmd->finish();
    }
};

// The completion block owns the signal even if recovery destroys the fence first.
struct VkFence_T {
    struct Signal {
        explicit Signal(bool signalled) : ready(signalled) {}
        std::atomic_bool ready;
        float gpu_ms = 0.0f;
    };
    std::shared_ptr<Signal> signal;
};

// Acquisition, rendering and presentation are ordered on the same Metal queue.
struct VkSemaphore_T {};

namespace hailstone::render::metal {

bool ZoneIcb::reserve(VkDevice device, std::uint32_t count) {
    if (failed) return false;
    if (count <= capacity) return true;
    @autoreleasepool {
        auto desc = [MTLIndirectCommandBufferDescriptor new];
        desc.commandTypes = MTLIndirectCommandTypeDrawIndexed;
        desc.inheritBuffers = YES;
        desc.inheritPipelineState = YES;
        list = [device->gpu newIndirectCommandBufferWithDescriptor:desc maxCommandCount:count
                                                          options:MTLResourceStorageModePrivate];
        auto encoder = [device->zone_icb_function newArgumentEncoderWithBufferIndex:2];
        arguments = encoder ? [device->gpu newBufferWithLength:encoder.encodedLength
                                                       options:MTLResourceStorageModeShared] : nil;
        if (!list || !arguments) {
            log::warn("Metal zone ICB allocation failed, keeping ordinary indirect draws");
            failed = true;
            return false;
        }
        list.label = @"Zone visibility draws";
        [encoder setArgumentBuffer:arguments offset:0];
        [encoder setIndirectCommandBuffer:list atIndex:0];
        capacity = count;
        return true;
    }
}

void ZoneIcb::encode(VkCommandBuffer cmd, std::uint32_t count) {
    // Do not overwrite a list already referenced by earlier draws in this command buffer.
    chunks = 0;
    if (source || !cmd->indices || cmd->index_offset || cmd->index_type != MTLIndexTypeUInt32) return;
    auto draws = visibility_commands(cmd->bindings.compute.sets[0], count);
    if (!draws || !reserve(cmd->device, count)) return;
    source = draws;
    indices = cmd->indices; // the pre-pass's index buffer, checked again at execution
    chunks = count;
    const auto index_count = static_cast<std::uint32_t>(indices.length / sizeof(std::uint32_t));
    auto encoder = cmd->compute;
    auto pipeline = cmd->device->zone_icb;
    [encoder memoryBarrierWithScope:MTLBarrierScopeBuffers];
    [encoder setComputePipelineState:pipeline];
    [encoder setBuffer:source offset:0 atIndex:0];
    [encoder setBuffer:indices offset:0 atIndex:1];
    [encoder setBuffer:arguments offset:0 atIndex:2];
    [encoder setBytes:&index_count length:sizeof(index_count) atIndex:3];
    [encoder useResource:list usage:MTLResourceUsageWrite];
    [encoder dispatchThreads:MTLSizeMake(count, 1, 1)
       threadsPerThreadgroup:MTLSizeMake(pipeline.threadExecutionWidth, 1, 1)];
    cmd->bindings.compute.pipeline = nullptr; // restore all slots on the next ordinary dispatch
}

bool ZoneIcb::execute(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, std::uint32_t count,
                      std::uint32_t stride) {
    if (!zone_icb_range(chunks, offset, count, stride) || source != buffer->buffer || indices != cmd->indices ||
        cmd->index_offset || cmd->index_type != MTLIndexTypeUInt32 || cmd->flip || cmd->samples != 1 ||
        cmd->graphics->primitive != MTLPrimitiveTypeTriangle || !cmd->graphics->states[0].supportIndirectCommandBuffers)
        return false;
    if (!declared) {
        [cmd->render useResource:indices usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        declared = true;
    }
    // No whole-list optimization: each material must be able to start in the middle of the list.
    [cmd->render executeCommandsInBuffer:list withRange:NSMakeRange(offset / kZoneIcbStride, count)];
    if (!logged) {
        log::info("Metal zone ICB active ({} chunks in this frame slot)", chunks);
        logged = true;
    }
    return true;
}

float begin_frame_timing(VkFence fence, VkCommandBuffer cmd, bool enabled, std::vector<GpuSection>& out) {
    // Only this command buffer carries the scene. Uploads, empty submissions
    // on abandoned frames and presentation use separate command buffers.
    cmd->time_frame = enabled;
    const float ms = std::exchange(fence->signal->gpu_ms, 0.0f);
    if (ms <= 0.0f) {
        cmd->clock.used = 0;
        cmd->clock.passes.clear();
        if (!enabled) cmd->clock.until_sample = 0;
        return 0.0f;
    }
    cmd->clock.read(cmd->device->gpu, out);
    if (!enabled) cmd->clock.until_sample = 0;
    if (out.empty()) out.assign(1, GpuSection{"Metal frame", ms});
    return ms;
}

void name_pass(VkCommandBuffer cmd, const char* name) { cmd->pass_name = name; }

void end_samples(VkCommandBuffer cmd, SampleUse use) { cmd->sample_use = use; }

id<MTLCommandBuffer> outside_passes(VkCommandBuffer cmd) {
    if (cmd->status != VK_SUCCESS) return nil;
    cmd->finish();
    if (cmd->time_frame && !cmd->clock.passes.empty()) cmd->clock.passes.back().external_after = true;
    return cmd->commands;
}

namespace {

std::mutex completion_mutex;
std::condition_variable completion;

VkResult wait_fences(VkDevice device, std::uint32_t count, const VkFence* fences, VkBool32 all, std::uint64_t ns) {
    const auto satisfied = [&] {
        if (device->lost->load()) return true;
        for (std::uint32_t i = 0; i < count; ++i) {
            const bool ready = fences[i]->signal->ready.load();
            if (all && !ready) return false;
            if (!all && ready) return true;
        }
        return bool(all);
    };
    std::unique_lock lock(completion_mutex);
    if (ns == UINT64_MAX) completion.wait(lock, satisfied);
    else if (!completion.wait_for(lock, std::chrono::nanoseconds(std::min<std::uint64_t>(ns, INT64_MAX / 2)), satisfied))
        return VK_TIMEOUT;
    return device->lost->load() ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

VkResult idle(VkDevice device) {
    @autoreleasepool {
        if (device->lost->load()) return VK_ERROR_DEVICE_LOST;
        auto marker = [device->queue commandBuffer];
        if (!marker) return VK_ERROR_DEVICE_LOST;
        [marker commit];
        [marker waitUntilCompleted];
        return marker.status == MTLCommandBufferStatusError || device->lost->load() ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
    }
}

id<MTLCommandBuffer> new_commands(VkDevice device) {
    if (!device->validation) return [device->queue commandBuffer];
    auto desc = [MTLCommandBufferDescriptor new];
    desc.errorOptions = MTLCommandBufferErrorOptionEncoderExecutionStatus;
    return [device->queue commandBufferWithDescriptor:desc];
}

// Why the GPU stopped a command buffer. With validation on (new_commands) also which passes were under way.
void log_failure(id<MTLCommandBuffer> failed) {
    @autoreleasepool {
        NSError* error = failed.error;
        log::error("Metal: the GPU stopped a frame's commands: {}",
                   error ? error.localizedDescription.UTF8String : "no reason given");
        NSArray<id<MTLCommandBufferEncoderInfo>>* encoders = error.userInfo[MTLCommandBufferEncoderInfoErrorKey];
        for (id<MTLCommandBufferEncoderInfo> info in encoders) {
            const auto state = info.errorState;
            if (state == MTLCommandEncoderErrorStateCompleted) continue;
            log::error("Metal: pass \"{}\" {}", info.label ? info.label.UTF8String : "without a name",
                       state == MTLCommandEncoderErrorStateFaulted    ? "failed"
                       : state == MTLCommandEncoderErrorStateAffected ? "was stopped by another's failure"
                       : state == MTLCommandEncoderErrorStatePending  ? "had not begun"
                                                                      : "ended in an unknown state");
        }
    }
}

// Only the last buffer signals the fence. Every buffer can report an asynchronous failure.
VkResult submit(VkQueue queue, id<MTLCommandBuffer> commands, VkFence fence, bool time_frame = false) {
    if (!commands || queue->lost->load()) return VK_ERROR_DEVICE_LOST;
    auto lost = queue->lost;
    auto signal = fence ? fence->signal : nullptr;
    [commands addCompletedHandler:^(id<MTLCommandBuffer> completed) {
        const bool failed = completed.status == MTLCommandBufferStatusError;
        if (failed && !lost->load()) log_failure(completed); // the first tells: the rest follow from it
        if (failed || signal) {
            // Publish the elapsed time with the fence. Only the main thread
            // reads it after the wait and updates the performance window.
            if (time_frame && signal && !failed)
                signal->gpu_ms = frame_gpu_ms(completed.GPUStartTime, completed.GPUEndTime);
            {
                std::lock_guard lock(completion_mutex);
                if (failed) lost->store(true);
                if (signal) signal->ready.store(true);
            }
            completion.notify_all();
        }
    }];
    [commands commit];
    return VK_SUCCESS;
}

template<class Info, class Visit>
VkResult each_buffer(std::uint32_t count, const Info* infos, Visit visit) {
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& info = infos[i];
        std::uint32_t buffers;
        if constexpr (std::is_same_v<Info, VkSubmitInfo>) buffers = info.commandBufferCount;
        else buffers = info.commandBufferInfoCount;
        for (std::uint32_t j = 0; j < buffers; ++j) {
            VkCommandBuffer cmd;
            if constexpr (std::is_same_v<Info, VkSubmitInfo>) cmd = info.pCommandBuffers[j];
            else cmd = info.pCommandBufferInfos[j].commandBuffer;
            const auto result = visit(cmd);
            if (result != VK_SUCCESS) return result;
        }
    }
    return VK_SUCCESS;
}

template<class Info>
VkResult submit_all(VkQueue queue, std::uint32_t count, const Info* infos, VkFence fence) {
    // Check the entire submission before committing any of its commands.
    VkCommandBuffer last = nullptr;
    const auto valid = each_buffer(count, infos, [&](VkCommandBuffer cmd) {
        if (cmd->status != VK_SUCCESS) return cmd->status;
        if (!cmd->commands) return VK_ERROR_INITIALIZATION_FAILED;
        last = cmd;
        return VK_SUCCESS;
    });
    if (valid != VK_SUCCESS) return valid;
    @autoreleasepool {
        // VkContext::consume_acquires abandons the frame and submits only a fence.
        if (!last && fence) return submit(queue, [queue->queue commandBuffer], fence);
        return each_buffer(count, infos, [&](VkCommandBuffer cmd) {
            const auto result = submit(queue, cmd->commands, cmd == last ? fence : nullptr, cmd->time_frame);
            if (result == VK_SUCCESS) cmd->commands = nil;
            return result;
        });
    }
}

void install_queue() {
    vkQueueSubmit2 = submit_all<VkSubmitInfo2>;
    vkQueueSubmit = submit_all<VkSubmitInfo>;
    vkQueueWaitIdle = [](VkQueue queue) { return idle(queue); };
    vkDeviceWaitIdle = idle;
    vkCreateSemaphore = [](VkDevice, const VkSemaphoreCreateInfo*, const VkAllocationCallbacks*, VkSemaphore* out) {
        *out = new (std::nothrow) VkSemaphore_T;
        return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
    };
    vkDestroySemaphore = [](VkDevice, VkSemaphore semaphore, const VkAllocationCallbacks*) { delete semaphore; };
    vkCreateFence = [](VkDevice, const VkFenceCreateInfo* info, const VkAllocationCallbacks*, VkFence* out) {
        try {
            const bool ready = (info->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
            *out = new VkFence_T{std::make_shared<VkFence_T::Signal>(ready)};
            return VK_SUCCESS;
        } catch (const std::bad_alloc&) {
            *out = nullptr;
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    };
    vkDestroyFence = [](VkDevice, VkFence fence, const VkAllocationCallbacks*) { delete fence; };
    vkResetFences = [](VkDevice, std::uint32_t count, const VkFence* fences) {
        for (std::uint32_t i = 0; i < count; ++i) fences[i]->signal->ready.store(false);
        return VK_SUCCESS;
    };
    vkGetFenceStatus = [](VkDevice device, VkFence fence) {
        if (device->lost->load()) return VK_ERROR_DEVICE_LOST;
        return fence->signal->ready.load() ? VK_SUCCESS : VK_NOT_READY;
    };
    vkWaitForFences = wait_fences;
}

void install_pools() {
    vkCreateCommandPool = [](VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool* out) {
        *out = new (std::nothrow) VkCommandPool_T;
        return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
    };
    vkDestroyCommandPool = [](VkDevice, VkCommandPool pool, const VkAllocationCallbacks*) { delete pool; };
    vkAllocateCommandBuffers = [](VkDevice device, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* out) {
        if (info->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY) return VK_ERROR_FEATURE_NOT_PRESENT;
        auto& buffers = info->commandPool->buffers;
        const auto before = buffers.size();
        try {
            for (std::uint32_t i = 0; i < info->commandBufferCount; ++i) {
                auto cmd = std::make_unique<VkCommandBuffer_T>();
                cmd->device = device;
                out[i] = cmd.get();
                buffers.push_back(std::move(cmd));
            }
            return VK_SUCCESS;
        } catch (const std::bad_alloc&) {
            buffers.resize(before);
            std::fill_n(out, info->commandBufferCount, nullptr);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    };
    vkFreeCommandBuffers = [](VkDevice, VkCommandPool pool, std::uint32_t count, const VkCommandBuffer* buffers) {
        for (std::uint32_t i = 0; i < count; ++i) {
            if (!buffers[i]) continue;
            buffers[i]->finish();
            std::erase_if(pool->buffers, [&](const auto& cmd) { return cmd.get() == buffers[i]; });
        }
    };
    vkResetCommandPool = [](VkDevice, VkCommandPool pool, VkCommandPoolResetFlags) {
        for (auto& cmd : pool->buffers) cmd->reset();
        return VK_SUCCESS;
    };
    vkResetCommandBuffer = [](VkCommandBuffer cmd, VkCommandBufferResetFlags) {
        cmd->reset();
        return VK_SUCCESS;
    };
    vkBeginCommandBuffer = [](VkCommandBuffer cmd, const VkCommandBufferBeginInfo*) {
        if (cmd->device->lost->load()) return VK_ERROR_DEVICE_LOST;
        @autoreleasepool {
            cmd->commands = new_commands(cmd->device);
            cmd->bindings.graphics.commands = cmd->commands;
            cmd->bindings.graphics.residency_sets = 0;
            return cmd->commands ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
        }
    };
    vkEndCommandBuffer = [](VkCommandBuffer cmd) {
        cmd->finish();
        return cmd->status;
    };
}

void set_viewport(VkCommandBuffer cmd) {
    // Metal's native clip Y maps to the scene's negative-height viewport. For
    // positive heights (including ImGui and shadows) use the Y-flipped vertex function.
    const auto& v = cmd->viewport;
    if (!cmd->render || v.width == 0.0f || v.height == 0.0f) return;
    const bool flip = v.height > 0.0f;
    if (flip != cmd->flip) cmd->dirty = true;
    cmd->flip = flip;
    const MTLViewport viewport{v.x, flip ? v.y : v.y + v.height, v.width,
                               flip ? v.height : -v.height, v.minDepth, v.maxDepth};
    [cmd->render setViewport:viewport];
}

void set_scissor(VkCommandBuffer cmd) {
    if (!cmd->render && !cmd->pending_depth.texture) return;
    const auto& a = cmd->area;
    const auto& s = cmd->scissor;
    const auto x = std::max(a.offset.x, s.offset.x), y = std::max(a.offset.y, s.offset.y);
    const auto right = std::min(std::int64_t{a.offset.x} + a.extent.width, std::int64_t{s.offset.x} + s.extent.width);
    const auto bottom = std::min(std::int64_t{a.offset.y} + a.extent.height, std::int64_t{s.offset.y} + s.extent.height);
    cmd->clipped = right <= x || bottom <= y;
    if (!cmd->clipped && cmd->render) {
        const MTLScissorRect rect{static_cast<NSUInteger>(x), static_cast<NSUInteger>(y),
                                  static_cast<NSUInteger>(right - x), static_cast<NSUInteger>(bottom - y)};
        [cmd->render setScissorRect:rect];
    }
}

void attachment(VkCommandBuffer cmd, MTLRenderPassAttachmentDescriptor* dst, const VkRenderingAttachmentInfo& src,
                std::size_t late) {
    auto* view = src.imageView;
    dst.texture = view->texture;
    dst.slice = view->slice;
    dst.level = view->level;
    dst.loadAction = src.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD ? MTLLoadActionLoad
                   : src.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? MTLLoadActionClear : MTLLoadActionDontCare;
    const SampleStore store{src.storeOp == VK_ATTACHMENT_STORE_OP_STORE,
                            src.resolveMode != VK_RESOLVE_MODE_NONE && src.resolveImageView != VK_NULL_HANDLE};
    if (store.resolve) {
        auto* resolve = src.resolveImageView;
        dst.resolveTexture = resolve->texture;
        dst.resolveSlice = resolve->slice;
        dst.resolveLevel = resolve->level;
    }
    dst.storeAction = store_action(store);
    if (view->texture.sampleCount > 1 && late < cmd->late.size()) {
        cmd->late[late] = {true, store};
        dst.storeAction = MTLStoreActionUnknown;
    }
}

MTLClearColor clear_color(const VkClearColorValue& clear, MTLPixelFormat format) {
    if (format == MTLPixelFormatR32Uint) return MTLClearColorMake(clear.uint32[0], 0, 0, 0);
    const auto* rgba = clear.float32;
    return MTLClearColorMake(rgba[0], rgba[1], rgba[2], rgba[3]);
}

// Asks for the stages' times of the encoder about to open with `desc`.
void time_render(VkCommandBuffer cmd, MTLRenderPassDescriptor* desc, const char* name) {
    const auto first = cmd->time_frame ? cmd->clock.take(cmd->device, name, true) : PassClock::kUntimed;
    if (first == PassClock::kUntimed) return;
    auto at = desc.sampleBufferAttachments[0];
    at.sampleBuffer = cmd->clock.samples;
    at.startOfVertexSampleIndex = first;
    at.endOfVertexSampleIndex = first + 1;
    at.startOfFragmentSampleIndex = first + 2;
    at.endOfFragmentSampleIndex = first + 3;
}

void open_encoder(VkCommandBuffer cmd, MTLRenderPassDescriptor* desc) {
    const char* name = cmd->encoder_name();
    time_render(cmd, desc, name);
    cmd->render = [cmd->commands renderCommandEncoderWithDescriptor:desc];
    if (!cmd->render) {
        cmd->late = {};
        cmd->status = VK_ERROR_DEVICE_LOST;
        return;
    }
    if (cmd->time_frame || cmd->device->validation) cmd->render.label = [NSString stringWithUTF8String:name];
    cmd->sample_use = SampleUse::AsBegun; // end_samples is asked of an open encoder
    id<MTLTexture> target = desc.depthAttachment.texture ? desc.depthAttachment.texture : desc.colorAttachments[0].texture;
    cmd->samples = target ? target.sampleCount : 1;
    // A new Metal encoder has no inherited state. Vulkan's dynamic viewport
    // and scissor in particular survive the transition into the preview resolve.
    cmd->bindings.invalidate();
    cmd->dirty = true;
    set_viewport(cmd);
    set_scissor(cmd);
    for (NSUInteger i = 0; i < kVertexBuffers; ++i)
        if (cmd->vertices[i])
            [cmd->render setVertexBuffer:cmd->vertices[i] offset:cmd->vertex_offsets[i] atIndex:kVertexBase + i];
}

void open_depth_encoder(VkCommandBuffer cmd) {
    @autoreleasepool {
        auto desc = [MTLRenderPassDescriptor renderPassDescriptor];
        auto depth = desc.depthAttachment;
        depth.texture = cmd->pending_depth.texture;
        depth.level = cmd->pending_depth.level;
        depth.slice = cmd->pending_depth.slice;
        depth.loadAction = MTLLoadActionLoad;
        depth.storeAction = MTLStoreActionStore;
        if (cmd->pending_layers > 1) desc.renderTargetArrayLength = cmd->pending_layers;
        cmd->pending_depth = {};
        open_encoder(cmd, desc);
    }
}

void begin_rendering(VkCommandBuffer cmd, const VkRenderingInfo* info) {
    cmd->finish();
    cmd->area = info->renderArea;
    if (can_defer_depth(*info) && info->pDepthAttachment->imageView->texture) {
        // Keep the texture and subresource, never the caller's stack descriptors.
        // A fully clipped draw need not open the encoder either.
        cmd->pending_depth = *info->pDepthAttachment->imageView;
        cmd->pending_layers = info->layerCount;
        set_scissor(cmd);
        return;
    }
    @autoreleasepool {
        auto desc = [MTLRenderPassDescriptor renderPassDescriptor];
        if (info->layerCount > 1) desc.renderTargetArrayLength = info->layerCount;
        for (std::uint32_t i = 0; i < info->colorAttachmentCount; ++i) {
            const auto& src = info->pColorAttachments[i];
            if (!src.imageView) continue;
            auto dst = desc.colorAttachments[i];
            // Past the third colour (no pass has one) the store is as begun.
            attachment(cmd, dst, src, i < VkCommandBuffer_T::kLateDepth ? i : cmd->late.size());
            if (dst.loadAction == MTLLoadActionClear)
                dst.clearColor = clear_color(src.clearValue.color, dst.texture.pixelFormat);
        }
        if (const auto* src = info->pDepthAttachment; src && src->imageView) {
            auto dst = desc.depthAttachment;
            attachment(cmd, dst, *src, VkCommandBuffer_T::kLateDepth);
            if (dst.loadAction == MTLLoadActionClear) dst.clearDepth = src->clearValue.depthStencil.depth;
            if (src->resolveMode == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT)
                dst.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0;
        }
        open_encoder(cmd, desc);
    }
}

void install_graphics() {
    vkCmdBeginRendering = begin_rendering;
    vkCmdEndRendering = [](VkCommandBuffer cmd) { cmd->finish(); };
    vkCmdBeginRenderingKHR = vkCmdBeginRendering;
    vkCmdEndRenderingKHR = vkCmdEndRendering;
    vkCmdSetViewport = [](VkCommandBuffer cmd, std::uint32_t, std::uint32_t, const VkViewport* vp) {
        cmd->viewport = vp[0];
        set_viewport(cmd);
    };
    vkCmdSetScissor = [](VkCommandBuffer cmd, std::uint32_t, std::uint32_t, const VkRect2D* rect) {
        cmd->scissor = rect[0];
        set_scissor(cmd);
    };
    vkCmdSetDepthBias = [](VkCommandBuffer cmd, float bias, float clamp, float slope) {
        cmd->bias = bias;
        cmd->clamp = clamp;
        cmd->slope = slope;
        cmd->dirty = true;
    };
    vkCmdSetDepthCompareOp = [](VkCommandBuffer cmd, VkCompareOp op) {
        if (cmd->compare != op) cmd->dirty = true;
        cmd->compare = op;
    };
    vkCmdSetCullMode = [](VkCommandBuffer cmd, VkCullModeFlags mode) {
        const auto cull = mode == VK_CULL_MODE_BACK_BIT ? MTLCullModeBack
                        : mode == VK_CULL_MODE_FRONT_BIT ? MTLCullModeFront : MTLCullModeNone;
        if (cmd->cull != cull) cmd->raster_dirty = true;
        cmd->cull = cull;
    };
    vkCmdSetFrontFace = [](VkCommandBuffer cmd, VkFrontFace face) {
        const auto winding = face == VK_FRONT_FACE_CLOCKWISE ? MTLWindingClockwise : MTLWindingCounterClockwise;
        if (cmd->winding != winding) cmd->raster_dirty = true;
        cmd->winding = winding;
    };
    vkCmdBindVertexBuffers = [](VkCommandBuffer cmd, std::uint32_t first, std::uint32_t count, const VkBuffer* buffers,
                                const VkDeviceSize* offsets) {
        if (first > kVertexBuffers || count > kVertexBuffers - first) {
            cmd->status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto slot = first + i;
            cmd->vertices[slot] = buffers[i]->buffer;
            cmd->vertex_offsets[slot] = offsets[i];
            [cmd->render setVertexBuffer:cmd->vertices[slot] offset:offsets[i] atIndex:kVertexBase + slot];
        }
    };
    vkCmdBindIndexBuffer = [](VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, VkIndexType type) {
        cmd->indices = buffer->buffer;
        cmd->index_offset = offset;
        cmd->index_type = type == VK_INDEX_TYPE_UINT16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
    };
    vkCmdDraw = [](VkCommandBuffer cmd, std::uint32_t count, std::uint32_t instances, std::uint32_t start,
                    std::uint32_t base) {
        if (!count || !instances || !cmd->draw()) return;
        [cmd->render drawPrimitives:cmd->graphics->primitive vertexStart:start vertexCount:count
                      instanceCount:instances baseInstance:base];
    };
    vkCmdDrawIndexed = [](VkCommandBuffer cmd, std::uint32_t count, std::uint32_t instances, std::uint32_t first,
                           std::int32_t vertex, std::uint32_t base) {
        if (!count || !instances || !cmd->draw()) return;
        const NSUInteger stride = cmd->index_type == MTLIndexTypeUInt16 ? 2 : 4;
        [cmd->render drawIndexedPrimitives:cmd->graphics->primitive indexCount:count indexType:cmd->index_type
                               indexBuffer:cmd->indices indexBufferOffset:cmd->index_offset + stride * first
                             instanceCount:instances baseVertex:vertex baseInstance:base];
    };
    vkCmdDrawIndexedIndirect = [](VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, std::uint32_t count,
                                   std::uint32_t stride) {
        // ZoneVisibility writes one five-word command per chunk with instanceCount zero for invisible chunks.
        static_assert(sizeof(VkDrawIndexedIndirectCommand) == sizeof(MTLDrawIndexedPrimitivesIndirectArguments));
        static_assert(sizeof(VkDrawIndexedIndirectCommand) == kZoneIcbStride);
        if (!count || !cmd->draw()) return;
        if (cmd->zone_icb && cmd->zone_icb->execute(cmd, buffer, offset, count, stride)) return;
        for (std::uint32_t i = 0; i < count; ++i, offset += stride)
            [cmd->render drawIndexedPrimitives:cmd->graphics->primitive indexType:cmd->index_type
                                    indexBuffer:cmd->indices indexBufferOffset:cmd->index_offset
                                 indirectBuffer:buffer->buffer indirectBufferOffset:offset];
    };
}

void install_bindings() {
    vkCmdBindDescriptorSets = [](VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout,
                                  std::uint32_t first, std::uint32_t count, const VkDescriptorSet* sets,
                                  std::uint32_t offset_count, const std::uint32_t* offsets) {
        cmd->bindings.bind(point, layout, first, count, sets, offset_count, offsets);
    };
    vkCmdPushConstants = [](VkCommandBuffer cmd, VkPipelineLayout layout, VkShaderStageFlags stages, std::uint32_t offset,
                             std::uint32_t size, const void* data) {
        cmd->bindings.push(layout, stages, offset, size, data);
    };
    vkCmdBindPipeline = [](VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipeline pipeline) {
        if (point == VK_PIPELINE_BIND_POINT_COMPUTE) cmd->kernel = pipeline;
        else {
            cmd->dirty |= cmd->graphics != pipeline;
            cmd->graphics = pipeline;
        }
    };
    vkCmdDispatch = [](VkCommandBuffer cmd, std::uint32_t x, std::uint32_t y, std::uint32_t z) {
        if (!x || !y || !z || cmd->status != VK_SUCCESS) return;
        // One encoder for all the dispatches in a row, each in the row of its own pass while they are timed.
        if (cmd->compute && cmd->time_frame && cmd->next_name() != cmd->compute_name) cmd->finish();
        if (!cmd->compute) {
            cmd->finish();
            @autoreleasepool {
                auto desc = [MTLComputePassDescriptor computePassDescriptor];
                const char* name = cmd->encoder_name();
                if (const auto at = cmd->time_frame ? cmd->clock.take(cmd->device, name, false) : PassClock::kUntimed;
                    at != PassClock::kUntimed) {
                    auto times = desc.sampleBufferAttachments[0];
                    times.sampleBuffer = cmd->clock.samples;
                    times.startOfEncoderSampleIndex = at;
                    times.endOfEncoderSampleIndex = at + 1;
                }
                cmd->compute = [cmd->commands computeCommandEncoderWithDescriptor:desc];
                cmd->compute_name = name;
                if (cmd->time_frame || cmd->device->validation) cmd->compute.label = [NSString stringWithUTF8String:name];
            }
            cmd->bindings.invalidate();
        }
        if (!cmd->compute || !cmd->kernel || !cmd->kernel->compute) {
            cmd->status = VK_ERROR_DEVICE_LOST;
            return;
        }
        [cmd->compute setComputePipelineState:cmd->kernel->compute];
        cmd->bindings.apply(cmd->compute, cmd->kernel);
        [cmd->compute dispatchThreadgroups:MTLSizeMake(x, y, z) threadsPerThreadgroup:cmd->kernel->group];
        if (cmd->kernel->zone_selection && y == 1 && z == 1) {
            const auto& push = cmd->bindings.kernel;
            if (const auto count = zone_icb_chunks({push.bytes.data(), push.length}, x)) {
                if (!cmd->zone_icb) cmd->zone_icb.reset(new (std::nothrow) ZoneIcb);
                if (cmd->zone_icb) cmd->zone_icb->encode(cmd, count);
            }
        }
    };
}

MTLOrigin origin(VkOffset3D offset) {
    return MTLOriginMake(static_cast<NSUInteger>(offset.x), static_cast<NSUInteger>(offset.y),
                         static_cast<NSUInteger>(offset.z));
}

MTLSize size(VkExtent3D extent) { return MTLSizeMake(extent.width, extent.height, extent.depth); }

void transfer_pixels(VkCommandBuffer cmd, VkBuffer buffer, VkImage image, std::uint32_t count,
                     const VkBufferImageCopy* copies, bool upload) {
    cmd->transfer();
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& c = copies[i];
        const auto& sub = c.imageSubresource;
        const auto stride = row_bytes(image->format, c.bufferRowLength ? c.bufferRowLength : c.imageExtent.width);
        const auto height = c.bufferImageHeight ? c.bufferImageHeight : c.imageExtent.height;
        const auto layer_bytes = stride * rows(image->format, height);
        const auto pitch = image->texture.textureType == MTLTextureType3D ? layer_bytes : 0;
        for (std::uint32_t n = 0; n < sub.layerCount; ++n) {
            const auto offset = c.bufferOffset + n * layer_bytes;
            const auto slice = sub.baseArrayLayer + n;
            if (upload) {
                [cmd->blit copyFromBuffer:buffer->buffer sourceOffset:offset sourceBytesPerRow:stride
                    sourceBytesPerImage:pitch sourceSize:size(c.imageExtent) toTexture:image->texture
                       destinationSlice:slice destinationLevel:sub.mipLevel destinationOrigin:origin(c.imageOffset)];
            } else {
                [cmd->blit copyFromTexture:image->texture sourceSlice:slice sourceLevel:sub.mipLevel
                            sourceOrigin:origin(c.imageOffset) sourceSize:size(c.imageExtent) toBuffer:buffer->buffer
                       destinationOffset:offset destinationBytesPerRow:stride destinationBytesPerImage:pitch];
            }
        }
    }
}

void clear_images(VkCommandBuffer cmd, VkImage image, std::uint32_t count, const VkImageSubresourceRange* ranges,
                  const VkClearColorValue* color, const VkClearDepthStencilValue* depth) {
    cmd->finish();
    auto texture = image->texture;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& range = ranges[i];
        const auto layers = range.layerCount == VK_REMAINING_ARRAY_LAYERS
                          ? texture.arrayLength - range.baseArrayLayer : range.layerCount;
        const auto levels = range.levelCount == VK_REMAINING_MIP_LEVELS
                          ? texture.mipmapLevelCount - range.baseMipLevel : range.levelCount;
        for (NSUInteger n = 0; n < layers; ++n) {
            for (NSUInteger mip = 0; mip < levels; ++mip) {
                @autoreleasepool {
                    auto pass = [MTLRenderPassDescriptor renderPassDescriptor];
                    MTLRenderPassAttachmentDescriptor* dst;
                    if (color) {
                        pass.colorAttachments[0].clearColor = clear_color(*color, texture.pixelFormat);
                        dst = pass.colorAttachments[0];
                    } else {
                        pass.depthAttachment.clearDepth = depth->depth;
                        dst = pass.depthAttachment;
                    }
                    dst.texture = texture;
                    dst.level = range.baseMipLevel + mip;
                    dst.slice = range.baseArrayLayer + n;
                    dst.loadAction = MTLLoadActionClear;
                    dst.storeAction = MTLStoreActionStore;
                    time_render(cmd, pass, cmd->encoder_name());
                    auto encoder = [cmd->commands renderCommandEncoderWithDescriptor:pass];
                    if (!encoder) cmd->status = VK_ERROR_DEVICE_LOST;
                    [encoder endEncoding];
                }
            }
        }
    }
}

void install_transfers() {
    vkCmdCopyBuffer = [](VkCommandBuffer cmd, VkBuffer src, VkBuffer dst, std::uint32_t count, const VkBufferCopy* copies) {
        cmd->transfer();
        for (std::uint32_t i = 0; i < count; ++i)
            [cmd->blit copyFromBuffer:src->buffer sourceOffset:copies[i].srcOffset toBuffer:dst->buffer
                  destinationOffset:copies[i].dstOffset size:copies[i].size];
    };
    vkCmdUpdateBuffer = [](VkCommandBuffer cmd, VkBuffer dst, VkDeviceSize offset, VkDeviceSize bytes, const void* data) {
        // The temporal uniform can still be read by a preceding pass. Stage the update in queue order.
        cmd->update(dst, offset, bytes, data, 0);
    };
    vkCmdFillBuffer = [](VkCommandBuffer cmd, VkBuffer dst, VkDeviceSize offset, VkDeviceSize bytes, std::uint32_t word) {
        if (bytes == VK_WHOLE_SIZE) bytes = dst->buffer.length - offset;
        const auto byte = static_cast<std::uint8_t>(word);
        if (word == std::uint32_t{byte} * 0x01010101u) {
            cmd->transfer();
            [cmd->blit fillBuffer:dst->buffer range:NSMakeRange(offset, bytes) value:byte];
            return;
        }
        // Metal fills in bytes, the cloud mask uses one 32-bit word per tile.
        cmd->update(dst, offset, bytes, nullptr, word);
    };
    vkCmdCopyBufferToImage = [](VkCommandBuffer cmd, VkBuffer src, VkImage dst, VkImageLayout, std::uint32_t count,
                                 const VkBufferImageCopy* copies) { transfer_pixels(cmd, src, dst, count, copies, true); };
    vkCmdCopyImageToBuffer = [](VkCommandBuffer cmd, VkImage src, VkImageLayout, VkBuffer dst, std::uint32_t count,
                                 const VkBufferImageCopy* copies) { transfer_pixels(cmd, dst, src, count, copies, false); };
    vkCmdCopyImage = [](VkCommandBuffer cmd, VkImage src, VkImageLayout, VkImage dst, VkImageLayout,
                         std::uint32_t count, const VkImageCopy* copies) {
        cmd->transfer();
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto& c = copies[i];
            for (std::uint32_t n = 0; n < c.srcSubresource.layerCount; ++n)
                [cmd->blit copyFromTexture:src->texture sourceSlice:c.srcSubresource.baseArrayLayer + n
                             sourceLevel:c.srcSubresource.mipLevel sourceOrigin:origin(c.srcOffset)
                              sourceSize:size(c.extent) toTexture:dst->texture
                        destinationSlice:c.dstSubresource.baseArrayLayer + n destinationLevel:c.dstSubresource.mipLevel
                       destinationOrigin:origin(c.dstOffset)];
        }
    };
    vkCmdBlitImage = [](VkCommandBuffer cmd, VkImage src, VkImageLayout, VkImage dst, VkImageLayout,
                         std::uint32_t count, const VkImageBlit* blits, VkFilter filter) {
        // UploadBatch emits the entire chain in order. Metal can generate all levels in one command,
        // including sRGB decode/filter/encode on a mutable colour texture.
        if (src != dst || count != 1 || filter != VK_FILTER_LINEAR ||
            blits->dstSubresource.mipLevel != blits->srcSubresource.mipLevel + 1) {
            cmd->status = VK_ERROR_FEATURE_NOT_PRESENT;
            return;
        }
        if (!blits->srcSubresource.mipLevel) {
            cmd->transfer();
            [cmd->blit generateMipmapsForTexture:src->texture];
        }
    };
    vkCmdClearColorImage = [](VkCommandBuffer cmd, VkImage image, VkImageLayout, const VkClearColorValue* color,
                               std::uint32_t count, const VkImageSubresourceRange* ranges) {
        clear_images(cmd, image, count, ranges, color, nullptr);
    };
    vkCmdClearDepthStencilImage = [](VkCommandBuffer cmd, VkImage image, VkImageLayout,
                                      const VkClearDepthStencilValue* depth, std::uint32_t count,
                                      const VkImageSubresourceRange* ranges) {
        clear_images(cmd, image, count, ranges, nullptr, depth);
    };
    // Resources use Metal's tracked hazards. Blits are ordered, and switching encoder type ends
    // the previous encoder. Dispatches stay in one encoder, which already runs them in turn: the barrier
    // makes what one writes visible to the next without an encoder's end and start between them.
    static constexpr auto barrier = [](VkCommandBuffer cmd) {
        if (cmd->compute) [cmd->compute memoryBarrierWithScope:MTLBarrierScopeTextures | MTLBarrierScopeBuffers];
    };
    vkCmdPipelineBarrier2 = [](VkCommandBuffer cmd, const VkDependencyInfo*) { barrier(cmd); };
    vkCmdPipelineBarrier = [](VkCommandBuffer cmd, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags,
                               std::uint32_t, const VkMemoryBarrier*, std::uint32_t, const VkBufferMemoryBarrier*,
                               std::uint32_t, const VkImageMemoryBarrier*) { barrier(cmd); };
}

// The scene's pass labels name the encoders, in the performance window's rows and in Xcode's captures.
void install_labels() {
    DebugUtilsApi api;
    api.begin_label = [](VkCommandBuffer cmd, const VkDebugUtilsLabelEXT* label) {
        // Passes and one scope inside them: deeper labels are counted, not kept.
        if (cmd->label_count < cmd->labels.size()) cmd->labels[cmd->label_count] = label->pLabelName;
        ++cmd->label_count;
    };
    api.end_label = [](VkCommandBuffer cmd) {
        if (cmd->label_count) --cmd->label_count;
    };
    api.set_name = [](VkDevice, const VkDebugUtilsObjectNameInfoEXT*) { return VK_SUCCESS; };
    set_debug_utils(api);
}

} // namespace

void install_commands() {
    install_labels();
    install_queue();
    install_pools();
    install_graphics();
    install_bindings();
    install_transfers();
}

} // namespace hailstone::render::metal
