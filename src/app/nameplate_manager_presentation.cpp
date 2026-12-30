// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#include "app/nameplate_manager_detail.h"
#include "app/nameplate_manager_settings.h"
#include "game/server_ext.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace hailstone::app::nameplates {
namespace detail { void clean_text(std::string&, std::string_view, std::size_t); }
namespace {

constexpr std::array<std::string_view, 16> classes{
    "Warrior", "Cleric", "Paladin", "Ranger", "Shadow Knight", "Druid", "Monk", "Bard",
    "Rogue", "Shaman", "Necromancer", "Wizard", "Magician", "Enchanter", "Beastlord", "Berserker"
};
constexpr std::array<std::uint32_t, 16> class_colors{
    0xc79c6e, 0xffffff, 0xf58cba, 0xabd473, 0xc41f3b, 0xff7d0a, 0x00ff96, 0xe6cc80,
    0xfff569, 0x0070de, 0x9482c9, 0x69ccf0, 0x40c7eb, 0xa78be8, 0x7fbb88, 0xe89569
};

struct Category {
    std::string_view name, visibility_key, color_key;
};

Category category(const game::NameplateCanvasCandidate& actor)
{
    if (actor.context.self) return {"self", "show_self", "player_color"};
    if (actor.spawn.corpse) return {"corpse", "show_corpses", "corpse_color"};
    if (actor.spawn.mercenary) return {"mercenary", "show_mercenaries", "npc_color"};
    if (actor.spawn.owner) return {"pet", "show_pets", "pet_color"};
    if (actor.context.in_group) return {"group", "show_group", "group_color"};
    if (actor.spawn.npc) return {"npc", "show_npcs", "npc_color"};
    return {"player", "show_players", "player_color"};
}

std::optional<double> percent(double value)
{
    if (!std::isfinite(value)) return std::nullopt;
    return std::clamp(value, 0.0, 100.0);
}

std::optional<double> percent(std::optional<double> value)
{
    return value ? percent(*value) : std::nullopt;
}

void clean_name(std::string& name, std::string_view raw)
{
    detail::clean_text(name, raw, 128);
    name.erase(0, name.find_first_not_of('#'));
    const auto last = name.find_last_not_of("0123456789");
    name.resize(last == std::string::npos ? 0 : last + 1);
    std::replace(name.begin(), name.end(), '_', ' ');
}

void strip_stock_concealment(std::string& caption, const std::string& name)
{
    if (name.empty()) return;
    constexpr std::array brackets{std::pair{"([", "])"}, std::pair{"(", ")"}, std::pair{"[", "]"}};
    for (const auto& [open, close] : brackets) {
        const auto marked = open + name + close;
        const auto start = caption.find(marked);
        if (start == caption.npos) continue;
        const auto end = start + marked.size();
        if ((start == 0 || caption[start - 1] == ' ') && (end == caption.size() || caption[end] == ' ')) {
            caption.replace(start, marked.size(), name);
            return;
        }
    }
}

const Rule* match_rule(const Settings& settings, std::string_view kind, const std::string& name)
{
    if (settings.rules().empty()) return nullptr;
    // clean_name() already limits names to 128 bytes.
    std::array<char, 128> buffer;
    std::transform(name.begin(), name.end(), buffer.begin(), lowercase_ascii);
    const std::string_view folded(buffer.data(), name.size());
    for (const auto& rule : settings.rules()) {
        if (!rule.enabled) continue;
        if (rule.kind != "any" && rule.kind != kind &&
            !(rule.kind == "player" && (kind == "group" || kind == "self"))) continue;
        const bool match = rule.exact ? folded == rule.folded_name : folded.find(rule.folded_name) != folded.npos;
        if (match) return &rule;
    }
    return nullptr;
}

std::uint32_t blend(std::uint32_t a, std::uint32_t b, double amount)
{
    std::uint32_t rgb = 0;
    for (unsigned shift : {0u, 8u, 16u}) {
        const auto x = (a >> shift) & 255u;
        const auto y = (b >> shift) & 255u;
        const auto channel = static_cast<std::uint32_t>(std::floor(x * (1 - amount) + y * amount + 0.5));
        rgb |= channel << shift;
    }
    return rgb;
}

std::string decimal(double value, bool fractional = false)
{
    char buffer[96]{};
    const auto count = std::snprintf(buffer, sizeof(buffer), fractional ? "%.1f" : "%.0f", value);
    if (count < 0 || static_cast<std::size_t>(count) >= sizeof(buffer)) return {};
    return std::string(buffer, static_cast<std::size_t>(count));
}

void add_joined(std::string& result, std::string_view piece)
{
    if (piece.empty()) return;
    if (!result.empty()) result += " | ";
    result.append(piece);
}

void add_badge(detail::PlateStyle& plate, const PlateBadge& badge)
{
    if (plate.badge_count >= plate.badges.size()) return;
    auto label = detail::clean_text(badge.label, badge.seconds_left ? 20 : 48);
    if (badge.seconds_left) {
        if (!label.empty()) label += ' ';
        label += std::to_string(*badge.seconds_left) + "s";
    }
    plate.badges[plate.badge_count++] = {badge.icon, std::move(label), badge.color & 0xffffff,
                                        badge.spell_icon, badge.text_only};
}

} // namespace

