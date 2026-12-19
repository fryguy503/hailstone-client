#include "game/character_import.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <set>
#include <string_view>
#include <utility>

#include "core/ascii_case.h"
#include "core/config.h"
#include "core/ini_file.h"
#include "core/path_utf8.h"
#include "core/sha256.h"
#include "game/chat_text.h"
#include "game/client_options.h"
#include "game/hot_button_sets.h"
#include "game/hotbuttons.h"
#include "game/keymap.h"
#include "game/lua_social.h"

namespace hailstone::game {
namespace {
namespace fs = std::filesystem;
using Kind = CharacterImportFileKind;
using Disposition = CharacterImportDisposition;
using IniKey = std::pair<std::string, std::string>;

const fs::path kCharacter = "hotbuttons.ini";
const fs::path kLayout = "UI.ini";
const fs::path kTrader = "BZR.ini";
const fs::path kBarter = "BART.ini";
const fs::path kOptions = "options.ini";
const fs::path kChat = "chat.ini";
const fs::path kConfig = "hailstone.ini";
const fs::path kPreservedShared = "imported-settings/eqclient.ini";
const fs::path kPreservedDefault = "imported-settings/default.ini";
const fs::path kPreservedDefaults = "imported-settings/defaults.ini";

constexpr std::array<std::string_view, 7> kSocialFields = {
    "Name", "Color", "Line1", "Line2", "Line3", "Line4", "Line5",
};
constexpr std::array<std::string_view, 3> kSetFields = {".inuse", ".name", ".fileNum"};

std::string_view trim(std::string_view text) {
    const auto start = text.find_first_not_of(" \t\r");
    if (start == std::string_view::npos) return {};
    return text.substr(start, text.find_last_not_of(" \t\r") - start + 1);
}

std::string lower(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(), ascii_lower);
    return result;
}

IniKey key_id(std::string_view section, std::string_view key) { return {lower(section), lower(key)}; }

std::optional<int> number(std::string_view text) {
    if (text.empty()) return std::nullopt;
    int result = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), result);
    return error == std::errc() && end == text.data() + text.size() && result >= 0
        ? std::optional(result) : std::nullopt;
}

std::optional<int> numbered_name(std::string_view name, std::string_view prefix, std::string_view suffix) {
    if (!name.starts_with(prefix) || !name.ends_with(suffix) || name.size() <= prefix.size() + suffix.size())
        return std::nullopt;
    const auto digits = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    auto index = number(digits);
    return index && digits == std::to_string(*index) ? index : std::nullopt;
}

// Index only the INI syntax. Values are opaque, including spaces and additional '=' characters.
struct IniField {
    std::string_view section, key, value;
    std::size_t begin, value_begin, value_end, end;
};

struct IniDocument {
    std::vector<IniField> fields;
    std::map<IniKey, std::size_t> last;
    std::string_view final_section;
    bool flat;

    explicit IniDocument(std::string_view bytes, bool flat_config = false) : flat(flat_config) {
        const std::size_t bom = bytes.starts_with("\xef\xbb\xbf") ? 3 : 0;
        for (std::size_t begin = bom; begin < bytes.size();) {
            auto end = bytes.find('\n', begin);
            end = end == std::string_view::npos ? bytes.size() : end + 1;
            auto value_end = end;
            if (bytes[value_end - 1] == '\n') --value_end;
            if (value_end > begin && bytes[value_end - 1] == '\r') --value_end;
            const auto line = bytes.substr(begin, value_end - begin);
            const auto syntax = trim(line);
            if (!syntax.empty() && syntax.front() == '[') {
                if (!flat) {
                    const auto close = syntax.find(']');
                    final_section = trim(syntax.substr(1, close == std::string_view::npos ? close : close - 1));
                }
            } else if (!syntax.empty() && syntax.front() != ';' && syntax.front() != '#') {
                if (const auto equals = line.find('='); equals != std::string_view::npos) {
                    const auto key = trim(line.substr(0, equals));
                    if (!key.empty()) {
                        // The last copy of a key wins, as Hailstone's IniFile reads one; the original's INI cache
                        // keeps the first (IniFileCache_Load @0x80b7c0; docs/unknowns.md).
                        last.insert_or_assign(field_id(final_section, key), fields.size());
                        fields.push_back({final_section, key, line.substr(equals + 1), begin,
                                          begin + equals + 1, value_end, end});
                    }
                }
            }
            begin = end;
        }
    }

