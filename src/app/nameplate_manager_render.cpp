// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#include "app/nameplate_manager_render.h"

#include <algorithm>
#include <chrono>
#include <numeric>
#include <span>
#include <tuple>
#include <utility>

#include "app/nameplate_manager_settings.h"

namespace hailstone::app::nameplates {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto kGeometryBudget = 12ms;
constexpr auto kStackingBudget = 18ms;

} // namespace

std::optional<std::vector<game::NameplateCanvasModel>> Renderer::draw(
    game::NameplateCanvasRegistry& registry, const game::NameplateCanvasFrame& frame, const Settings& settings,
    bool combat, const ObservePlate& observe, bool full_names)
{
    return build(registry, frame, settings, combat, observe, std::nullopt, full_names);
}

std::optional<std::vector<game::NameplateCanvasModel>> Renderer::draw_frame(
    game::NameplateCanvasRegistry& registry, const game::NameplateCanvasFrame& frame, const Settings& settings,
    bool combat, std::uint32_t font_revision, const ObservePlate& observe, bool full_names)
{
    return build(registry, frame, settings, combat, observe, font_revision, full_names);
}

std::optional<std::vector<game::NameplateCanvasModel>> Renderer::build(
    game::NameplateCanvasRegistry& registry, const game::NameplateCanvasFrame& frame, const Settings& settings,
    bool combat, const ObservePlate& observe, std::optional<std::uint32_t> font_revision, bool full_names)
{
    if (!settings.boolean("enabled") || frame.candidates.empty() ||
        frame.candidates.size() > game::kCanvasMaxCandidates) return std::nullopt;

    const auto started = Clock::now();
    const auto count = frame.candidates.size();
    const bool through_walls = settings.boolean("through_walls");
    const bool has_target = std::any_of(frame.candidates.begin(), frame.candidates.end(),
                                       [](const auto& candidate) { return candidate.context.target; });
    drawing_.begin(font_revision);
    presentation_.begin_frame(frame.now_ms);
    plates_.assign(count, std::nullopt);
    layout_.assign(count, {});
    order_.resize(count);
    std::iota(order_.begin(), order_.end(), std::size_t{0});
    const auto priority = [&](std::size_t i) {
        const auto& candidate = frame.candidates[i];
        return std::tuple(!candidate.context.target, candidate.depth, candidate.spawn.id);
    };
    // Prioritize the selected plate, then the nearest plates, when the drawing budget is exhausted.
    if (!std::is_sorted(order_.begin(), order_.end(), [&](auto a, auto b) { return priority(a) < priority(b); }))
        std::sort(order_.begin(), order_.end(), [&](auto a, auto b) { return priority(a) < priority(b); });

    auto commands_left = game::kCanvasMaxFrameCommands;
    auto vertices_left = game::kCanvasMaxFrameVertices;
    for (const auto index : order_) {
        const auto& actor = frame.candidates[index];
        auto& item = layout_[index];
        if (frame.already_claimed.test(index)) {
            item.hide = true;
            continue;
        }
        item.x = actor.x;
        item.y = actor.y;
        item.depth = actor.depth;
        item.id = actor.spawn.id;
        item.target = actor.context.target;
        const bool exhausted = !item.target &&
            (Clock::now() - started >= kGeometryBudget || !commands_left || !vertices_left);
        auto& plate = plates_[index];
        if (exhausted || !presentation_.visible(actor, settings, combat)) {
            item.hide = true;
            plate.emplace().hide = true;
            continue;
        }

        auto observation = observe ? observe(actor) : PlateObservations{};
        observation.combat = combat;
        observation.has_target = observation.has_target || has_target;
        plate = presentation_.prepare_visible(frame, actor, settings, observation, registry, drawing_, style_, full_names);
        if (!plate || plate->hide) {
            item.hide = true;
            continue;
        }
        if (plate->command_count > commands_left || plate->vertex_cost > vertices_left) {
            item.hide = true;
            drawing_.discard(*plate);
            continue;
        }
        commands_left -= plate->command_count;
        vertices_left -= plate->vertex_cost;
        const auto& b = plate->bounds;
        item.bounds = {b.x, b.y, b.w, b.h};
        item.stack = plate->stack;
        item.gap = plate->stack_gap;
        item.max_offset = plate->max_stack;
    }

    const auto& view = frame.viewport;
    stack_.place(layout_, {view.x, view.y, view.w, view.h}, [&] { return Clock::now() - started >= kStackingBudget; });

    const std::span<const game::CanvasCommand> commands = drawing_.commands();
    std::vector<game::NameplateCanvasModel> result;
    result.reserve(count);
    for (const auto index : order_) {
        const auto& item = layout_[index];
        const auto& plate = plates_[index];
        if (!plate) continue;
        game::NameplateCanvasModel model;
        model.token = frame.candidates[index].token;
        model.hide = item.hidden || item.hide || plate->hide;
        if (!model.hide) {
            const auto plate_commands = commands.subspan(plate->first_command, plate->command_count);
            if (font_revision) model.frame_commands = plate_commands;
            else model.commands.assign(plate_commands.begin(), plate_commands.end());
            model.bounds = plate->bounds;
            model.offset_y = static_cast<float>(item.offset_y);
            model.clickable = plate->clickable;
            model.through_walls = through_walls || plate->through_walls;
        }
        // Check each model here so one extreme layout can fall back to a stock caption on its own.
        if (game::valid_canvas_model(model)) result.push_back(std::move(model));
    }
    return result;
}

void Renderer::reset()
{
    presentation_.reset();
}

} // namespace hailstone::app::nameplates
