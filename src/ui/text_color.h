#pragma once

#include <cstdint>
#include <optional>

#include <imgui.h>

namespace hailstone::ui {

inline ImVec4 rgb_color(std::uint32_t rgb) {
    return {static_cast<float>((rgb >> 16) & 0xff) / 255.0f, static_cast<float>((rgb >> 8) & 0xff) / 255.0f,
            static_cast<float>(rgb & 0xff) / 255.0f, 1.0f};
}

inline void text_with_rgb(const char* text, std::optional<std::uint32_t> rgb) {
    if (rgb) ImGui::PushStyleColor(ImGuiCol_Text, rgb_color(*rgb));
    ImGui::TextUnformatted(text);
    if (rgb) ImGui::PopStyleColor();
}

} // namespace hailstone::ui
