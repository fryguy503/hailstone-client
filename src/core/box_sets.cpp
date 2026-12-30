#include "core/box_sets.h"

#include <algorithm>

#include "core/ascii_case.h"
#include "core/atomic_file.h"
#include "core/ini_file.h"

namespace hailstone {

namespace {

constexpr std::string_view kSetPrefix = "Set:";

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// Cuts a UTF-8 string to at most `bytes` without splitting a character.
std::string cut(std::string s, std::size_t bytes) {
    if (s.size() <= bytes) return s;
    std::size_t n = bytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    s.resize(n);
    return s;
}

std::string clean(std::string_view text, std::string_view banned, std::size_t bytes) {
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 32 || u == 127 || banned.find(c) != std::string_view::npos) continue;
        out += c;
    }
    return cut(std::string(trim(out)), bytes);
}

std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    for (;;) {
        const auto at = s.find(sep);
        out.push_back(s.substr(0, at));
        if (at == std::string_view::npos) break;
        s.remove_prefix(at + 1);
    }
    return out;
}

// A name, world or character as an entry keeps it: no '|' (the field separator) and no line breaks.
std::string field(std::string_view s) { return clean(s, "|", 256); }

void write_set(IniFile& ini, const BoxSet& set) {
    const std::string section = std::string(kSetPrefix) + set.name;
    ini.set(section, "pacing", set.pacing == BoxPacing::Delay ? "delay" : "ready");
    ini.set_int(section, "delay", set.delay);
    ini.set_int(section, "max_loading", set.max_loading);
    ini.set_int(section, "launcher", set.launcher ? 1 : 0);
    ini.set_int(section, "background_fps", set.background_fps);
    ini.set_int(section, "relaunch", set.relaunch ? 1 : 0);
    ini.set_int(section, "show_console", set.show_console ? 1 : 0);
    for (std::size_t i = 0; i < set.entries.size(); ++i) {
        const BoxEntry& e = set.entries[i];
        std::string flags;
        if (!e.on) flags += "off";
        if (e.minimized) flags += flags.empty() ? "min" : ",min";
        if (e.headless) flags += flags.empty() ? "box" : ",box";
        ini.set(section, "entry" + std::to_string(i + 1),
                field(e.username) + "|" + field(e.world) + "|" + field(e.character) + "|" + clean_box_tag(e.tag) +
                    "|" + flags);
    }
}

std::optional<BoxSet> read_set(const IniFile& ini, const std::string& section) {
    if (!istarts_with(section, kSetPrefix)) return std::nullopt;
    BoxSet set;
    set.name = clean_box_set_name(std::string_view(section).substr(kSetPrefix.size()));
    if (set.name.empty()) return std::nullopt;
    set.pacing = iequals(ini.get_string(section, "pacing", "ready"), "delay") ? BoxPacing::Delay : BoxPacing::Ready;
    set.delay = std::clamp(ini.get_int(section, "delay", set.delay), 0, kBoxMaxDelay);
    set.max_loading = std::clamp(ini.get_int(section, "max_loading", set.max_loading), 1, kBoxMaxLoading);
    set.launcher = ini.get_int(section, "launcher", 0) != 0;
    set.background_fps = std::clamp(ini.get_int(section, "background_fps", 0), -1, 1000);
    set.relaunch = ini.get_int(section, "relaunch", 0) != 0;
    set.show_console = ini.get_int(section, "show_console", 0) != 0;
    // entry1, entry2 ... in order; a gap ends them
    for (std::size_t i = 1; set.entries.size() < kBoxMaxEntries; ++i) {
        const auto line = ini.get(section, "entry" + std::to_string(i));
        if (!line) break;
        const auto parts = split(*line, '|');
        BoxEntry e;
        e.username = field(parts[0]);
        if (parts.size() > 1) e.world = field(parts[1]);
        if (parts.size() > 2) e.character = field(parts[2]);
        if (parts.size() > 3) e.tag = clean_box_tag(parts[3]);
        if (parts.size() > 4)
            for (const auto flag : split(parts[4], ',')) {
                if (iequals(trim(flag), "off")) e.on = false;
                if (iequals(trim(flag), "min")) e.minimized = true;
                if (iequals(trim(flag), "box")) e.headless = true;
            }
        if (e.username.empty()) continue;
        const bool twice = std::any_of(set.entries.begin(), set.entries.end(),
                                       [&](const BoxEntry& o) { return iequals(o.username, e.username); });
        if (!twice) set.entries.push_back(std::move(e));
    }
    return set;
}

} // namespace

