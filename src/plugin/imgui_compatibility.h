#pragma once

#include <cstddef>
#include <cstdint>

namespace hailstone::plugin {

// Fields checked by HAILSTONE_PLUGIN_IMGUI. Early ABI 4 plugins omit the export and
// agreed to this specific 64-bit build. Keep the fallback fixed when updating ImGui.
struct ImGuiLayout {
    std::uint32_t version;
    std::size_t io, style, vertex, index, character;

    constexpr bool accepts_legacy_plugin(std::uint32_t abi) const {
        return abi == 4 && sizeof(void*) == 8 && version == 19300 && io == 3016 && style == 1328 &&
               vertex == 20 && index == 2 && character == 2;
    }
};

} // namespace hailstone::plugin
