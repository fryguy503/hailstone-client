#include "game/hotbuttons.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

#include "core/file_writer.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "core/path_utf8.h"

namespace hailstone::game {

namespace {

// ParseDelimitedInt: an int up to the delimiter; returns the characters consumed (with the delimiter).
std::size_t parse_int(const std::string& s, std::size_t pos, std::int32_t& out) {
    std::size_t end = s.find(',', pos);
    std::string_view field(s.data() + pos, (end == std::string::npos ? s.size() : end) - pos);
    out = 0;
    std::from_chars(field.data(), field.data() + field.size(), out);
    return (end == std::string::npos ? s.size() : end + 1) - pos;
}

std::string key(int page, int button) {
    return "Page" + std::to_string(page + 1) + "Button" + std::to_string(button + 1);
}

HotButton load_button(const std::string& value) {
    return value.empty() || value.front() == '*' ? HotButton{} : parse_hot_button(value);
}

Social load_social(const IniFile& ini, const std::string& base) {
    Social social;
    const std::string name = ini.get_string("Socials", base + "Name");
    if (name.empty() || name.front() == '*') return social;
    social.name = name.substr(0, 15);
    social.color = ini.get_int("Socials", base + "Color", 0);
    // A command line keeps its trailing blanks as the file has them (an imported "/say " stays as written); the
    // name, colour and every button code drop them (IniFile::get_string), so a blank-only value is empty.
    for (int line = 0; line < kSocialLines; ++line) {
        auto text = ini.get("Socials", base + "Line" + std::to_string(line + 1));
        social.lines[static_cast<std::size_t>(line)] = text ? *text : std::string();
    }
    return social;
}

} // namespace

std::string hot_button_section(int bar) { return bar == 0 ? "HotButtons" : "HotButtons" + std::to_string(bar + 1); }

std::string format_hot_button(const HotButton& b) {
    std::string s;
    s += static_cast<char>(static_cast<int>(b.type) + 'A');
    s += std::to_string(b.slot);
    s += ',';
    s += static_cast<char>(b.icon_type + 'A');
    s += std::to_string(b.icon_slot);
    s += ',';
    s += b.guid;
    s += ',';
    s += std::to_string(b.item_id);
    s += ',';
    s += b.label;
    return s;
}

HotButton parse_hot_button(const std::string& text) {
    HotButton b;
    if (text.empty()) return b;
    std::size_t pos = 0;
    b.type = static_cast<HotButtonType>(static_cast<std::uint8_t>(text[pos++] - 'A'));
    pos += parse_int(text, pos, b.slot);
    if (pos < text.size()) b.icon_type = text[pos++] - 'A';
    pos += parse_int(text, pos, b.icon_slot);
    // GetDelimitedToken(.., 0x12, ','): the guid, at most 17 characters.
    std::size_t comma = text.find(',', pos);
    std::string guid = text.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
    if (guid.size() > 17) guid.resize(17);
    b.guid = guid;
    pos = comma == std::string::npos ? text.size() : comma + 1;
    pos += parse_int(text, pos, b.item_id);
    b.label = pos < text.size() ? text.substr(pos, 63) : std::string();
    return b;
}

HotButton& HotButtonStore::at(int bar, int page, int button) {
    return buttons_[static_cast<std::size_t>((bar * kHotPages + page) * kHotButtons + button)];
}

const HotButton& HotButtonStore::at(int bar, int page, int button) const {
    return buttons_[static_cast<std::size_t>((bar * kHotPages + page) * kHotButtons + button)];
}

int HotButtonStore::page(int bar, const HotBarPagingContext& context) const {
    const auto& rules = paging_rules(bar);
    for (std::size_t i = 0; i < rules.overrides.size(); ++i)
        if (context[i] && rules.overrides[i] >= 0) return rules.overrides[i];
    return base_page(bar);
}

void HotButtonStore::set_page(int bar, int page) {
    if (bar < 0 || bar >= kHotBars) return;
    pages_[static_cast<std::size_t>(bar)] = (page % kHotPages + kHotPages) % kHotPages;
}

void HotButtonStore::step_page(int bar, int steps) {
    if (bar >= 0 && bar < kHotBars) set_page(bar, base_page(bar) + steps % kHotPages);
}

void HotButtonStore::set_paging_rules(int bar, const HotBarPagingRules& rules) {
    if (bar < 0 || bar >= kHotBars) return;
    HotBarPagingRules& saved = paging_[static_cast<std::size_t>(bar)];
    const int previous = saved.start;
    saved.start = std::clamp(rules.start, 0, kHotPages - 1);
    for (std::size_t i = 0; i < saved.overrides.size(); ++i)
        saved.overrides[i] = std::clamp(rules.overrides[i], -1, kHotPages - 1);
    if (saved.start != previous) set_page(bar, saved.start);
}

void HotButtonStore::reset_pages() {
    pages_.fill(0);
    paging_.fill({});
    paging_context_ = {};
}

void HotButtonStore::load(const IniFile& ini) {
    for (int bar = 0; bar < kHotBars; ++bar)
        for (int page = 0; page < kHotPages; ++page)
            for (int button = 0; button < kHotButtons; ++button) {
                // A missing key reads as "*" (the default at 0x9c572c) and leaves the button empty.
                at(bar, page, button) = load_button(ini.get_string(hot_button_section(bar), key(page, button)));
            }
    for (int page = 0; page < kSocialPages; ++page)
        for (int button = 0; button < kSocialButtons; ++button)
            social(page * kSocialButtons + button) = load_social(ini, key(page, button));
    for (int i = 0; i < 6; ++i) abilities[static_cast<std::size_t>(i)] = ini.get_int("Abilities", "Ability" + std::to_string(i + 1), -1);
    for (int i = 0; i < 4; ++i)
        combat_skills[static_cast<std::size_t>(i)] = ini.get_int("CombatSkills", "CombatSkill" + std::to_string(i + 1), -1);
    for (int i = 0; i < kCombatAbilityButtons; ++i)
        combat_abilities[static_cast<std::size_t>(i)] =
            ini.get_int("CombatAbilities", "CombatAbility" + std::to_string(i + 1), -1);
}

void HotButtonStore::save(IniFile& ini) const {
    for (int bar = 0; bar < kHotBars; ++bar)
        for (int page = 0; page < kHotPages; ++page)
            for (int button = 0; button < kHotButtons; ++button) {
                const HotButton& b = at(bar, page, button);
                const auto section = hot_button_section(bar);
                const auto name = key(page, button);
                // A save for another slot must keep the original encoding of an imported button.
                if (b == load_button(ini.get_string(section, name))) continue;
                // SaveHotButtonsToIni writes empty buttons as an empty string; dropping the key reads back the same.
                if (b.empty()) ini.erase(section, name);
                else ini.set(section, name, format_hot_button(b));
            }
    for (int page = 0; page < kSocialPages; ++page)
        for (int button = 0; button < kSocialButtons; ++button) {
            const Social& s = social(page * kSocialButtons + button);
            std::string base = key(page, button);
            const auto previous = load_social(ini, base);
            if (s.name == previous.name && s.color == previous.color && s.lines == previous.lines) continue;
            if (s.empty()) {
                ini.erase("Socials", base + "Name");
                ini.erase("Socials", base + "Color");
                for (int l = 0; l < kSocialLines; ++l) ini.erase("Socials", base + "Line" + std::to_string(l + 1));
                continue;
            }
            ini.set("Socials", base + "Name", s.name);
            ini.set_int("Socials", base + "Color", s.color);
            for (int l = 0; l < kSocialLines; ++l) {
                const std::string& line = s.lines[static_cast<std::size_t>(l)];
                if (line.empty()) ini.erase("Socials", base + "Line" + std::to_string(l + 1));
                else ini.set("Socials", base + "Line" + std::to_string(l + 1), line);
            }
        }
    for (int i = 0; i < 6; ++i) ini.set_int("Abilities", "Ability" + std::to_string(i + 1), abilities[static_cast<std::size_t>(i)]);
    for (int i = 0; i < 4; ++i)
        ini.set_int("CombatSkills", "CombatSkill" + std::to_string(i + 1), combat_skills[static_cast<std::size_t>(i)]);
    // SaveCombatAbilitiesToIni @0x546930.
    for (int i = 0; i < kCombatAbilityButtons; ++i)
        ini.set_int("CombatAbilities", "CombatAbility" + std::to_string(i + 1),
                    combat_abilities[static_cast<std::size_t>(i)]);
}

void HotButtonStore::load_lua(const std::filesystem::path& dir) {
    for (int i = 0; i < kSocialPages * kSocialButtons; ++i) {
        Social& s = social(i);
        s.lua = {};
        std::ifstream f(dir / lua_social_file_name(i), std::ios::binary);
        if (!f) continue;
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        auto parsed = parse_lua_social(text);
        if (!parsed) continue;
        s.lua = parsed->lua;
        if (s.name.empty()) {
            s.name = parsed->name.empty() ? "Lua" : parsed->name;
            s.color = parsed->color;
        }
    }
}

bool HotButtonStore::save_lua(const std::filesystem::path& dir) const {
    // The frame only formats the texts; the reads, writes and removes are the file thread's.
    std::vector<std::pair<std::filesystem::path, std::optional<std::string>>> files;
    for (int i = 0; i < kSocialPages * kSocialButtons; ++i) {
        const Social& s = social(i);
        auto path = dir / lua_social_file_name(i);
        if (s.empty() || !s.is_lua()) files.emplace_back(std::move(path), std::nullopt);
        else files.emplace_back(std::move(path), format_lua_social({s.name, s.color, s.lua, {}}));
    }
    core::file_writer().post([files = std::move(files)] {
        std::error_code ec;
        for (const auto& [path, text] : files) {
            if (!text) std::filesystem::remove(path, ec);
            else if (!core::file_writer().replace_now(path, *text)) log::warn("cannot write {}", path_utf8(path));
        }
    });
    return true;
}

int store_social(HotButtonStore& store, std::string_view name, std::string_view line, std::int32_t color,
                 std::int32_t start, bool same_name) {
    if (start < 0 || start >= kSocialPages * kSocialButtons) start = 0;
    auto same = [](std::string_view a, std::string_view b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
               });
    };
    for (int index = start; index < kSocialPages * kSocialButtons; ++index) {
        Social& s = store.social(index);
        if (!s.empty() && !(same_name && same(s.name, name))) continue;
        s.name = std::string(name.substr(0, 15));
        s.color = static_cast<std::int32_t>(static_cast<std::uint8_t>(color)); // a byte in the record
        s.lines[0] = std::string(line.substr(0, 255));
        s.cooldown_start = s.cooldown_length = 0;
        s.lua = {}; // Hailstone: a Lua social of that name becomes the line
        return index;
    }
    return -1;
}

} // namespace hailstone::game
