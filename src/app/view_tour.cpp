#include "app/view_tour.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <numeric>

#include "core/float_chars.h"

namespace hailstone::app {
namespace {

constexpr std::size_t kFixedFields = 9; // TAG X Y Z YAW PITCH HOUR FRAMES MODE

std::vector<std::string_view> fields_of(std::string_view line) {
    constexpr std::string_view kSpace = " \t\r";
    line = line.substr(0, line.find('#'));
    std::vector<std::string_view> fields;
    for (std::size_t at = line.find_first_not_of(kSpace); at != std::string_view::npos;) {
        const std::size_t end = std::min(line.find_first_of(kSpace, at), line.size());
        fields.push_back(line.substr(at, end - at));
        at = line.find_first_not_of(kSpace, end);
    }
    return fields;
}

bool number(std::string_view text, float& out) {
    const char* end = text.data() + text.size();
    const auto r = float_from_chars(text.data(), end, out);
    return r.ec == std::errc{} && r.ptr == end && std::isfinite(out);
}

bool whole(std::string_view text, int& out) {
    const char* end = text.data() + text.size();
    const auto r = std::from_chars(text.data(), end, out);
    return r.ec == std::errc{} && r.ptr == end;
}

// "a,b,c" into its parts, empty ones kept (so they are refused); at most `limit` + 1 of them.
std::vector<std::string_view> list_of(std::string_view text, std::size_t limit) {
    std::vector<std::string_view> parts;
    while (parts.size() <= limit) {
        const std::size_t comma = text.find(',');
        parts.push_back(text.substr(0, comma));
        if (comma == std::string_view::npos) break;
        text.remove_prefix(comma + 1);
    }
    return parts;
}

bool good_tag(std::string_view tag) {
    constexpr std::string_view kAllowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
    return !tag.empty() && tag.size() <= kMaxTourTag && tag.front() != '.' &&
           tag.find_first_not_of(kAllowed) == std::string_view::npos;
}

std::string read_fly(std::string_view value, TourStop& stop) {
    const auto parts = list_of(value, 3);
    if (parts.size() != 3 || !number(parts[0], stop.fly.x) || !number(parts[1], stop.fly.y) ||
        !number(parts[2], stop.fly.z))
        return "fly= needs X,Y,Z";
    return {};
}

std::string read_shots(std::string_view value, TourStop& stop) {
    if (!stop.shot) return "shots= is for a shot stop";
    const auto parts = list_of(value, kMaxTourShots);
    if (parts.size() > kMaxTourShots) return std::format("more than {} shots", kMaxTourShots);
    stop.shots.clear();
    for (std::string_view part : parts) {
        int n = 0;
        if (!whole(part, n)) return "shots= needs frame numbers";
        if (n < 1 || n > stop.frames) return std::format("shot {} is outside 1 .. {} frames", n, stop.frames);
        if (!stop.shots.empty() && n <= stop.shots.back()) return "shots must rise";
        stop.shots.push_back(n);
    }
    return {};
}

std::string read_option(std::string_view field, TourStop& stop) {
    if (field == "stand") {
        stop.stand = true;
        return {};
    }
    const std::size_t eq = field.find('=');
    const std::string_view key = field.substr(0, eq);
    const std::string_view value = eq == std::string_view::npos ? std::string_view{} : field.substr(eq + 1);
    if (key == "pan") return number(value, stop.pan) ? std::string{} : "pan= needs a number";
    if (key == "fly") return read_fly(value, stop);
    if (key == "shots") return read_shots(value, stop);
    return std::format("unknown word '{}'", field);
}

std::string read_stop(const std::vector<std::string_view>& fields, TourStop& stop) {
    if (fields.size() < kFixedFields) return "needs TAG X Y Z YAW PITCH HOUR FRAMES MODE";
    if (!good_tag(fields[0])) return "a tag is letters, digits, '.', '_' and '-'";
    stop.tag = fields[0];
    float* const numbers[] = {&stop.position.x, &stop.position.y, &stop.position.z,
                              &stop.yaw_deg,    &stop.pitch_deg,  &stop.hour};
    std::size_t at = 1;
    for (float* n : numbers) {
        if (!number(fields[at], *n)) return std::format("'{}' is not a number", fields[at]);
        ++at;
    }
    if (stop.hour < 0.0f || stop.hour > 24.0f) return "the hour is 0 .. 24";
    if (!whole(fields[7], stop.frames) || stop.frames < 1 || stop.frames > kMaxTourFrames)
        return std::format("frames is 1 .. {}", kMaxTourFrames);
    if (fields[8] != "time" && fields[8] != "shot") return "the mode is time or shot";
    stop.shot = fields[8] == "shot";
    for (std::size_t i = kFixedFields; i < fields.size(); ++i)
        if (std::string why = read_option(fields[i], stop); !why.empty()) return why;
    return {};
}

} // namespace

ViewTour parse_view_tour(std::string_view text) {
    ViewTour tour;
    auto fail = [&](int line, std::string_view why) {
        tour.stops.clear();
        tour.error = std::format("line {}: {}", line, why);
        return tour;
    };
    int line_number = 0;
    while (!text.empty()) {
        ++line_number;
        const std::size_t newline = text.find('\n');
        const auto fields = fields_of(text.substr(0, newline));
        text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
        if (fields.empty()) continue;
        if (tour.stops.size() >= kMaxTourStops) return fail(line_number, std::format("more than {} stops", kMaxTourStops));
        TourStop stop;
        if (const std::string why = read_stop(fields, stop); !why.empty()) return fail(line_number, why);
        if (std::ranges::any_of(tour.stops, [&](const TourStop& s) { return s.tag == stop.tag; }))
            return fail(line_number, std::format("the tag '{}' is used twice", stop.tag));
        tour.stops.push_back(std::move(stop));
    }
    if (tour.stops.empty()) return fail(line_number, "no stops");
    return tour;
}

std::optional<std::string> tour_shot_name(const TourStop& stop, int frame) {
    if (!stop.shot) return std::nullopt;
    if (stop.shots.empty()) {
        if (frame != stop.frames - 1) return std::nullopt;
        return stop.tag + ".png";
    }
    if (std::ranges::find(stop.shots, frame + 1) == stop.shots.end()) return std::nullopt;
    return std::format("{}-{}.png", stop.tag, frame + 1);
}

bool tour_can_begin(std::uint32_t held, std::uint64_t frames_since_first, std::uint32_t jitter_phases) {
    const std::uint64_t cycle = std::lcm<std::uint64_t>(std::max(jitter_phases, 1u), kTourFrameCycle);
    return held >= kTourMinHeld && frames_since_first % cycle == 0;
}

} // namespace hailstone::app
