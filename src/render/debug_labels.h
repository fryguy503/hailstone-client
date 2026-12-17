#pragma once

// Names for GPU captures (docs/graphics.md "GPU captures"): VK_EXT_debug_utils labels round the frame's passes, named
// as the GPU timer's rows (render/gpu_timer.h), and names for the pipelines, shader modules, render targets and large
// buffers. RenderDoc and the Radeon GPU Profiler group and name the frame's work by them. The extension's functions
// are looked up once, when VkContext makes its instance with the extension; without it every call here does nothing.
// The labels are constant strings: a frame formats and allocates nothing for them.

#include <cstdint>

#include <volk.h>

namespace hailstone::render {

struct DebugUtilsApi {
    PFN_vkCmdBeginDebugUtilsLabelEXT begin_label = nullptr;
    PFN_vkCmdEndDebugUtilsLabelEXT end_label = nullptr;
    PFN_vkSetDebugUtilsObjectNameEXT set_name = nullptr;
    bool loaded() const { return begin_label && end_label && set_name; }
};

// The extension's functions from `get` for `instance`: all three, or none when any is missing.
DebugUtilsApi load_debug_utils(PFN_vkGetInstanceProcAddr get, VkInstance instance);

// The functions the calls below use: VkContext's, set once its instance is made (an empty api turns them off, as
// before the instance is destroyed). Set before any thread records, so the worker threads only read it.
void set_debug_utils(const DebugUtilsApi& api);
bool debug_utils_on();

// A label round the commands recorded between the two calls, in one command buffer (a secondary buffer's own).
void begin_debug_label(VkCommandBuffer cmd, const char* name);
void end_debug_label(VkCommandBuffer cmd);

// Names for the capture tools, given once when an object is made.
void name_pipeline(VkDevice device, VkPipeline pipeline, const char* name);
void name_shader_module(VkDevice device, VkShaderModule module, const char* name);
void name_image(VkDevice device, VkImage image, VkImageView view, const char* name);
void name_buffer(VkDevice device, VkBuffer buffer, const char* name);

// A nested label for a scope inside a pass (a sun cascade, a light's cube).
class DebugLabel {
public:
    DebugLabel(VkCommandBuffer cmd, const char* name) : cmd_(cmd) { begin_debug_label(cmd_, name); }
    ~DebugLabel() { end_debug_label(cmd_); }
    DebugLabel(const DebugLabel&) = delete;
    DebugLabel& operator=(const DebugLabel&) = delete;

private:
    VkCommandBuffer cmd_;
};

// The open pass label of the frame's command buffer (VkContext::gpu_pass to the gpu_mark of the same name): at most
// one at a time, so a pass whose mark is skipped is closed by the next pass or the frame's end.
class PassLabel {
public:
    // Opens `name` (static storage) on `cmd`, ending the one still open there first.
    void open(VkCommandBuffer cmd, const char* name);
    // Ends the label open on `cmd`, if any. False when one was open under another name than `mark` (a pass label
    // that does not match its timer row); true otherwise.
    bool close(VkCommandBuffer cmd, const char* mark);
    const char* name() const { return name_; }
    // Forgets the open label without ending it: its command buffer was reset or dropped, and a new recording into
    // the same handle must not end it.
    void reset() {
        cmd_ = VK_NULL_HANDLE;
        name_ = nullptr;
    }

private:
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    const char* name_ = nullptr;
};

// The label of a shadow map layer (render/shadows.h: the sun's cascades, the cover map, the water map).
const char* shadow_layer_label(std::uint32_t layer);

} // namespace hailstone::render
