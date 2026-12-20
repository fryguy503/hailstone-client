#include "game/fellowship_categories.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <string_view>

#include "core/byte_io.h"
#include "core/game_dir.h"

namespace hailstone::game {

namespace {
std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}
}

std::vector<KitCategory> parse_kit_categories(std::span<const std::byte> bytes) {
    if (bytes.size() > kMaxKitCategoryBytes) return {};
    ByteReader reader(bytes);
    const std::string text = reader.fixed_string(bytes.size());
    if (text.size() != bytes.size()) return {}; // text files do not contain embedded NULs
    std::vector<KitCategory> result;
    std::string_view rest(text);
    while (!rest.empty()) {
        const auto end = rest.find('\n');
        auto line = trim(rest.substr(0, end));
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
        if (line.empty() || line.front() == '#') continue;
        const auto separator = line.find('^');
        if (separator == std::string_view::npos) continue;
        const auto number = trim(line.substr(0, separator));
        auto name = trim(line.substr(separator + 1));
        // A live install's file closes every line with a '^' ("1^Type: General^"); the reference folder's does not.
        // Exactly one closing caret ends the label: a further '^' (an empty or third field) still rejects the line.
        if (!name.empty() && name.back() == '^') name = trim(name.substr(0, name.size() - 1));
        std::uint32_t id = 0;
        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), id);
        if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size() || id == 0 || id >= 32 ||
            name.empty() || name.size() > 255 || name.find('^') != std::string_view::npos ||
            std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; })) continue;
        if (std::any_of(result.begin(), result.end(), [id](const auto& category) { return category.id == id; })) continue;
        result.push_back({id, std::string(name)});
    }
    return result;
}

std::vector<KitCategory> load_kit_categories(const GameDir& game, std::string_view resource) {
    const auto path = game.find(resource);
    if (!path) return {};
    std::ifstream file(*path, std::ios::binary);
    if (!file) return {};
    // Read at most one byte beyond the cap, including when the file grows while
    // it is being read. A server overlay cannot trigger an unbounded allocation.
    std::vector<std::byte> bytes(kMaxKitCategoryBytes + 1);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    const auto size = static_cast<std::size_t>(file.gcount());
    if (size > kMaxKitCategoryBytes || file.bad()) return {};
    bytes.resize(size);
    return parse_kit_categories(bytes);
}

} // namespace hailstone::game
