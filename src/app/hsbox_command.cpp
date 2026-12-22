#include "app/hsbox_command.h"

#include "core/ascii_case.h"

namespace hailstone::app {

namespace {

std::vector<std::string_view> words(std::string_view s) {
    std::vector<std::string_view> out;
    while (true) {
        const auto start = s.find_first_not_of(" \t");
        if (start == std::string_view::npos) break;
        s.remove_prefix(start);
        const auto end = s.find_first_of(" \t");
        out.push_back(s.substr(0, end));
        if (end == std::string_view::npos) break;
        s.remove_prefix(end);
    }
    return out;
}

} // namespace

HsboxCommand parse_hsbox(std::string_view args) {
    using K = HsboxCommand::Kind;
    const auto w = words(args);
    if (w.empty()) return {};
    if (w.size() == 1 && iequals(w[0], "detach")) return {K::Detach, {}};
    if (w.size() == 1 && (iequals(w[0], "close-all") || iequals(w[0], "closeall"))) return {K::CloseAll, {}};
    if (w.size() == 1 && (iequals(w[0], "camp-all") || iequals(w[0], "campall"))) return {K::CampAll, {}};
    if (w.size() != 2) return {};
    if (iequals(w[0], "attach")) return {K::Attach, std::string(w[1])};
    if (iequals(w[0], "camp")) return {K::Camp, std::string(w[1])};
    if (iequals(w[0], "close")) return {K::Close, std::string(w[1])};
    return {};
}

std::optional<std::size_t> find_box_window(const std::vector<BoxViewRow>& windows, std::string_view name) {
    if (name.empty()) return std::nullopt;
    for (std::size_t i = 0; i < windows.size(); ++i)
        if (iequals(windows[i].character, name)) return i;
    for (std::size_t i = 0; i < windows.size(); ++i)
        if (iequals(windows[i].entry.username, name)) return i;
    return std::nullopt;
}

} // namespace hailstone::app