std::filesystem::path box_sets_ini(std::string_view id, const std::filesystem::path& servers) {
    return profile_dir(id, servers) / "boxsets.ini";
}

std::string clean_box_set_name(std::string_view name) { return clean(name, "[]|", kBoxMaxNameBytes); }

std::string clean_box_tag(std::string_view tag) { return clean(tag, "|", kBoxMaxTagBytes); }

std::string unique_box_set_name(const BoxSets& sets, std::string_view base) {
    std::string name = clean_box_set_name(base);
    if (name.empty()) name = "Box set";
    if (!find_box_set(sets, name)) return name;
    for (int n = 2;; ++n) {
        std::string suffix = " " + std::to_string(n);
        std::string next = cut(name, kBoxMaxNameBytes - suffix.size()) + suffix;
        if (!find_box_set(sets, next)) return next;
    }
}

std::string imported_box_set_name(std::string_view name) {
    constexpr std::string_view kSuffix = "-imported";
    return cut(clean_box_set_name(name), kBoxMaxNameBytes - kSuffix.size()) + std::string(kSuffix);
}

BoxSet* find_box_set(BoxSets& sets, std::string_view name) {
    for (auto& s : sets.sets)
        if (iequals(s.name, name)) return &s;
    return nullptr;
}

const BoxSet* find_box_set(const BoxSets& sets, std::string_view name) {
    for (const auto& s : sets.sets)
        if (iequals(s.name, name)) return &s;
    return nullptr;
}

std::string box_sets_text(const BoxSets& sets) {
    IniFile ini;
    if (!sets.last.empty()) ini.set("Boxsets", "last", sets.last);
    for (const auto& s : sets.sets) write_set(ini, s);
    return ini.to_string();
}

BoxSets parse_box_sets(std::string_view text) {
    IniFile ini;
    ini.parse(text);
    BoxSets out;
    out.last = ini.get_string("Boxsets", "last");
    for (const auto& section : ini.sections()) {
        auto set = read_set(ini, section);
        if (set && !find_box_set(out, set->name)) out.sets.push_back(std::move(*set));
    }
    return out;
}

BoxSets load_box_sets(std::string_view id, const std::vector<SavedAccount>& accounts,
                      const std::filesystem::path& servers) {
    if (auto text = read_text_file(box_sets_ini(id, servers))) return parse_box_sets(*text);
    BoxSets out;
    BoxSet set;
    set.name = "Box set";
    for (const auto& a : accounts)
        if (a.box) set.entries.push_back({a.username, a.world, a.character, {}, true, false});
    if (!set.entries.empty()) {
        out.last = set.name;
        out.sets.push_back(std::move(set));
    }
    return out;
}

bool save_box_sets(std::string_view id, const BoxSets& sets, const std::filesystem::path& servers) {
    if (id.empty()) return false;
    return write_file_atomic(box_sets_ini(id, servers), box_sets_text(sets));
}

std::string export_box_set(const BoxSet& set) {
    IniFile ini;
    write_set(ini, set);
    return ini.to_string();
}

std::vector<BoxSet> import_box_sets(std::string_view text, const BoxSets& into) {
    BoxSets taken = into;
    std::vector<BoxSet> out;
    for (auto& set : parse_box_sets(text).sets) {
        set.name = unique_box_set_name(taken, set.name);
        taken.sets.push_back(set);
        out.push_back(std::move(set));
    }
    return out;
}

} // namespace hailstone
