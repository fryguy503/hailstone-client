#include "render/debug_labels.h"

#include <array>
#include <cstring>

#include "render/shadows.h"

namespace hailstone::render {

namespace {

DebugUtilsApi g_api; // set_debug_utils's; empty until an instance has the extension

void set_name(VkDevice device, VkObjectType type, std::uint64_t handle, const char* name) {
    if (!g_api.set_name || !device || !handle || !name) return;
    VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    info.objectType = type;
    info.objectHandle = handle;
    info.pObjectName = name;
    // A name is only for the tools: one the driver refuses changes nothing else.
    static_cast<void>(g_api.set_name(device, &info));
}

template <typename Handle>
std::uint64_t handle_bits(Handle handle) {
    return reinterpret_cast<std::uint64_t>(handle);
}

constexpr std::array<const char*, kShadowLayers> kShadowLayerLabels{
    "sun cascade 0", "sun cascade 1", "sun cascade 2", "sun cascade 3", "cover map", "water map", "under the characters",
};
static_assert(kShadowCascades == 4 && kCoverLayer == 4 && kWaterLayer == 5 && kUnderLayer == 6,
              "kShadowLayerLabels names each layer");

} // namespace

DebugUtilsApi load_debug_utils(PFN_vkGetInstanceProcAddr get, VkInstance instance) {
    if (!get || !instance) return {};
    DebugUtilsApi api;
    api.begin_label =
        reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(get(instance, "vkCmdBeginDebugUtilsLabelEXT"));
    api.end_label = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(get(instance, "vkCmdEndDebugUtilsLabelEXT"));
    api.set_name = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(get(instance, "vkSetDebugUtilsObjectNameEXT"));
    return api.loaded() ? api : DebugUtilsApi{};
}

void set_debug_utils(const DebugUtilsApi& api) {
    g_api = api.loaded() ? api : DebugUtilsApi{};
}

bool debug_utils_on() {
    return g_api.loaded();
}

void begin_debug_label(VkCommandBuffer cmd, const char* name) {
    if (!g_api.begin_label || !cmd || !name) return;
    VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
    label.pLabelName = name;
    g_api.begin_label(cmd, &label);
}

void end_debug_label(VkCommandBuffer cmd) {
    if (!g_api.end_label || !cmd) return;
    g_api.end_label(cmd);
}

void name_pipeline(VkDevice device, VkPipeline pipeline, const char* name) {
    set_name(device, VK_OBJECT_TYPE_PIPELINE, handle_bits(pipeline), name);
}

void name_shader_module(VkDevice device, VkShaderModule module, const char* name) {
    set_name(device, VK_OBJECT_TYPE_SHADER_MODULE, handle_bits(module), name);
}

void name_image(VkDevice device, VkImage image, VkImageView view, const char* name) {
    set_name(device, VK_OBJECT_TYPE_IMAGE, handle_bits(image), name);
    set_name(device, VK_OBJECT_TYPE_IMAGE_VIEW, handle_bits(view), name);
}

void name_buffer(VkDevice device, VkBuffer buffer, const char* name) {
    set_name(device, VK_OBJECT_TYPE_BUFFER, handle_bits(buffer), name);
}

void PassLabel::open(VkCommandBuffer cmd, const char* name) {
    // A label left open in another buffer (a frame abandoned while recording) went with that buffer.
    if (name_ && cmd_ == cmd) end_debug_label(cmd_);
    cmd_ = cmd;
    name_ = name;
    begin_debug_label(cmd_, name_);
}

bool PassLabel::close(VkCommandBuffer cmd, const char* mark) {
    if (!name_ || cmd_ != cmd) {
        name_ = nullptr;
        return true;
    }
    end_debug_label(cmd_);
    const bool matched = mark && std::strcmp(name_, mark) == 0;
    name_ = nullptr;
    return matched;
}

const char* shadow_layer_label(std::uint32_t layer) {
    return layer < kShadowLayerLabels.size() ? kShadowLayerLabels[layer] : "shadow layer";
}

} // namespace hailstone::render