    IniKey field_id(std::string_view section, std::string_view key) const {
        return flat ? IniKey(std::string{}, std::string(key)) : key_id(section, key);
    }

    const IniField* lookup(std::string_view section, std::string_view key) const {
        const auto match = last.find(field_id(section, key));
        return match == last.end() ? nullptr : &fields[match->second];
    }
};

std::optional<std::string> copy_value(const IniField* field) {
    return field ? std::optional(std::string(field->value)) : std::nullopt;
}

bool flat_config(const fs::path& path) { return path == kConfig; }

std::string field_label(std::string_view section, std::string_view key) {
    return section.empty() ? std::string(key) : std::format("[{}] {}", section, key);
}

std::string value_label(std::string_view value) { return value.empty() ? "(empty)" : std::string(value); }

void add_value(std::string& text, std::string_view label, std::string_view value) {
    if (!text.empty()) text += '\n';
    if (!label.empty()) {
        text += label;
        text += ": ";
    }
    text += value_label(value);
}

std::optional<std::pair<int, int>> social_position(std::string_view key, std::string_view& prefix) {
    if (!istarts_with(key, "Page")) return std::nullopt;
    const auto canonical = lower(key);
    const auto separator = canonical.find("button", 4);
    if (separator == std::string::npos) return std::nullopt;
    const auto digit_begin = separator + 6;
    auto digit_end = canonical.find_first_not_of("0123456789", digit_begin);
    if (digit_end == std::string::npos) return std::nullopt;
    const auto page = number(key.substr(4, separator - 4));
    const auto button = number(key.substr(digit_begin, digit_end - digit_begin));
    if (!page || !button || *page < 1 || *page > kSocialPages || *button < 1 || *button > kSocialButtons ||
        !std::ranges::any_of(kSocialFields, [&](auto field) { return iequals(field, key.substr(digit_end)); }))
        return std::nullopt;
    prefix = key.substr(0, digit_end);
    return std::pair{*page, *button};
}

std::string_view set_prefix(std::string_view key) {
    if (!istarts_with(key, "HBSet")) return {};
    const auto dot = key.find('.', 5);
    if (dot == std::string_view::npos || !number(key.substr(5, dot - 5))) return {};
    return std::ranges::any_of(kSetFields, [&](auto field) { return iequals(field, key.substr(dot)); })
        ? key.substr(0, dot) : std::string_view{};
}

struct KeyBinding {
    std::string old_key, numeric_key;
};

const KeyBinding* key_binding(std::string_view key) {
    static const auto bindings = [] {
        std::map<std::string, KeyBinding> result;
        for (int command = 0; command < kKeyCommands; ++command) {
            if (key_command_dropped(command)) continue;
            for (int bank = 0; bank < 2; ++bank) {
                auto old = std::string("KEYMAP_") + command_name(command) + (bank == 1 ? "_2" : "");
                auto numeric = keymapping_key(command, bank);
                result.emplace(lower(old), KeyBinding{old, numeric});
                result.emplace(lower(numeric), KeyBinding{old, numeric});
            }
        }
        return result;
    }();
    const auto found = bindings.find(lower(key));
    return found == bindings.end() ? nullptr : &found->second;
}

bool client_option(const IniField& field) {
    return std::ranges::any_of(kClientOptions, [&](const auto& option) {
        return iequals(field.section, option.section) && iequals(field.key, option.key);
    });
}

bool character_option(Kind kind, const IniField& field) {
    return ((kind == Kind::Settings && iequals(field.section, "MailOptions")) ||
            (kind == Kind::Layout && (iequals(field.section, "Main") || iequals(field.section, "TradeskillWnd")))) &&
           client_option(field);
}

