// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "game/nameplate_canvas.h"

namespace hailstone::app::nameplates {

class Settings;
namespace detail { struct PlateStyle; }

struct PlateBadge {
    std::string_view icon;
    std::string_view label;
    std::uint32_t color = 0xffffff;
    std::optional<std::uint32_t> spell_icon;
    bool text_only = false;
    std::optional<std::uint64_t> seconds_left;
};

// Optional values from the local game model, never inferred for other actors.
struct PlateObservations {
    bool combat = false, has_target = false, target_through_walls = false;
    std::uint32_t server_status = 0;
    std::optional<double> current_hp, max_hp;
    std::optional<std::uint32_t> con_color;
    std::array<PlateBadge, 5> auras{};
    std::size_t aura_count = 0;
    std::string_view con_label;
};

struct PlateModel {
    game::CanvasBounds bounds{};
    std::size_t first_command = 0, command_count = 0, vertex_cost = 0;
    bool hide = false, stack = true, clickable = false, through_walls = false;
    float stack_gap = 4, max_stack = 96;
};

struct FrameDrawing {
    std::vector<std::size_t> clipping_offsets;
    std::string fitted, candidate, plate_name, spawn_name, subtitle;

    struct Measurement {
        std::string text;
        game::CanvasTextMetrics bounds{};
        float size = 0;
        int font = 0;
        std::uint64_t generation = 0;
    };
    // Stable native font revisions permit reuse across draws. Other callers only cache within one draw.
    std::array<Measurement, 512> measurements{};
    std::uint64_t generation = 0;

    void begin(std::optional<std::uint32_t> font_revision);
    std::size_t append(game::CanvasCommand, std::string_view text);
    std::span<game::CanvasCommand> commands() { return std::span(command_buffer_).first(command_count_); }
    void discard(const PlateModel&);

private:
    std::vector<game::CanvasCommand> command_buffer_;
    std::size_t command_count_ = 0;
    std::optional<std::uint32_t> font_revision_;
};

class PresentationEngine {
public:
    void begin_frame(double now);
    bool visible(const game::NameplateCanvasCandidate&, const Settings&, bool combat) const;
    // An absent result leaves the ordinary caption eligible to draw.
    std::optional<PlateModel> prepare_visible(const game::NameplateCanvasFrame&, const game::NameplateCanvasCandidate&,
                                             const Settings&, const PlateObservations&,
                                             const game::NameplateCanvasRegistry&, FrameDrawing&, detail::PlateStyle&,
                                             bool full_names);
    void reset();

private:
    struct Reading { std::optional<double> value; double at = 0; };
    struct ActorState {
        std::uint64_t incarnation = 0;
        double seen = 0;
        std::array<Reading, 3> bars;
    };
    std::unordered_map<std::uint32_t, ActorState> actors_;
    double last_prune_ = 0;

    double smooth(const game::NameplateCanvasCandidate&, std::size_t channel, double value, double now, double tau);
};

} // namespace hailstone::app::nameplates
