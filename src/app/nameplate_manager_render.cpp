// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#include "app/nameplate_manager_render.h"

#include <algorithm>
#include <chrono>
#include <numeric>
#include <span>
#include <tuple>
#include <utility>

#include "app/nameplate_layer.h"
#include "app/nameplate_manager_settings.h"
#include "game/nameplate_overlap.h"

namespace hailstone::app::nameplates {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto kGeometryBudget = 12ms;
constexpr auto kStackingBudget = 18ms;
constexpr double kFadeRetentionMs = 60000;

} // namespace

FadeSettings::FadeSettings(const Settings& s, bool combat, bool target, bool pet)
    : hover(s.boolean("fade_hover")), change(s.boolean("fade_change")),
      held((combat && s.boolean("fade_combat")) || (target && s.boolean("fade_target")) ||
           (pet && s.boolean("fade_pet"))),
      opacity(static_cast<float>(s.number("fade_opacity") / 100)),
      delay(s.number("fade_delay")), duration(s.number("fade_duration")) {}

float IdleFade::step(const FadeSettings& s, double now, bool over, const FadeContent& next)
{
    const bool active = s.held || (s.hover && over);
    const bool reveal = !started || (s.change && next != content) || active || held;
    content = next;
    held = active;
    started = true;
    const float progress = s.duration > 0 ? static_cast<float>(std::clamp((now - since) / s.duration, 0.0, 1.0)) : 1;
    const float alpha = from + (to - from) * progress;
    const float goal = reveal || now < until ? 1.0f : s.opacity;
    if (goal != to) {
        from = alpha;
        to = goal;
        since = now;
    }
    if (reveal) until = std::max(now, from != to ? since + s.duration : now) + s.delay;
    return s.duration > 0 ? alpha : to;
}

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
    if (!settings.boolean("enabled") || frame.candidates.size() > game::kCanvasMaxCandidates || frame.candidates.empty())
        return std::nullopt;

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

    const auto commands = drawing_.commands();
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

void Renderer::begin_fades(double now_ms, const FadeInput& input, bool combat)
{
    fade_settings_.reset();
    if (!input.settings || now_ms < fade_time_ms_) {
        if (!fades_.empty()) fades_.clear();
        last_prune_ms_ = 0;
    }
    if (!input.settings) return;
    // Keep briefly off-screen names, including standard names beyond the custom canvas budget.
    if (now_ms - last_prune_ms_ >= 2000) {
        const bool crowded = fades_.size() > 2 * game::kCanvasMaxCandidates;
        std::erase_if(fades_, [&](const auto& entry) {
            return now_ms - entry.second.seen_ms > kFadeRetentionMs || (crowded && entry.second.seen_ms < fade_time_ms_);
        });
        last_prune_ms_ = now_ms;
    }
    fade_time_ms_ = now_ms;
    mouse_x_ = input.mouse_x;
    mouse_y_ = input.mouse_y;
    fade_settings_.emplace(*input.settings, combat || input.auto_attack, input.target, input.pet);
}

bool Renderer::faded_out(std::uint32_t id, std::uint64_t incarnation) const
{
    const auto it = fades_.find(id);
    // (0.05: the client's test for a plate the mouse can still pick)
    return it != fades_.end() && it->second.incarnation == incarnation && it->second.seen_ms == fade_time_ms_ &&
           it->second.alpha <= 0.05f;
}

void Renderer::apply_fade(NameplateText& plate, const game::PlateBox& box, std::uint32_t id,
                          std::uint64_t incarnation, const game::NameplateCanvasCandidate* managed)
{
    if (!fade_settings_ || (plate.canvas && !managed)) return; // Add-on replacements control their own opacity.
    auto& state = fades_[id];
    if (state.incarnation != incarnation || fade_time_ms_ - state.seen_ms > kFadeRetentionMs) {
        state.fade = {};
        state.incarnation = incarnation;
    }
    state.seen_ms = fade_time_ms_;
    FadeContent content;
    if (managed) {
        const auto& ctx = managed->context;
        content = {ctx.hp_percent, ctx.mana_percent, ctx.endurance_percent, ctx.casting ? ctx.casting->spell_id : 0,
                   ctx.group_mark, ctx.raid_mark, ctx.target, managed->spawn.corpse};
    } else if (fade_settings_->change) {
        // Standard captions already include visible leadership marks and health. Avoid building a
        // canvas candidate or retaining copies of the name and the optional guild or owner line.
        const std::hash<std::string_view> hash;
        content.caption = hash(plate.name);
        if (!plate.lines.empty()) content.secondary = hash(plate.lines.front());
        content.tint = plate.color;
        content.target = plate.target;
    }
    const bool over = mouse_x_ >= box.x0 && mouse_x_ < box.x1 && mouse_y_ >= box.y0 && mouse_y_ < box.y1;
    state.alpha = state.fade.step(*fade_settings_, fade_time_ms_, over, content);
    plate.alpha *= state.alpha;
}

void Renderer::reset()
{
    presentation_.reset();
    fades_.clear();
    fade_settings_.reset();
    fade_time_ms_ = last_prune_ms_ = 0;
}

} // namespace hailstone::app::nameplates