namespace detail {

void utf8_offsets(std::string_view input, std::vector<std::size_t>& offsets)
{
    offsets.clear();
    for (std::size_t at = 0; at < input.size(); ++at) {
        if ((static_cast<unsigned char>(input[at]) & 0xc0) != 0x80) offsets.push_back(at);
    }
    offsets.push_back(input.size());
}

void clean_text(std::string& result, std::string_view input, std::size_t limit)
{
    std::size_t end = std::min(input.size(), limit);
    while (end && end < input.size() && (static_cast<unsigned char>(input[end]) & 0xc0) == 0x80) --end;
    result.clear();
    result.reserve(end);
    for (std::size_t at = 0; at < end;) {
        const auto lead = static_cast<unsigned char>(input[at]);
        if (lead < 128) {
            result += lead < 32 || lead == 127 ? ' ' : input[at];
            ++at;
            continue;
        }
        unsigned count = 0;
        if (lead >= 0xc2 && lead <= 0xdf) count = 2;
        else if (lead >= 0xe0 && lead <= 0xef) count = 3;
        else if (lead >= 0xf0 && lead <= 0xf4) count = 4;
        if (count == 0 || at + count > end) { result.clear(); return; }
        const auto second = static_cast<unsigned char>(input[at + 1]);
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) { result.clear(); return; }
        for (unsigned index = 1; index < count; ++index) {
            if ((static_cast<unsigned char>(input[at + index]) & 0xc0) != 0x80) { result.clear(); return; }
        }
        result.append(input.substr(at, count));
        at += count;
    }
}

std::string clean_text(std::string_view input, std::size_t limit)
{
    std::string result;
    clean_text(result, input, limit);
    return result;
}

PlateModel hidden_plate()
{
    PlateModel out;
    out.hide = true;
    out.stack = false;
    out.clickable = false;
    return out;
}

} // namespace detail

void FrameDrawing::begin(std::optional<std::uint32_t> font_revision)
{
    command_count_ = 0;
    if (!font_revision || font_revision != font_revision_) {
        if (++generation == 0) {
            for (auto& entry : measurements) entry.generation = 0;
            generation = 1;
        }
        font_revision_ = font_revision;
    }
}

std::size_t FrameDrawing::append(game::CanvasCommand command, std::string_view text)
{
    if (command_count_ == command_buffer_.size()) command_buffer_.emplace_back();
    auto& slot = command_buffer_[command_count_++];
    command.text.swap(slot.text);
    if (text.empty()) command.text.clear();
    else command.text.assign(text);
    slot = std::move(command);
    return game::canvas_command_vertices(slot);
}

void FrameDrawing::discard(const PlateModel& model)
{
    command_count_ = model.first_command;
}

void PresentationEngine::reset()
{
    actors_.clear();
    last_prune_ = 0;
}

