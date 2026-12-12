#pragma once

#include "render/vk_util.h"

namespace hailstone::render {

// A second module or a pipeline can fail while earlier shader modules are still alive.
class PipelineShader {
public:
    PipelineShader(VkDevice device, const std::filesystem::path& path)
        : device_(device), module_(create_shader_module(device, path)) {}
    PipelineShader(const PipelineShader&) = delete;
    PipelineShader& operator=(const PipelineShader&) = delete;
    ~PipelineShader() { vkDestroyShaderModule(device_, module_, nullptr); }
    operator VkShaderModule() const { return module_; }

private:
    VkDevice device_;
    VkShaderModule module_;
};

// Creation errors can leave arbitrary output values. A partially constructed renderer only owns successful handles.
template <typename Handle>
void check_created(VkResult result, Handle& handle, const char* what) {
    if (result != VK_SUCCESS) handle = VK_NULL_HANDLE;
    vk_check(result, what);
}

} // namespace hailstone::render
