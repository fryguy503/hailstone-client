#include "app/object_index.h"

#include <array>
#include <cstddef>
#include <utility>

#include "core/ascii_case.h"
#include "core/game_dir.h"

namespace hailstone::app {

namespace {
std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = ascii_lower(c);
    return out;
}
std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
} // namespace

ObjectIndex parse_object_index(std::string_view text) {
    ObjectIndex out;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        std::string_view line = text.substr(start, end == std::string_view::npos ? end : end - start);
        start = end == std::string_view::npos ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        std::array<std::string_view, 4> f;
        std::size_t at = 0, n = 0;
        for (; n < 4; ++n) {
            std::size_t caret = line.find('^', at);
            f[n] = line.substr(at, caret == std::string_view::npos ? caret : caret - at);
            if (caret == std::string_view::npos) break;
            at = caret + 1;
        }
        if (n < 3) continue;
        std::string type = upper(f[3]), name = upper(f[2]);
        if ((type != "EQGM" && type != "EQGS") || !name.ends_with("_ACTORDEF")) continue;
        std::string file = lower(f[0]), member = lower(f[1]);
        if (!file.ends_with(".eqg") || file.find('/') != std::string::npos || file.find('\\') != std::string::npos ||
            file.find("..") != std::string::npos)
            continue;
        out.try_emplace(name.substr(0, name.size() - 9), ObjectFile{std::move(file), std::move(member), type == "EQGS"});
    }
    return out;
}

ObjectIndex read_object_index(const GameDir& game) {
    const auto data = game.read("Resources/OnDemandResources.txt");
    if (!data) return {};
    return parse_object_index({reinterpret_cast<const char*>(data->data()), data->size()});
}

} // namespace hailstone::app