bool chat_option(const IniField& field) {
    if (iequals(field.section, "TextColors")) return true;
    if (iequals(field.section, "Defaults")) return iequals(field.key, "ServerFilter");
    if (!iequals(field.section, "Options")) return false;
    for (int index = 0; index < kChatFilterCount; ++index)
        if (iequals(field.key, ChatFilters::ini_key(index))) return true;
    return false;
}

std::optional<std::pair<std::string_view, std::string_view>> portable_option(
    std::string_view section_name, std::string_view key, std::string_view text) {
    struct Mapping {
        std::string_view section, legacy, native;
        std::optional<int> maximum; // An absent maximum denotes a boolean.
    };
    // Where the original writes each (eqclient.ini): CombatMusic and EnvSounds by the General page
    // (COptionsWnd, options_general), ReverseSound to Options by Cmd_reversesound @0x4e81e0, ShowNamesLevel (0..6)
    // to Defaults by Cmd_shownames @0x4eb0f0, ShowSpellEffects to Defaults by Cmd_showspelleffects @0x4e5780,
    // MousePointerSpeedMod to Defaults by Cmd_mousespeed @0x4f5130 (held to 0..10 here as the client's own
    // /mousespeed holds it), ClipPlane (the 0..20 slider) and MouseWheelZoom (a check box) to Options by the
    // Display and Mouse pages. UseWASDDefault is read from Defaults (ResetKeysToEqDefaults @0x5598d0).
    // MouseSensitivity is not mapped: the original saves its 1..8 slider (value + 1, MousePageWndNotification
    // @0x703a30), and Hailstone's mouse.sensitivity is a scale of its own (0..20), so it is kept with the rest.
    static constexpr Mapping kKeys[] = {
        {"Defaults", "UseWASDDefault", "UseWASDDefault", std::nullopt},
        {"Defaults", "CombatMusic", "audio.combat_music", std::nullopt},
        {"Options", "ReverseSound", "audio.reverse_sound", std::nullopt},
        {"Defaults", "EnvSounds", "audio.environment", std::nullopt},
        {"Defaults", "ShowNamesLevel", "display.show_names", 6},
        {"Defaults", "ShowSpellEffects", "display.spell_effects", std::nullopt},
        {"Defaults", "MousePointerSpeedMod", "mouse.pointer_speed", 10},
        {"Options", "ClipPlane", "display.clip_plane", 20},
        {"Options", "MouseWheelZoom", "mouse.wheel_zoom", std::nullopt},
    };
    for (const auto& [section, legacy, native, maximum] : kKeys) {
        if (!iequals(section_name, section) || !iequals(key, legacy)) continue;
        const auto value = trim(text);
        if (maximum) {
            const auto parsed = number(value);
            if (parsed && *parsed <= *maximum) return std::pair{native, value};
        } else {
            if (iequals(value, "TRUE") || value == "1") return std::pair{native, std::string_view("1")};
            if (iequals(value, "FALSE") || value == "0") return std::pair{native, std::string_view("0")};
        }
        break;
    }
    return std::nullopt;
}

fs::path saved_hotbar(std::string_view source) {
    const auto slash = source.find('/');
    if (slash != std::string_view::npos) source.remove_prefix(slash + 1);
    if (!istarts_with(source, "HB_")) return {};
    source.remove_prefix(3);
    const auto end = source.find('_');
    const auto index = number(source.substr(0, end));
    return index && end != std::string_view::npos && source.substr(0, end) == std::to_string(*index)
        ? fs::path(hot_button_set_file(*index)) : fs::path{};
}

fs::path preserved_file(std::string_view source) {
    return fs::path("imported-settings") / ("source-" + to_hex(sha256(lower(source))) + ".ini");
}

fs::path live_file(const CharacterImportFile& file) {
    switch (file.kind) {
    case Kind::Settings: return kCharacter;
    case Kind::Layout: return kLayout;
    case Kind::Trader: return kTrader;
    case Kind::Barter: return kBarter;
    case Kind::HotbarSet: return saved_hotbar(file.name);
    case Kind::Shared: return kPreservedShared;
    case Kind::Defaults: return iequals(file.name, "default.ini") ? kPreservedDefault : kPreservedDefaults;
    }
    return {};
}

