// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#pragma once

#include <functional>
#include <unordered_map>

#include "app/nameplate_manager_detail.h"
#include "app/nameplate_manager_stacking.h"

namespace hailstone::app { struct NameplateText; }
namespace hailstone::game { struct PlateBox; }

namespace hailstone::app::nameplates {

struct FadeInput {
    const Settings* settings = nullptr;
    float mouse_x = -1, mouse_y = -1;
    bool auto_attack = false, target = false, pet = false;
};

struct FadeSettings {
    bool hover, change, held;
    float opacity;
    double delay, duration;
    FadeSettings(const Settings&, bool combat, bool target, bool pet);
};

// Track the underlying readings, before smoothing, positioning, countdowns and other animation.
struct FadeContent {
    std::optional<double> hp, mana, endurance;
    std::uint32_t cast = 0, group_mark = 0, raid_mark = 0;
    bool target = false, corpse = false;
    std::size_t caption = 0, secondary = 0;
    std::uint32_t tint = 0;
    bool operator==(const FadeContent&) const = default;
};

struct IdleFade {
    float step(const FadeSettings&, double now_ms, bool over, const FadeContent&);
    FadeContent content;
    double since = 0, until = 0;
    float from = 1, to = 1;
    bool started = false, held = false;
};

class Renderer {
public:
    using ObservePlate = std::function<PlateObservations(const game::NameplateCanvasCandidate&)>;

    std::optional<std::vector<game::NameplateCanvasModel>> draw(
        game::NameplateCanvasRegistry&, const game::NameplateCanvasFrame&, const Settings&, bool combat,
        const ObservePlate& observe = {}, bool full_names = false);
    // Consume the returned commands before the next draw on this renderer. Previews use the owning draw above.
    std::optional<std::vector<game::NameplateCanvasModel>> draw_frame(
        game::NameplateCanvasRegistry&, const game::NameplateCanvasFrame&, const Settings&, bool combat,
        std::uint32_t font_revision, const ObservePlate& observe = {}, bool full_names = false);
    // After layout, both standard and custom captions have final bounds and an overlap opacity.
    void begin_fades(double now_ms, const FadeInput&, bool combat);
    // Whether the last frame's idle fade left this plate out of sight: it then fades no name behind it.
    bool faded_out(std::uint32_t id, std::uint64_t incarnation) const;
    void apply_fade(NameplateText&, const game::PlateBox&, std::uint32_t id, std::uint64_t incarnation,
                    const game::NameplateCanvasCandidate* managed = nullptr);
    void reset();

private:
    std::optional<std::vector<game::NameplateCanvasModel>> build(
        game::NameplateCanvasRegistry&, const game::NameplateCanvasFrame&, const Settings&, bool combat,
        const ObservePlate&, std::optional<std::uint32_t> font_revision, bool full_names);
    struct PlateFade {
        IdleFade fade;
        float alpha = 1;
        std::uint64_t incarnation = 0;
        double seen_ms = 0;
    };
    std::unordered_map<std::uint32_t, PlateFade> fades_;
    std::optional<FadeSettings> fade_settings_;
    double fade_time_ms_ = 0, last_prune_ms_ = 0;
    float mouse_x_ = -1, mouse_y_ = -1;
    PresentationEngine presentation_;
    FrameDrawing drawing_;
    detail::PlateStyle style_;
    StackWorkspace stack_;
    std::vector<std::optional<PlateModel>> plates_;
    std::vector<StackPlate> layout_;
    std::vector<std::size_t> order_;
};

} // namespace hailstone::app::nameplates
