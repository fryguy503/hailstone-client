// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#pragma once

#include "app/nameplate_manager_presentation.h"

namespace hailstone::app::nameplates::detail {

struct Bar {
    double value = 0;
    std::uint32_t color = 0xffffff;
    std::string_view text;
};

struct Badge {
    std::string_view icon;
    std::string text;
    std::uint32_t color = 0xffffff;
    std::optional<std::uint32_t> spell_icon;
    bool text_only = false;
};

struct PlateStyle {
    std::string name, secondary_caption, level, subtitle, name_suffix, head_detail, cast_timer;
    std::string health_label, resource_label, cast_label;
    std::string_view name_prefix;
    std::uint32_t name_color = 0xffffff, level_color = 0xffffff, text_color = 0xffffff;
    std::uint32_t border = 0, background = 0;
    float width = 142, height = 12, mana_height = 4, cast_height = 9, cast_gap = 2, cast_width = 0;
    float font_scale = 1, scale = 1, alpha = 1, offset_y = 0, border_width = 1, rounding = 2, badge_scale = 1;
    float stack_gap = 4, max_stack = 96;
    std::string_view layout, frame_style, texture, target_style, name_position, level_position, badge_position;
    std::string_view text_align, health_text_align, cast_text_align;
    bool show_name = true, full_names = false, show_marker = false, low_health = false;
    bool stack = false, through_walls = false, clickable = true;
    std::optional<Bar> health, resource, cast;
    std::array<Badge, 8> badges;
    std::size_t badge_count = 0;
    std::optional<Badge> name_fallback_badge;
};

std::optional<PlateModel> render(const PlateStyle&, const game::NameplateCanvasFrame&,
                                 const game::NameplateCanvasCandidate&, const game::NameplateCanvasRegistry&, FrameDrawing&);
void utf8_offsets(std::string_view, std::vector<std::size_t>&);
std::string clean_text(std::string_view, std::size_t);
PlateModel hidden_plate();

} // namespace hailstone::app::nameplates::detail