void add_edits(CharacterImportRow& row, const IniDocument& doc, const fs::path& path, std::string_view section,
               std::string_view prefix, std::span<const std::string_view> suffixes) {
    for (const auto suffix : suffixes) {
        const auto key = std::string(prefix) + std::string(suffix);
        row.edits.push_back({path, std::string(section), key, copy_value(doc.lookup(section, key))});
    }
}

std::vector<CharacterImportRow> build_rows(std::span<const CharacterImportInput> sources) {
    std::vector<CharacterImportRow> rows;
    std::set<IniKey> options;
    for (const auto& source : sources) {
        if (source.file.kind != Kind::Settings && source.file.kind != Kind::Layout) continue;
        const IniDocument doc(source.bytes);
        for (const auto& field : doc.fields)
            if (character_option(source.file.kind, field)) options.insert(key_id(field.section, field.key));
    }
    for (const auto& source : sources) {
        const IniDocument doc(source.bytes);
        const auto target = live_file(source.file);
        if (source.file.kind == Kind::Defaults || target.empty() || doc.fields.empty() ||
            source.bytes.find('\0') != std::string::npos) {
            const auto archive = source.file.kind == Kind::Defaults ? target : preserved_file(source.file.name);
            rows.push_back({source.file.name, "Original INI file", {}, {}, Disposition::Preserve,
                            {{archive, {}, {}, source.bytes, true}}});
            continue;
        }

        std::set<std::string> compound_keys;
        for (const auto& field : doc.fields) {
            if (doc.lookup(field.section, field.key) != &field) continue;
            CharacterImportRow row{source.file.name, field_label(field.section, field.key), {}, {},
                                   Disposition::Add, {}};
            if (target == kCharacter && iequals(field.section, "Socials")) {
                std::string_view prefix;
                if (const auto pos = social_position(field.key, prefix)) {
                    const auto [page, button] = *pos;
                    const auto canonical = std::format("Page{}Button{}", page, button);
                    // Only the canonical slot keys are read by HotButtonStore. Keep noncanonical keys as raw data.
                    if (iequals(canonical, prefix)) {
                        if (!compound_keys.insert("social:" + lower(prefix)).second) continue;
                        row.label = std::format("Social page {}, slot {}", page, button);
                        add_edits(row, doc, target, field.section, prefix, kSocialFields);
                        const auto script = fs::path("socials") / lua_social_file_name((page - 1) * kSocialButtons + button - 1);
                        row.edits.push_back({script, {}, {}, std::nullopt, true});
                    }
                }
            }
            if (target == kCharacter && iequals(field.section, "HBLoadouts")) {
                const auto prefix = set_prefix(field.key);
                if (!prefix.empty()) {
                    if (!compound_keys.insert("set:" + lower(prefix)).second) continue;
                    row.label = field_label(field.section, prefix);
                    add_edits(row, doc, target, field.section, prefix, kSetFields);
                }
            }
            if (source.file.kind == Kind::Shared) {
                if (iequals(field.section, "KeyMaps")) {
                    if (const auto* binding = key_binding(field.key)) {
                        if (!compound_keys.insert(binding->numeric_key).second) continue;
                        row.label = binding->numeric_key;
                        for (const auto* name : {&binding->old_key, &binding->numeric_key})
                            row.edits.push_back({kConfig, {}, *name, copy_value(doc.lookup(field.section, *name))});
                    }
                }
                if (row.edits.empty()) {
                    auto destination = target;
                    std::string section(field.section);
                    std::string key(field.key);
                    auto value = field.value;
                    // Anonymous is the server's state for this character (its spawn record), which
                    // copy_character_settings keeps as the destination has it: kept with the rest, not applied.
                    if (iequals(field.section, "Options") && iequals(field.key, "Anonymous"))
                        row.disposition = Disposition::Preserve;
                    else if (client_option(field) && !options.contains(key_id(field.section, field.key)))
                        destination = kOptions;
                    else if (chat_option(field))
                        destination = kChat;
                    else if (const auto option = portable_option(field.section, field.key, field.value)) {
                        destination = kConfig;
                        section.clear();
                        key = option->first;
                        value = option->second;
                    } else
                        row.disposition = Disposition::Preserve;
                    row.edits.push_back({destination, std::move(section), std::move(key), std::string(value)});
                }
            }
            if (row.edits.empty()) {
                row.edits.push_back({target, std::string(field.section), std::string(field.key), std::string(field.value)});
                if (character_option(source.file.kind, field))
                    row.edits.push_back({kOptions, std::string(field.section), std::string(field.key), std::string(field.value)});
            }
            rows.push_back(std::move(row));
        }
    }
    return rows;
}