double PresentationEngine::smooth(const game::NameplateCanvasCandidate& actor, std::size_t channel,
                                  double value, double now, double tau)
{
    auto entry = actors_.find(actor.spawn.id);
    if (entry == actors_.end()) {
        if (actors_.size() >= game::kCanvasMaxCandidates) actors_.clear();
        entry = actors_.try_emplace(actor.spawn.id).first;
    }
    auto& actor_state = entry->second;
    if (actor_state.incarnation != actor.spawn.incarnation || now < actor_state.seen) {
        actor_state = {};
        actor_state.incarnation = actor.spawn.incarnation;
    }
    auto& reading = actor_state.bars[channel];
    const auto age = now - reading.at;
    if (reading.value && age <= 1000 && tau > 0 && value > 0) {
        value = *reading.value + (value - *reading.value) * (1 - std::exp(-std::max(0.0, age) / tau));
    }
    reading = {value, now};
    actor_state.seen = now;
    return value;
}

void PresentationEngine::begin_frame(double now)
{
    if (!std::isfinite(now)) now = 0.0;
    if (now < last_prune_ || now - last_prune_ >= 2000) {
        std::erase_if(actors_, [now](const auto& pair) { return now < pair.second.seen || now - pair.second.seen > 5000; });
        last_prune_ = now;
    }
}

bool PresentationEngine::visible(const game::NameplateCanvasCandidate& actor, const Settings& settings, bool combat) const
{
    const auto kind = category(actor);
    const auto hp = percent(actor.context.hp_percent);
    const auto distance = std::isfinite(actor.context.distance) ? actor.context.distance : 0.0;
    const auto target = actor.context.target;
    return settings.boolean(kind.visibility_key) && (target || distance <= settings.number("max_distance")) &&
           (target || !settings.boolean("target_only")) && (combat || !settings.boolean("combat_only")) &&
           (target || !settings.boolean("injured_only") || !hp || *hp < 100);
}

