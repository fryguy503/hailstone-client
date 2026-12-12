#include "core/item_id_lines.h"

#include <charconv>

namespace hailstone::core {

bool set_item_line(std::map<std::uint32_t, std::string>& items, std::uint32_t id, std::string_view name, bool on) {
    if (id == 0) return false;
    if (!on) return items.erase(id) != 0;
    auto [it, added] = items.try_emplace(id, name);
    if (!added && it->second == name) return false;
    it->second = std::string(name);
    return true;
}

std::map<std::uint32_t, std::string> parse_item_lines(std::string_view text) {
    std::map<std::uint32_t, std::string> items;
    while (!text.empty()) {
        std::size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        std::size_t first = line.find_first_not_of(" \t");
        if (first == std::string_view::npos || line[first] == '#') continue;
        line.remove_prefix(first);
        std::uint32_t id = 0;
        auto [p, ec] = std::from_chars(line.data(), line.data() + line.size(), id);
        if (ec != std::errc() || id == 0) continue;
        std::string_view name(p, static_cast<std::size_t>(line.data() + line.size() - p));
        std::size_t n = name.find_first_not_of(" \t");
        name = n == std::string_view::npos ? std::string_view() : name.substr(n);
        items[id] = std::string(name);
    }
    return items;
}

std::string format_item_lines(std::string_view header, const std::map<std::uint32_t, std::string>& items) {
    std::string out = "# ";
    out += header;
    out += '\n';
    for (const auto& [id, name] : items) {
        out += std::to_string(id);
        if (!name.empty()) {
            out += ' ';
            for (char c : name) out += (c == '\n' || c == '\r') ? ' ' : c;
        }
        out += '\n';
    }
    return out;
}

} // namespace hailstone::core
