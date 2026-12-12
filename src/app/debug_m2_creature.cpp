#include "app/debug_m2_creature.h"

#include <charconv>
#include <cmath>
#include <format>
#include <system_error>
#include <vector>

#include "assets/actor_model_hooks.h"
#include "core/float_chars.h"

namespace hailstone::app {

namespace {

constexpr std::string_view kUsage = "usage: /debug_m2_creature_change <creaturedisplay> [scale] [skin1=<file>] "
                                    "[skin2=<file>] [skin3=<file>] [held=<factor>], /debug_m2_creature_change off, sounds, "
                                    "sound <kind> [eq], or nothing for the race's block";

std::vector<std::string_view> words_of(std::string_view s) {
    std::vector<std::string_view> out;
    for (std::size_t at = 0; at < s.size();) {
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t')) ++at;
        std::size_t end = at;
        while (end < s.size() && s[end] != ' ' && s[end] != '\t') ++end;
        if (end > at) out.push_back(s.substr(at, end - at));
        at = end;
    }
    return out;
}

constexpr std::string_view kGripUsage = "usage: /debug_m2_creature_grip <right|left|shield|all> <turn> <tilt> <roll> "
                                        "[<x> <y> <z>], /debug_m2_creature_grip none, or nothing to show its grips";

bool number_of(std::string_view s, float& out) {
    const auto [end, ec] = float_from_chars(s.data(), s.data() + s.size(), out);
    return ec == std::errc{} && end == s.data() + s.size() && std::isfinite(out);
}

} // namespace

std::optional<CreatureGripChange> parse_creature_grip(std::string_view args, std::string* error) {
    auto fail = [&](std::string why) -> std::optional<CreatureGripChange> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    const auto words = words_of(args);
    CreatureGripChange c;
    if (words.empty()) {
        c.show = true;
        return c;
    }
    if (words.size() == 1 && words[0] == "none") {
        c.none = true;
        return c;
    }
    if (words.size() != 4 && words.size() != 7) return fail(std::string(kGripUsage));
    const std::string_view point = words[0];
    if (point == "right") c.points[assets::kGripRight] = true;
    else if (point == "left") c.points[assets::kGripLeft] = true;
    else if (point == "shield") c.points[assets::kGripShield] = true;
    else if (point == "all") c.points = {true, true, true};
    else return fail("the point is right, left, shield or all");
    float v[6] = {0, 0, 0, 0, 0, 0};
    for (std::size_t i = 1; i < words.size(); ++i)
        if (!number_of(words[i], v[i - 1])) return fail("a turn, a tilt and a roll in degrees, then perhaps x y z");
    c.grip = assets::HandGrip{v[0], v[1], v[2], glm::vec3(v[3], v[4], v[5])};
    return c;
}

std::vector<std::string> grip_lines(const assets::HandGrips& grips) {
    if (grips == assets::HandGrips{}) return {"no grips"};
    static constexpr const char* kKeys[] = {"grip_right", "grip_left", "grip_shield"};
    std::vector<std::string> out;
    for (std::size_t i = 0; i < grips.size(); ++i) {
        const assets::HandGrip& g = grips[i];
        std::string line = std::format("{} = {:g} {:g} {:g}", kKeys[i], g.turn, g.tilt, g.roll);
        if (g.offset != glm::vec3(0.0f)) line += std::format(" {:g} {:g} {:g}", g.offset.x, g.offset.y, g.offset.z);
        out.push_back(std::move(line));
    }
    return out;
}

std::vector<std::string> race_block_lines(std::uint32_t race, std::uint8_t texture,
                                          const assets::CharacterModel& model) {
    if (model.look == 0) return {};
    std::vector<std::string> out;
    out.push_back(std::format("[race {}]", race));
    out.push_back(std::format("creaturedisplay = {}", model.look));
    if (texture != 0xff)
        out.push_back(std::format("# or texture{} = {}, for EQ body texture {} alone", texture, model.look, texture));
    if (model.look_scale != 1.0f) out.push_back(std::format("scale = {:g}", model.look_scale));
    if (model.look_held_scale != 1.0f) out.push_back(std::format("held_scale = {:g}", model.look_held_scale));
    for (std::size_t i = 0; i < model.look_skins.size(); ++i)
        if (!model.look_skins[i].empty()) out.push_back(std::format("skin{} = {}", i + 1, model.look_skins[i]));
    if (model.grips != assets::HandGrips{})
        for (std::string& line : grip_lines(model.grips)) out.push_back(std::move(line));
    return out;
}

std::optional<CreatureChange> parse_creature_change(std::string_view args, std::string* error) {
    auto fail = [&](std::string why) -> std::optional<CreatureChange> {
        if (error) *error = std::move(why);
        return std::nullopt;
    };
    const auto words = words_of(args);
    CreatureChange c;
    if (words.empty()) {
        c.show = true;
        return c;
    }
    auto is = [](std::string_view w, std::string_view word) {
        if (w.size() != word.size()) return false;
        for (std::size_t i = 0; i < w.size(); ++i)
            if ((w[i] >= 'A' && w[i] <= 'Z' ? static_cast<char>(w[i] - 'A' + 'a') : w[i]) != word[i]) return false;
        return true;
    };
    if (words.size() == 1 && is(words[0], "off")) {
        c.off = true;
        return c;
    }
    if (words.size() == 1 && is(words[0], "sounds")) {
        c.sounds = true;
        return c;
    }
    if (is(words[0], "sound")) {
        if (words.size() < 2 || words.size() > 3 || (words.size() == 3 && !is(words[2], "eq")))
            return fail("usage: /debug_m2_creature_change sound <kind> [eq] (death, hit1, attack1, idle1, loop ...)");
        c.sound = assets::race_sound_kind(words[1]);
        if (!c.sound)
            return fail(std::string("no sound kind ") + std::string(words[1]) +
                        " (death, hit1 to hit4, attack1 to attack3, idle1, idle2, gasp1, gasp2, jump, loop, ...)");
        c.sound_eq = words.size() == 3;
        return c;
    }
    const std::string_view d = words[0];
    const auto [end, ec] = std::from_chars(d.data(), d.data() + d.size(), c.display);
    if (ec != std::errc{} || end != d.data() + d.size() || c.display < 1)
        return fail("the creaturedisplay is a CreatureDisplayInfo row, 1 or more (race_visuals.txt lists them)");
    // Then perhaps the scale, then skin<n>=<file> words.
    for (std::size_t i = 1; i < words.size(); ++i) {
        const std::string_view w = words[i];
        if (w.size() > 6 && w.starts_with("skin") && w[4] >= '1' && w[4] <= '3' && w[5] == '=') {
            c.skins[static_cast<std::size_t>(w[4] - '1')] = std::string(w.substr(6));
            continue;
        }
        if (w.size() > 5 && is(w.substr(0, 5), "held=")) {
            const std::string_view v = w.substr(5);
            const auto [hend, hec] = float_from_chars(v.data(), v.data() + v.size(), c.held_scale);
            if (hec != std::errc{} || hend != v.data() + v.size() || !std::isfinite(c.held_scale) ||
                c.held_scale <= 0.0f)
                return fail("held= is a number above 0");
            continue;
        }
        if (i != 1) return fail(std::string(kUsage));
        const auto [send, sec] = float_from_chars(w.data(), w.data() + w.size(), c.scale);
        if (sec != std::errc{} || send != w.data() + w.size() || !std::isfinite(c.scale) || c.scale <= 0.0f)
            return fail("the scale is a number above 0");
    }
    return c;
}

} // namespace hailstone::app