std::optional<PlateModel> PresentationEngine::prepare_visible(const game::NameplateCanvasFrame& frame,
    const game::NameplateCanvasCandidate& actor, const Settings& settings, const PlateObservations& extra,
    const game::NameplateCanvasRegistry& registry, FrameDrawing& drawing, detail::PlateStyle& plate, bool full_names)
{
    const auto now = std::isfinite(frame.now_ms) ? frame.now_ms : 0.0;
    const auto kind = category(actor);
    const auto& context = actor.context;
    const auto hp = percent(context.hp_percent);
    const auto target = context.target;
    const auto self = context.self;
    const auto corpse = actor.spawn.corpse;
    const auto npc = !corpse && actor.spawn.npc;
    const auto player = !corpse && !npc;
    const auto distance = std::isfinite(context.distance) ? context.distance : 0.0;
    const auto max_distance = settings.number("max_distance");
    auto& name = drawing.spawn_name;
    clean_name(name, actor.spawn.name);
    const auto* rule = match_rule(settings, kind.name, name);
    if (rule && rule->hide) return detail::hidden_plate();

    plate.name.clear();
    plate.secondary_caption.clear();
    plate.level.clear();
    plate.subtitle.clear();
    plate.name_prefix = {};
    plate.name_suffix.clear();
    plate.head_detail.clear();
    plate.cast_timer.clear();
    plate.health.reset();
    plate.resource.reset();
    plate.cast.reset();
    plate.badge_count = 0;
    plate.name_fallback_badge.reset();
    std::array<char, 48> unit_key_buffer;
    std::copy(kind.name.begin(), kind.name.end(), unit_key_buffer.begin());
    unit_key_buffer[kind.name.size()] = '_';
    const auto prefix_size = kind.name.size() + 1;
    const auto unit_key = [&](std::string_view key) {
        std::copy(key.begin(), key.end(), unit_key_buffer.begin() + static_cast<std::ptrdiff_t>(prefix_size));
        return std::string_view(unit_key_buffer.data(), prefix_size + key.size());
    };
    const auto custom_unit = settings.boolean(unit_key("override"));
    const auto unit_num = [&](std::string_view key) {
        return static_cast<float>(settings.number(custom_unit ? unit_key(key) : key));
    };
    const auto unit_text = [&](std::string_view key) {
        return settings.text(custom_unit ? unit_key(key) : key);
    };
    plate.layout = unit_text("plate_layout");
    if (plate.layout == "warder" && kind.name != "pet") plate.layout = "classic";
    const bool classic_health = plate.layout == "classic_health";
    plate.full_names = full_names || classic_health;
    plate.show_name = settings.boolean("show_name");
    const bool blank_npc_name = npc && name.find_first_not_of(' ') == std::string::npos;
    const auto caption_limit = plate.full_names ? game::kCanvasMaxTextBytes : std::size_t{256};
    const bool stock_caption = classic_health || player || name.empty() || blank_npc_name ||
        !settings.boolean("short_names");
    if (stock_caption) {
        // A caption beyond the canvas limits can still use the standard world drawing path.
        if (plate.full_names && plate.show_name && context.name.size() > caption_limit) return std::nullopt;
        detail::clean_text(plate.name, context.name, caption_limit);
    }
    if (plate.name.empty() || (npc && plate.name.find_first_not_of(' ') == std::string::npos)) {
        if (blank_npc_name) return detail::hidden_plate();
        if (plate.full_names && plate.show_name && actor.spawn.name.size() > 128) return std::nullopt;
        plate.name = name;
    }

    const auto num = [&](std::string_view key) { return static_cast<float>(settings.number(key)); };
    const auto color = [&](std::string_view key) { return static_cast<std::uint32_t>(settings.number(key)); };
    const auto setting_style = settings.text("color_mode");
    const bool con_name = settings.boolean("con_name_color") && !corpse;
    const auto class_index = static_cast<std::size_t>(actor.spawn.class_id) - 1;
    auto fill = color(kind.color_key);
    if (setting_style == "class" && class_index < class_colors.size()) fill = class_colors[class_index];
    else if (setting_style == "health" && hp) {
        fill = *hp < 50 ? blend(0xf15260, 0xecc55a, *hp / 50) : blend(0xecc55a, 0x59d9a0, (*hp - 50) / 50);
    } else if (setting_style == "consider" && kind.name == "npc" && extra.con_color) fill = *extra.con_color;
    else if (setting_style == "custom") fill = color("npc_color");
    const auto low = hp && *hp <= settings.number("low_health");
    plate.low_health = low && settings.boolean("low_health_color");
    if (low && settings.boolean("low_health_color")) fill = color("low_color");
    if (rule) fill = rule->color;
    else if (custom_unit) {
        const auto override_color = settings.number(unit_key("custom_color"));
        if (override_color >= 0) fill = static_cast<std::uint32_t>(override_color);
    }

    if (!classic_health && player && context.concealed) strip_stock_concealment(plate.name, name);
    const auto maximum_name = static_cast<std::size_t>(settings.number("max_name"));
    if (!plate.full_names && plate.name.size() > maximum_name) {
        auto& offsets = drawing.clipping_offsets;
        detail::utf8_offsets(plate.name, offsets);
        if (maximum_name + 1 < offsets.size()) {
            plate.name.resize(offsets[maximum_name]);
            plate.name = detail::clean_text(plate.name + "...", 256);
        }
    }
    if (plate.show_name) {
        if (!extra.con_label.empty() && !plate.name.empty())
            plate.name.append(" (").append(extra.con_label).append(")");
        if (plate.full_names && context.secondary_caption.size() > caption_limit) return std::nullopt;
        detail::clean_text(plate.secondary_caption, context.secondary_caption, caption_limit);
    }
    plate.text_color = color("text_color");
    plate.name_color = con_name && extra.con_color ? *extra.con_color : plate.text_color;
    if (classic_health) {
        plate.name_color = actor.standard_color.value_or(plate.name_color);
        plate.text_color = fill = plate.name_color;
    }
    plate.level_color = plate.name_color;
    const auto level = actor.spawn.level;
    if (level && settings.boolean("show_level")) plate.level = "Lv " + std::to_string(level);
    if (settings.boolean("show_class") && class_index < classes.size()) add_joined(plate.subtitle, classes[class_index]);
    if (settings.boolean("show_distance")) {
        auto distance_text = decimal(distance) + "u";
        if (plate.layout == "trails") plate.head_detail = std::move(distance_text);
        else add_joined(plate.subtitle, distance_text);
    }

    const auto target_width = num("target_width");
    const auto combat_width = num(extra.combat ? "combat_width" : "rest_width");
    const auto combat_height = num(extra.combat ? "combat_height" : "rest_height");
    plate.width = unit_num("width");
    if (combat_width > 0) plate.width = std::max(40.0f, combat_width);
    if (target && target_width > 0) plate.width = std::max(40.0f, target_width);
    plate.height = combat_height > 0 ? std::max(3.0f, combat_height) : unit_num("height");
    plate.mana_height = unit_num("mana_height");
    plate.cast_height = unit_num("cast_height");
    plate.cast_width = num("cast_width");
    plate.cast_gap = num("cast_gap");
    plate.font_scale = unit_num("font_scale");
    const auto combat_scale = num(extra.combat ? "combat_scale" : "rest_scale");
    const auto effective_scale = std::clamp(unit_num("scale") * combat_scale, 0.5f, 2.0f);
    plate.scale = std::clamp(effective_scale * (target ? num("target_scale") : 1.0f) *
                            (rule ? static_cast<float>(rule->scale) : 1.0f), 0.5f, 2.0f);
    plate.alpha = unit_num("alpha");
    if (!extra.combat) plate.alpha *= num("rest_alpha");
    if (!target && extra.has_target) plate.alpha *= num("non_target_alpha");
    if (!target && settings.boolean("distance_fade") && max_distance > 0) {
        plate.alpha *= static_cast<float>(1 - 0.65 * std::max(0.0, (distance / max_distance - 0.65) / 0.35));
    }
    plate.alpha = std::clamp(plate.alpha, 0.05f, 1.0f);
    plate.offset_y = unit_num("offset_y");
    plate.border = color(target ? "target_color" : "border_color");
    if (low && settings.boolean("low_health_pulse")) {
        plate.border = blend(color("border_color"), color("low_color"), 0.5 + 0.5 * std::sin(now / 180));
    }
    plate.background = color("background_color");
    plate.frame_style = unit_text("frame_style");
    plate.texture = unit_text("texture");
    plate.name_position = unit_text("name_position");
    plate.badge_position = unit_text("badge_position");
    plate.level_position = settings.text("level_position");
    plate.target_style = settings.text("target_style");
    plate.text_align = settings.text("text_align");
    plate.health_text_align = settings.text("health_text_align");
    plate.cast_text_align = settings.text("cast_text_align");
    plate.border_width = num("border_width");
    plate.rounding = num("rounding");
    plate.badge_scale = num("badge_scale");
    plate.show_marker = target && settings.boolean("target_marker") && (!classic_health || actor.standard_highlight);
    plate.stack = settings.boolean("stack");
    plate.stack_gap = num("stack_gap");
    plate.max_stack = num("max_stack");
    plate.through_walls = target && extra.target_through_walls;
    plate.clickable = settings.boolean("clickable");

    const bool names_only = (custom_unit && settings.boolean(unit_key("names_only"))) ||
        (settings.boolean("friendly_names_only") && (kind.name == "player" || kind.name == "group"));
    const auto smoothing = settings.number("smoothing_ms");
    if (!names_only && !corpse) {
        if (hp && settings.boolean("show_health")) {
            auto& hp_text = plate.health_label;
            hp_text.clear();
            const auto mode = settings.text("health_text");
            if (mode != "none") {
                hp_text = decimal(*hp) + "%";
                if (self && mode != "percent" && extra.current_hp && extra.max_hp &&
                    std::isfinite(*extra.current_hp) && std::isfinite(*extra.max_hp)) {
                    auto absolute = decimal(*extra.current_hp) + " / " + decimal(*extra.max_hp);
                    if (mode == "both") absolute += "  " + hp_text;
                    hp_text = std::move(absolute);
                }
            }
            plate.health = detail::Bar{smooth(actor, 0, *hp, now, smoothing), fill, hp_text};
        }
        if ((!custom_unit || settings.boolean(unit_key("resource"))) &&
            (target || !settings.boolean("resource_target_only"))) {
            const auto resource = settings.text("resource");
            const bool mana = resource == "mana";
            std::optional<double> reading;
            if (mana) reading = percent(context.mana_percent);
            else if (resource == "endurance") reading = percent(context.endurance_percent);
            if (reading) {
                auto& text = plate.resource_label;
                if (settings.boolean("resource_text")) text = decimal(*reading) + "%";
                else text.clear();
                plate.resource = detail::Bar{smooth(actor, mana ? 1 : 2, *reading, now, smoothing),
                                             color(mana ? "mana_color" : "endurance_color"), text};
            }
        }
        const auto& cast = context.casting;
        if (settings.boolean("show_cast") && (!custom_unit || settings.boolean(unit_key("cast"))) &&
            (target || !settings.boolean("cast_target_only")) && cast &&
            std::isfinite(cast->duration_ms) && std::isfinite(cast->elapsed_ms) &&
            cast->elapsed_ms >= 0 && cast->elapsed_ms < cast->duration_ms) {
            auto& text = plate.cast_label;
            if (settings.boolean("cast_name")) detail::clean_text(text, cast->name, 80);
            else text.clear();
            if (settings.boolean("cast_time")) {
                auto timer = decimal((cast->duration_ms - cast->elapsed_ms) / 1000, true) + "s";
                if (plate.layout == "clock") plate.cast_timer = std::move(timer);
                else {
                    if (!text.empty()) text += " ";
                    text += timer;
                }
            }
            const auto progress = 100 * (cast->elapsed_ms / cast->duration_ms);
            const auto cast_color = color("cast_color");
            plate.cast = detail::Bar{settings.boolean("cast_reverse") ? 100 - progress : progress, cast_color, text};
            if (!target && settings.boolean("highlight_cast")) plate.border = cast_color;
        }
    }

    const auto concealment = settings.text("concealment_display");
    if (!classic_health && concealment != "Off" && !corpse) {
        constexpr std::array<std::string_view, 4> tags{"INV", "IVU", "INV+IVU", "HID"};
        constexpr std::array<std::uint32_t, 4> colors{0x79def3, 0xc4a6ff, 0xffd989, 0xaebccc};
        auto state = (context.invisible ? 1u : 0u) | (context.invisible_undead ? 2u : 0u);
        if (state == 0 && context.concealed) state = 4;
        if (state > 0 && state <= tags.size()) {
            const PlateBadge badge{{}, tags[state - 1], colors[state - 1], {}, true, {}};
            if (concealment == "Parentheses only" || concealment == "Parentheses + tags") {
                plate.name_prefix = "(";
                plate.name_suffix = ")";
            }
            if (concealment == "Name suffix" && plate.show_name && !plate.name.empty()) {
                plate.name_suffix = " [" + std::string(badge.label) + "]";
                plate.name_fallback_badge = detail::Badge{{}, std::string(badge.label), badge.color, {}, true};
            } else if (concealment != "Parentheses only") add_badge(plate, badge);
        }
    }
    if (!classic_health && settings.boolean("stock_marks")) {
        if (context.raid_mark) add_badge(plate, {"circle", "R" + std::to_string(context.raid_mark), 0xffb974, {}, false, {}});
        if (context.group_mark) add_badge(plate, {"circle", "G" + std::to_string(context.group_mark), 0xffe073, {}, false, {}});
    }
    if (auto aggro = percent(context.aggro_percent)) {
        if (settings.boolean("show_aggro"))
            add_badge(plate, {"sword", decimal(*aggro) + "%", color("aggro_color"), {}, false, {}});
        if (!target && settings.boolean("highlight_aggro") && *aggro >= settings.number("aggro_threshold")) {
            plate.border = color("aggro_color");
        }
    }
    // Reserve space for server-reported states before filling the remaining slots with observed auras.
    if (extra.server_status && npc && !self && !actor.spawn.mercenary) {
        if ((extra.server_status & game::kNameplateDetectsInvis) && settings.boolean("server_indicators_awareness"))
            add_badge(plate, {"eye", "Sees your invis", 0xffc857, {}, false, {}});
        if (settings.boolean("server_indicators_status")) {
            if (extra.server_status & game::kNameplatePacified)
                add_badge(plate, {"peace", "Pacified", 0x74deff, {}, false, {}});
            if (extra.server_status & game::kNameplateMezzed)
                add_badge(plate, {"sleep", "Mezzed", 0xd89bff, {}, false, {}});
        }
    }
    if (settings.boolean("show_auras")) {
        const auto take = std::min({extra.auras.size(), extra.aura_count,
                                    static_cast<std::size_t>(settings.number("max_auras"))});
        for (std::size_t i = 0; i < take; ++i) add_badge(plate, extra.auras[i]);
    }
    return detail::render(plate, frame, actor, registry, drawing);
}

} // namespace hailstone::app::nameplates
