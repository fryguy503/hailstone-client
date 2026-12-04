#include "assets/m2/override_text.h"

#include <charconv>
#include <cmath>
#include <map>
#include <system_error>
#include <utility>

#include "core/float_chars.h"

namespace hailstone::assets {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

bool space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

std::string_view trim(std::string_view s) {
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}

// The words of `s`, split at spaces and tabs.
std::vector<std::string_view> words_of(std::string_view s) {
    std::vector<std::string_view> out;
    for (std::size_t at = 0; at < s.size();) {
        while (at < s.size() && space(s[at])) ++at;
        std::size_t end = at;
        while (end < s.size() && !space(s[end])) ++end;
        if (end > at) out.push_back(s.substr(at, end - at));
        at = end;
    }
    return out;
}

// The whole of `word` as a finite number (a number followed by anything else is not one).
std::optional<float> whole_float(std::string_view word) {
    float v = 0.0f;
    if (word.empty()) return std::nullopt;
    const auto [end, ec] = float_from_chars(word.data(), word.data() + word.size(), v);
    if (ec != std::errc{} || end != word.data() + word.size() || !std::isfinite(v)) return std::nullopt;
    return v;
}

} // namespace

std::vector<OverrideBlock> parse_override_blocks(std::string_view text, std::vector<std::string>* problems) {
    auto problem = [&](std::size_t line, const std::string& why) {
        if (problems) problems->push_back("line " + std::to_string(line) + ": " + why);
    };
    std::vector<OverrideBlock> out;
    std::map<std::pair<std::string, std::int32_t>, std::size_t> seen; // kind, number -> index in out
    std::vector<bool> replaced; // by index in out: given again later, dropped at the end (one pass, not one a repeat)
    bool in_block = false;   // the lines go to out.back()
    bool skipping = false;   // after a header that does not read: to the next header
    std::size_t number = 0;
    while (!text.empty()) {
        ++number;
        const auto end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (const auto hash = line.find('#'); hash != std::string_view::npos) line = line.substr(0, hash);
        line = trim(line);
        if (line.empty()) continue;

        if (line.front() == '[') {
            in_block = false;
            skipping = true;
            if (line.back() != ']') {
                problem(number, "a header is [kind number]");
                continue;
            }
            const auto words = words_of(line.substr(1, line.size() - 2));
            const auto n = words.size() == 2 ? override_number(words[1]) : std::nullopt;
            if (!n) {
                problem(number, "a header is [kind number], the number 1 to 2147483647");
                continue;
            }
            OverrideBlock block;
            block.line = number;
            block.kind = lower(words[0]);
            block.number = *n;
            const auto key = std::make_pair(block.kind, block.number);
            if (const auto it = seen.find(key); it != seen.end()) {
                problem(number, "[" + block.kind + " " + std::to_string(block.number) + "] is given again, at line " +
                                    std::to_string(out[it->second].line) + "; this one is used");
                replaced[it->second] = true;
            }
            seen[key] = out.size();
            out.push_back(std::move(block));
            replaced.push_back(false);
            in_block = true;
            skipping = false;
            continue;
        }
        if (skipping) continue;
        if (!in_block) {
            problem(number, "a line before the first [kind number] header");
            continue;
        }
        const auto eq = line.find('=');
        const std::string_view key = eq == std::string_view::npos ? std::string_view{} : trim(line.substr(0, eq));
        if (key.empty()) {
            problem(number, "not key = value");
            continue;
        }
        out.back().keys.push_back(OverrideKey{number, lower(key), std::string(trim(line.substr(eq + 1)))});
    }
    std::size_t kept = 0;
    for (std::size_t i = 0; i < out.size(); ++i)
        if (!replaced[i]) {
            if (kept != i) out[kept] = std::move(out[i]);
            ++kept;
        }
    out.resize(kept);
    return out;
}

std::string override_blocks_from(std::string_view text, std::int64_t first) {
    std::string out;
    bool keep = false;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const std::string_view line = end == std::string_view::npos ? text : text.substr(0, end + 1);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        std::string_view bare = line;
        if (!bare.empty() && bare.back() == '\n') bare.remove_suffix(1); // trim keeps a line's end
        if (const auto hash = bare.find('#'); hash != std::string_view::npos) bare = bare.substr(0, hash);
        bare = trim(bare);
        if (!bare.empty() && bare.front() == '[') {
            keep = false;
            if (bare.back() == ']') {
                const auto words = words_of(bare.substr(1, bare.size() - 2));
                std::int64_t n = 0;
                if (words.size() == 2) {
                    const auto [p, ec] = std::from_chars(words[1].data(), words[1].data() + words[1].size(), n);
                    keep = ec == std::errc{} && p == words[1].data() + words[1].size() && n >= first;
                }
            }
            if (keep && !out.empty() && out.back() != '\n') out += '\n';
        }
        if (keep) out += line;
    }
    return out;
}

std::optional<float> override_float(std::string_view value) { return whole_float(trim(value)); }

std::optional<glm::vec3> override_vec3(std::string_view value) {
    const auto words = words_of(value);
    if (words.size() != 3) return std::nullopt;
    glm::vec3 out{0.0f};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto v = whole_float(words[i]);
        if (!v) return std::nullopt;
        out[static_cast<glm::length_t>(i)] = *v;
    }
    return out;
}

std::optional<std::int32_t> override_number(std::string_view value) {
    value = trim(value);
    std::int32_t n = 0;
    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
    if (value.empty() || ec != std::errc{} || end != value.data() + value.size() || n < 1) return std::nullopt;
    return n;
}

std::optional<bool> override_yes_no(std::string_view value) {
    const std::string v = lower(trim(value));
    if (v == "yes" || v == "true" || v == "on" || v == "1") return true;
    if (v == "no" || v == "false" || v == "off" || v == "0") return false;
    return std::nullopt;
}

} // namespace hailstone::assets
