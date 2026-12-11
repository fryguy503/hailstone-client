// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#pragma once

#include <functional>

#include "app/nameplate_manager_detail.h"
#include "app/nameplate_manager_stacking.h"

namespace hailstone::app::nameplates {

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
    void reset();

private:
    std::optional<std::vector<game::NameplateCanvasModel>> build(
        game::NameplateCanvasRegistry&, const game::NameplateCanvasFrame&, const Settings&, bool combat,
        const ObservePlate&, std::optional<std::uint32_t> font_revision, bool full_names);
    PresentationEngine presentation_;
    FrameDrawing drawing_;
    detail::PlateStyle style_;
    StackWorkspace stack_;
    std::vector<std::optional<PlateModel>> plates_;
    std::vector<StackPlate> layout_;
    std::vector<std::size_t> order_;
};

} // namespace hailstone::app::nameplates