std::string merge_ini(std::string_view bytes, const IniDocument& doc, std::span<const CharacterImportEdit* const> edits) {
    std::map<IniKey, const CharacterImportEdit*> overwrite;
    for (const auto* edit : edits)
        overwrite.insert_or_assign(doc.field_id(edit->section, edit->key), edit);

    std::string result;
    std::size_t copied_end = 0;
    for (const auto& field : doc.fields) {
        const auto write = overwrite.find(doc.field_id(field.section, field.key));
        if (write == overwrite.end()) continue;
        const auto& value = write->second->value;
        if (value && doc.lookup(field.section, field.key) != &field) continue;
        result += bytes.substr(copied_end, field.begin - copied_end);
        if (value) {
            result += bytes.substr(field.begin, field.value_begin - field.begin);
            result += *value;
            result += bytes.substr(field.value_end, field.end - field.value_end);
        }
        copied_end = field.end;
    }
    result += bytes.substr(copied_end);
    auto section = doc.final_section;
    for (const auto& [key, edit] : overwrite) {
        if (!edit->value || doc.last.contains(key)) continue;
        if (!result.empty() && result.back() != '\n') result += '\n';
        if (!doc.flat && !iequals(section, edit->section)) {
            result += '[';
            result += edit->section;
            result += "]\n";
            section = edit->section;
        }
        result += edit->key;
        result += '=';
        result += *edit->value;
        result += '\n';
    }
    return result;
}
} // namespace

void seed_portable_options(const IniFile& source, Config& config) {
    for (const auto& section : source.sections()) {
        if (!iequals(section, "Defaults") && !iequals(section, "Options") && !iequals(section, "KeyMaps")) continue;
        for (const auto& key : source.keys(section)) {
            if (iequals(section, "KeyMaps")) {
                const auto* binding = key_binding(key);
                if (!binding || config.get(binding->old_key) || config.get(binding->numeric_key)) continue;
                for (const auto* name : {&binding->old_key, &binding->numeric_key})
                    if (auto value = source.get(section, *name)) config.set(*name, trim(*value));
            } else {
                const auto value = source.get_string(section, key);
                if (auto option = portable_option(section, key, value); option && !config.get(option->first))
                    config.set(option->first, option->second);
            }
        }
    }
}

bool valid_character_import_destination(const fs::path& path) {
    if (path.empty() || path.has_root_path()) return false;
    if (path == kCharacter || path == kLayout || path == kTrader || path == kBarter || path == kOptions ||
        path == kChat || path == kConfig || path == kPreservedShared || path == kPreservedDefault ||
        path == kPreservedDefaults)
        return true;
    const auto filename = path_utf8(path.filename());
    if (path.parent_path().empty()) return numbered_name(filename, "HB_", ".ini").has_value();
    if (path.parent_path() == fs::path("imported-settings") && filename.starts_with("source-") &&
        filename.ends_with(".ini") && filename.size() == 75)
        return std::ranges::all_of(std::string_view(filename).substr(7, 64),
                                   [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    const auto slot = numbered_name(filename, "", ".lua");
    return path.parent_path() == fs::path("socials") && slot && *slot >= 1 && *slot <= kSocialPages * kSocialButtons;
}

std::vector<fs::path> character_import_destinations(std::span<const CharacterImportInput> sources) {
    std::set<fs::path> paths;
    for (const auto& row : build_rows(sources))
        for (const auto& edit : row.edits)
            paths.insert(edit.destination);
    return {paths.begin(), paths.end()};
}

CharacterImportPlan plan_character_import(std::span<const CharacterImportInput> sources,
                                          const CharacterImportFiles& current) {
    CharacterImportPlan plan;
    if (std::ranges::any_of(sources, [](const auto& source) { return source.bytes.size() > kCharacterImportMaxBytes; })) {
        plan.error = "An INI file exceeds the import size limit.";
        return plan;
    }
    std::map<fs::path, IniDocument> files;
    for (const auto& [path, bytes] : current) {
        const auto view = bytes ? std::string_view(*bytes) : std::string_view{};
        if (path.extension() != ".lua") files.try_emplace(path, view, flat_config(path));
    }
    auto rows = build_rows(sources);
    for (auto& row : rows) {
        bool changed = false, replace = false;
        for (const auto& edit : row.edits) {
            const auto snapshots = current.find(edit.destination);
            if (snapshots == current.end() || !valid_character_import_destination(edit.destination)) {
                plan.error = "Could not read the current settings for the import preview.";
                return plan;
            }
            const auto& bytes = snapshots->second;
            if (edit.whole_file) {
                const auto filename = path_utf8(edit.destination.filename());
                changed |= bytes != edit.value;
                replace |= bytes && bytes != edit.value;
                if (bytes)
                    add_value(row.current, {}, edit.destination.extension() == ".lua"
                        ? "Scripted social (" + filename + ")" : std::format("{} ({} bytes)", row.group, bytes->size()));
                if (edit.value)
                    add_value(row.incoming, {}, std::format("{} ({} bytes)", row.group, edit.value->size()));
                continue;
            }
            const auto* before = files.at(edit.destination).lookup(edit.section, edit.key);
            const bool equal = before ? edit.value && before->value == *edit.value : !edit.value;
            changed |= !equal;
            replace |= before && !equal;
            const auto label = row.edits.size() == 1 ? std::string() : edit.key;
            if (before) add_value(row.current, label, before->value);
            if (edit.value) add_value(row.incoming, label, *edit.value);
        }
        if (!changed) row.disposition = Disposition::Match;
        else if (replace) {
            if (row.disposition == Disposition::Preserve) row.label += " (preserved value)";
            row.disposition = Disposition::Replace;
        }
    }
    plan.rows = std::move(rows);
    return plan;
}

std::optional<CharacterImportFiles> select_character_import(const CharacterImportPlan& plan,
    const CharacterImportFiles& current, std::span<const std::size_t> selected, bool authorize_replace, std::string& error) {
    error = plan.error;
    if (!error.empty()) return std::nullopt;
    std::map<fs::path, std::vector<const CharacterImportEdit*>> writes;
    for (const auto index : selected) {
        if (index >= plan.rows.size()) {
            error = "The selected settings no longer match this preview.";
            return std::nullopt;
        }
        const auto& row = plan.rows[index];
        if (row.disposition == Disposition::Replace && !authorize_replace) {
            error = "Authorize the listed replacements before importing.";
            return std::nullopt;
        }
        if (row.disposition == Disposition::Match) continue;
        for (const auto& edit : row.edits)
            writes[edit.destination].push_back(&edit);
    }

    CharacterImportFiles result;
    for (const auto& [path, edits] : writes) {
        const auto snapshot = current.find(path);
        if (snapshot == current.end() || !valid_character_import_destination(path)) {
            error = "The destination settings no longer match this preview.";
            return std::nullopt;
        }
        const auto& previous = snapshot->second;
        const auto whole = std::ranges::find_if(edits, [](const auto* edit) { return edit->whole_file; });
        const auto bytes = previous ? std::string_view(*previous) : std::string_view{};
        auto next = whole == edits.end()
            ? std::optional(merge_ini(bytes, IniDocument(bytes, flat_config(path)), edits)) : (*whole)->value;
        if (next != previous) result.emplace(path, std::move(next));
    }
    return result;
}

} // namespace hailstone::game
