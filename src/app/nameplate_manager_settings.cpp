// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy. See THIRD_PARTY.md and licenses/nameplate-manager.txt.
#include "app/nameplate_manager_settings.h"

#include "core/atomic_file.h"
#include "core/file_writer.h"
#include "core/path_utf8.h"
#include "core/ui_revision.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <locale>
#include <sstream>
#include <unordered_set>

namespace hailstone::app::nameplates {
std::string hex_encode(std::string_view text);
std::optional<std::string> hex_decode(std::string_view text);
std::optional<double> parse_profile_number(std::string_view text);
bool valid_profile_name(std::string_view name);

namespace {

enum class Kind { BOOL, NUMBER, COLOR, STRING, ENUM };
struct Definition {
    std::string_view key;
    Kind kind;
    std::string_view initial;
    double minimum, maximum;
    std::string_view choices;
};
constexpr Definition schema[] = {
#include "app/nameplate_manager_schema.inc"
};

const Definition* definition(std::string_view key) {
    static const auto index = [] {
        std::unordered_map<std::string_view, const Definition*> result;
        result.reserve(std::size(schema));
        for (const auto& item : schema) result.emplace(item.key, &item);
        return result;
    }();
    const auto it = index.find(key);
    return it == index.end() ? nullptr : it->second;
}

std::string_view take(std::string_view& input, char delimiter) {
    const auto split = input.find(delimiter);
    const auto piece = input.substr(0, split);
    input.remove_prefix(split == input.npos ? input.size() : split + 1);
    return piece;
}

template<typename T>
std::optional<T> parse_number(std::string_view text) {
    if (text.empty()) return {};
    if (text.front() == '+') text.remove_prefix(1);
    if (text.empty()) return {};
    T result{};
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), result);
    if (ec != std::errc{} || ptr != text.data() + text.size()) return {};
    return result;
}

std::string format_number(double number) {
    std::array<char, 64> text{};
    const auto result = std::to_chars(text.data(), text.data() + text.size(), number);
    return std::string(text.data(), result.ptr);
}

bool control(unsigned char c) { return c < 32 || c == 127; }

std::string clean_text(std::string_view text, std::size_t limit) {
    std::string cleaned(text.substr(0, limit));
    for (char& c : cleaned) if (control(static_cast<unsigned char>(c))) c = ' ';
    return cleaned;
}

bool matches_choice(std::string_view choices, std::string_view value) {
    while (!choices.empty()) if (take(choices, '|') == value) return true;
    return false;
}

std::optional<Rule> parse_rule(std::string_view line) {
    std::array<std::string_view, 7> fields{};
    for (auto& field : fields) field = take(line, '|');
    if (!line.empty()) return {};
    const auto name = hex_decode(fields[0]);
    const auto valid_flag = [](std::string_view flag) { return flag == "0" || flag == "1"; };
    if (!name || name->empty() || !valid_flag(fields[1]) || !valid_flag(fields[3]) || !valid_flag(fields[4])) return {};
    auto color = parse_profile_number(fields[5]), scale = parse_profile_number(fields[6]);
    if (!color || !scale) return {};
    Rule rule;
    rule.name = clean_text(*name, 80);
    if (fields[2] == "npc" || fields[2] == "player" || fields[2] == "pet") rule.kind = fields[2];
    rule.exact = fields[1] == "1";
    rule.enabled = fields[3] == "1";
    rule.hide = fields[4] == "1";
    rule.color = static_cast<std::uint32_t>(std::clamp(*color, 0.0, 16777215.0));
    rule.scale = std::clamp(*scale, 0.5, 2.0);
    return rule;
}

constexpr std::size_t max_store_bytes = (max_profiles + 1) * (max_profile_bytes + 128);
constexpr std::size_t max_legacy_lua_bytes = 1u << 20;
constexpr char native_store_name[] = "nameplates.txt";

std::filesystem::path compiled_crest_file(const std::filesystem::path& character_dir) {
    return character_dir / "plugin-config" / "crest" / "crest-settings.txt";
}

std::optional<SettingsData> read_store(std::string_view bytes, std::string_view magic) {
    if (take(bytes, '\n') != magic) return {};
    SettingsData data;
    bool found_settings = false;
    while (!bytes.empty()) {
        auto header = take(bytes, '\n');
        const auto kind = take(header, ' ');
        const auto name = kind == "profile" ? hex_decode(take(header, ' ')) : std::optional<std::string>{};
        const auto length = parse_number<std::size_t>(header);
        if (!length || *length > max_profile_bytes || *length >= bytes.size() || bytes[*length] != '\n') return {};
        auto settings = Settings::import(bytes.substr(0, *length));
        if (!settings) return {};
        bytes.remove_prefix(*length + 1);
        if (kind == "current" && !found_settings) {
            data.settings = std::move(*settings);
            found_settings = true;
        } else if (kind == "profile" && name && valid_profile_name(*name) && data.profiles.size() < max_profiles) {
            if (!data.profiles.emplace(*name, std::move(*settings)).second) return {};
        } else return {};
    }
    if (!found_settings) return {};
    return data;
}

struct PickledValue {
    bool table = false;
    std::string scalar;
    std::map<std::string, PickledValue, std::less<>> members;

    const PickledValue* field(std::string_view key) const {
        const auto match = members.find(key);
        return match == members.end() ? nullptr : &match->second;
    }

    std::string_view text(std::string_view key, std::string_view fallback = {}) const {
        const auto* node = field(key);
        return node && !node->table ? std::string_view(node->scalar) : fallback;
    }
};

// Adapted from the MIT Crest migrator. Only the bounded table and scalar format written by mq.pickle is read.
class CrestPickleReader {
public:
    explicit CrestPickleReader(std::string_view bytes) : input_(bytes) {}

    std::optional<PickledValue> read() {
        if (!consume("return")) return {};
        auto root = value(0);
        space();
        if (!root || !root->table || !input_.empty()) return {};
        return root;
    }

private:
    std::string_view input_;
    std::size_t nodes_ = 0;

    static bool digit(char ch) { return ch >= '0' && ch <= '9'; }

    void space() {
        const auto next = input_.find_first_not_of(" \t\r\n");
        input_.remove_prefix(next == input_.npos ? input_.size() : next);
    }

    bool consume(std::string_view token) {
        space();
        if (!input_.starts_with(token)) return false;
        input_.remove_prefix(token.size());
        return true;
    }

    std::optional<std::string> quoted() {
        if (!consume("\"")) return {};
        std::string result;
        while (!input_.empty()) {
            char ch = input_.front();
            input_.remove_prefix(1);
            if (ch == '"') return result;
            if (ch != '\\') {
                result.push_back(ch);
                continue;
            }
            if (input_.empty()) return {};
            ch = input_.front();
            input_.remove_prefix(1);
            if (digit(ch)) {
                unsigned byte = static_cast<unsigned>(ch - '0');
                for (int n = 1; n < 3 && !input_.empty() && digit(input_.front()); ++n) {
                    byte = byte * 10 + static_cast<unsigned>(input_.front() - '0');
                    input_.remove_prefix(1);
                }
                if (byte > 255) return {};
                result.push_back(static_cast<char>(byte));
            } else if (ch == 'x' && input_.size() >= 2) {
                const auto byte = hex_decode(input_.substr(0, 2));
                if (!byte) return {};
                result += *byte;
                input_.remove_prefix(2);
            } else if (ch == 'n' || ch == '\n') result.push_back('\n');
            else if (ch == 'r') result.push_back('\r');
            else if (ch == 't') result.push_back('\t');
            else if (ch == '\\' || ch == '"') result.push_back(ch);
            else return {};
        }
        return {};
    }

    std::optional<PickledValue> value(unsigned depth) {
        if (++nodes_ > 16384 || depth > 6) return {};
        PickledValue result;
        if (consume("{")) {
            result.table = true;
            while (!consume("}")) {
                if (!consume("[")) return {};
                auto key = quoted();
                if (!key) {
                    std::size_t digits = 0;
                    while (digits < input_.size() && digit(input_[digits])) ++digits;
                    if (!digits) return {};
                    key = input_.substr(0, digits);
                    input_.remove_prefix(digits);
                }
                if (!consume("]") || !consume("=")) return {};
                auto child = value(depth + 1);
                if (!child || !result.members.emplace(std::move(*key), std::move(*child)).second) return {};
                if (!consume(",")) {
                    if (!consume("}")) return {};
                    break;
                }
            }
            return result;
        }
        if (input_.starts_with('"')) {
            auto text = quoted();
            if (!text) return {};
            result.scalar = std::move(*text);
        } else {
            const auto token = input_.substr(0, input_.find_first_of(" \t\r\n,}"));
            if (token.empty() || (token != "true" && token != "false" && token != "nil" &&
                                  !parse_profile_number(token))) return {};
            result.scalar = token;
            input_.remove_prefix(token.size());
        }
        return result;
    }
};

Settings pickle_settings(const PickledValue& table) {
    Settings settings;
    settings.set("enabled", true); // Crest enabled replacement by default.
    for (const auto& [key, entry] : table.members)
        if (key != "rules" && !entry.table) settings.set_text(key, entry.scalar);
    const auto* rules = table.field("rules");
    if (!rules) return settings;
    auto text = settings.export_text();
    for (std::size_t index = 1; index <= max_rules; ++index) {
        const auto* rule = rules->field(std::to_string(index));
        if (!rule || rule->text("name").empty()) continue;
        const auto flag = [&](std::string_view key, bool fallback = false) {
            return rule->text(key, fallback ? "true" : "false") == "true" ? '1' : '0';
        };
        std::string record = "rule|" + hex_encode(rule->text("name")) + '|' + flag("exact") + '|';
        record += rule->text("kind", "any");
        record += '|';
        record += flag("enabled", true);
        record += '|';
        record += flag("hide");
        record += '|';
        record += rule->text("color", "15053908");
        record += '|';
        record += rule->text("scale", "1");
        if (parse_rule(std::string_view(record).substr(5))) text += '\n' + record;
    }
    return Settings::import(text).value_or(std::move(settings));
}

std::optional<SettingsData> read_crest_pickle(std::string_view text) {
    const auto root = CrestPickleReader(text).read();
    if (!root) return {};
    const auto* settings = root->field("settings");
    if (!settings || !settings->table) return {};
    SettingsData result;
    result.settings = pickle_settings(*settings);
    if (const auto* profiles = root->field("profiles")) {
        for (const auto& [name, profile] : profiles->members) {
            if (result.profiles.size() >= max_profiles) break;
            if (valid_profile_name(name) && profile.table) result.profiles.emplace(name, pickle_settings(profile));
        }
    }
    return result;
}

bool store_absent(const std::filesystem::path& path, std::error_code& error) {
    if (path.empty()) return true;
    const auto status = std::filesystem::symlink_status(path, error);
    return status.type() == std::filesystem::file_type::not_found || error == std::errc::no_such_file_or_directory;
}

struct StoreRead {
    bool present = false;
    std::optional<SettingsData> data;
};

// An absent path permits migration. An existing but unreadable or unrecognized store retains precedence.
template<typename Parse>
StoreRead load_if_present(const std::filesystem::path& path, std::size_t limit, const Parse& parse) {
    if (path.empty()) return {};
    const auto decode = [&](const std::string& bytes) -> std::optional<SettingsData> {
        if (bytes.size() <= limit) return parse(bytes);
        return {};
    };
    if (const auto queued = core::file_writer().queued_text(path)) return {true, decode(*queued)};
    std::error_code error;
    if (store_absent(path, error)) return {};
    if (error) return {true, std::nullopt};
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > limit) return {true, std::nullopt};
    const auto bytes = read_text_file(path);
    return {true, bytes ? decode(*bytes) : std::nullopt};
}

} // namespace

// The migration and decoder fuzz tests both call this in-memory entry point.
std::optional<SettingsData> decode_legacy_crest_lua(std::string_view text) {
    if (text.size() > max_legacy_lua_bytes) return {};
    return read_crest_pickle(text);
}

namespace {

std::optional<SettingsData> read_settings(const std::filesystem::path& file, const std::filesystem::path& legacy_lua) {
    auto native = load_if_present(file, max_store_bytes, [](std::string_view bytes) {
        return read_store(bytes, "NAMEPLATESTORE1");
    });
    if (native.present) return std::move(native.data);
    auto compiled = load_if_present(compiled_crest_file(file.parent_path()), max_store_bytes, [](std::string_view bytes) {
        return read_store(bytes, "CRESTSTORE1");
    });
    if (compiled.present) return std::move(compiled.data);
    return load_if_present(legacy_lua, max_legacy_lua_bytes, decode_legacy_crest_lua).data;
}

} // namespace

std::optional<double> parse_profile_number(std::string_view text) {
    // Older Apple libc++ toolchains provide only integral from_chars.
    std::istringstream input{std::string(text)};
    input.imbue(std::locale::classic());
    double value{};
    if (!(input >> std::noskipws >> value) || !input.eof() || !std::isfinite(value)) return {};
    return value;
}

std::string hex_encode(std::string_view text) {
    constexpr std::string_view alphabet = "0123456789abcdef";
    std::string result;
    result.reserve(text.size() * 2);
    for (unsigned char byte : text) {
        result.push_back(alphabet[byte >> 4]);
        result.push_back(alphabet[byte & 15]);
    }
    return result;
}

std::optional<std::string> hex_decode(std::string_view text) {
    if (text.size() % 2 != 0) return {};
    std::string result;
    result.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        unsigned value{};
        const auto [end, ec] = std::from_chars(text.data() + i, text.data() + i + 2, value, 16);
        if (ec != std::errc{} || end != text.data() + i + 2) return {};
        result.push_back(static_cast<char>(value));
    }
    return result;
}

bool valid_profile_name(std::string_view name) {
    return !name.empty() && name.size() <= 32 &&
           std::none_of(name.begin(), name.end(), [](unsigned char c) { return control(c); });
}

Settings::Settings() {
    values_.reserve(std::size(schema));
    for (const auto& field : schema) {
        if (field.kind == Kind::BOOL) values_.emplace(field.key, field.initial == "true");
        else if (field.kind == Kind::NUMBER || field.kind == Kind::COLOR)
            values_.emplace(field.key, parse_profile_number(field.initial).value());
        else values_.emplace(field.key, std::string(field.initial));
    }
}

bool Settings::boolean(std::string_view key) const {
    const auto it = values_.find(key);
    const auto* value = it == values_.end() ? nullptr : std::get_if<bool>(&it->second);
    return value && *value;
}

double Settings::number(std::string_view key) const {
    const auto it = values_.find(key);
    const auto* value = it == values_.end() ? nullptr : std::get_if<double>(&it->second);
    return value ? *value : 0;
}

std::string_view Settings::text(std::string_view key) const {
    const auto it = values_.find(key);
    const auto* value = it == values_.end() ? nullptr : std::get_if<std::string>(&it->second);
    return value ? std::string_view(*value) : std::string_view{};
}

bool Settings::set(std::string_view key, bool value) {
    const auto it = values_.find(key);
    if (it == values_.end() || !std::holds_alternative<bool>(it->second)) return false;
    it->second = value;
    return true;
}

bool Settings::set_text(std::string_view key, std::string_view value) {
    const auto* field = definition(key);
    if (!field) return false;
    switch (field->kind) {
    case Kind::BOOL:
        return (value == "true" || value == "false") && set(key, value == "true");
    case Kind::NUMBER:
    case Kind::COLOR: {
        const auto number = parse_profile_number(value);
        if (!number) return false;
        const double clipped = std::clamp(*number, field->minimum, field->maximum);
        values_.at(key) = field->kind == Kind::COLOR ? std::floor(clipped) : clipped;
        return true;
    }
    case Kind::STRING:
        values_.at(key) = clean_text(value, static_cast<std::size_t>(field->maximum));
        return true;
    case Kind::ENUM:
        if (!matches_choice(field->choices, value)) return false;
        values_.at(key) = std::string(value);
        return true;
    }
    return false;
}

std::optional<Settings> Settings::import(std::string_view input) {
    if (input.size() > max_profile_bytes) return {};
    auto header = take(input, '\n');
    if (header.ends_with('\r')) header.remove_suffix(1);
    if (header != "NAMEPLATES1" && header != "CREST1") return {};
    Settings result;
    if (header == "CREST1") result.set("enabled", true);
    std::unordered_set<std::string_view> seen;
    std::size_t lines = 1;
    while (!input.empty()) {
        if (++lines > 512) return {};
        auto line = take(input, '\n');
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.empty()) continue;
        if (line.starts_with("rule|")) {
            auto rule = parse_rule(line.substr(5));
            if (!rule || result.rules_.size() >= max_rules) return {};
            rule->folded_name = rule->name;
            std::transform(rule->folded_name.begin(), rule->folded_name.end(), rule->folded_name.begin(), lowercase_ascii);
            result.rules_.push_back(std::move(*rule));
        } else {
            if (line.find('=') == line.npos) return {};
            auto key = take(line, '=');
            const auto* field = definition(key);
            if (!field || !seen.insert(field->key).second) return {};
            if (field->kind == Kind::STRING) {
                const auto decoded = hex_decode(line);
                if (!decoded || !result.set_text(field->key, *decoded)) return {};
            } else if (!result.set_text(field->key, line)) return {};
        }
    }
    return result;
}

std::string Settings::export_text() const {
    std::string result = "NAMEPLATES1";
    for (const auto& field : schema) {
        result += '\n';
        result += field.key;
        result += '=';
        if (field.kind == Kind::BOOL) result += boolean(field.key) ? "true" : "false";
        else if (field.kind == Kind::NUMBER || field.kind == Kind::COLOR) result += format_number(number(field.key));
        else if (field.kind == Kind::STRING) result += hex_encode(text(field.key));
        else result += text(field.key);
    }
    for (const auto& rule : rules_) {
        result += "\nrule|" + hex_encode(rule.name) + (rule.exact ? "|1|" : "|0|") + rule.kind;
        result += rule.enabled ? "|1" : "|0";
        result += rule.hide ? "|1|" : "|0|";
        result += std::to_string(rule.color) + "|" + format_number(rule.scale);
    }
    return result;
}


std::filesystem::path legacy_crest_lua_path(const std::filesystem::path& data_dir, std::string_view world_host,
                                          std::string_view world_name, std::string_view character) {
    if (data_dir.empty() || world_host.empty() || character.empty()) return {};
    return data_dir / "scripts" / "config" / "crest" / "crest" / "characters" /
           (hex_encode(world_host) + '_' + hex_encode(world_name)) / (hex_encode(character) + ".lua");
}

void Store::open(const std::filesystem::path& character_dir, const std::filesystem::path& legacy_lua) {
    const auto file = character_dir.empty() ? std::filesystem::path{} : character_dir / native_store_name;
    if (file == file_) return;
    file_ = file;
    legacy_lua_ = legacy_lua;
    loading_ = {};
    data_ = {};
    enabled_ = false;
    text_ = data_.settings.export_text();
    ++revision_;
    if (file.empty()) return;
    loading_ = core::file_writer().read([file, legacy_lua] {
        if (auto data = read_settings(file, legacy_lua)) return std::move(*data);
        return SettingsData{};
    });
}

void Store::poll() {
    using namespace std::chrono_literals;
    if (!loading_.valid() || loading_.wait_for(0s) != std::future_status::ready) return;
    data_ = loading_.get();
    enabled_ = data_.settings.boolean("enabled");
    text_ = data_.settings.export_text();
    ++revision_;
    core::ui_revision::bump(core::ui_revision::Source::Ui);
}

bool Store::is_other_character(const std::filesystem::path& character_dir) const {
    if (file_.empty() || character_dir.empty() || character_dir == file_.parent_path()) return false;
    std::error_code error;
    return !std::filesystem::equivalent(character_dir, file_.parent_path(), error);
}

std::filesystem::path Store::legacy_copy_source(const std::filesystem::path& character_dir) const {
    // The archive directory encodes the raw world host and name, which are only known for this world.
    if (legacy_lua_.empty() || character_dir.parent_path() != file_.parent_path().parent_path()) return {};
    return legacy_lua_.parent_path() / (hex_encode(path_utf8(character_dir.filename())) + ".lua");
}

bool Store::has_saved_layout(const std::filesystem::path& character_dir) const {
    const auto store_exists = [](const std::filesystem::path& path) {
        std::error_code error;
        return !store_absent(path, error);
    };
    return is_other_character(character_dir) &&
           (store_exists(character_dir / native_store_name) || store_exists(compiled_crest_file(character_dir)) ||
            store_exists(legacy_copy_source(character_dir)));
}

bool Store::copy_from(const std::filesystem::path& character_dir) {
    if (!is_other_character(character_dir)) return false;
    auto data = read_settings(character_dir / native_store_name, legacy_copy_source(character_dir));
    if (!data || !save(std::move(*data), true)) return false;
    core::ui_revision::bump(core::ui_revision::Source::Ui);
    return true;
}

bool Store::save(SettingsData data, bool replace_pending_load) {
    if (!replace_pending_load && !ready()) return false;
    auto text = data.settings.export_text();
    if (!file_.empty()) {
        std::string bytes = "NAMEPLATESTORE1\n";
        const auto append = [&](const std::string& line, const std::string& profile) {
            bytes += line + ' ' + std::to_string(profile.size()) + '\n' + profile + '\n';
        };
        append("current", text);
        for (const auto& [name, profile] : data.profiles)
            append("profile " + hex_encode(name), profile.export_text());
        // Apply and profile actions report a failed write while leaving the last saved layout active.
        if (!core::file_writer().replace_now(file_, std::move(bytes))) return false;
    }
    // A full copy can supersede first-entry loading. Discard its result only after the copy is saved.
    loading_ = {};
    data_ = std::move(data);
    enabled_ = data_.settings.boolean("enabled");
    text_ = std::move(text);
    ++revision_;
    return true;
}

bool Store::apply(std::string_view text) {
    auto settings = Settings::import(text);
    return settings && save({std::move(*settings), data_.profiles});
}

bool Store::save_profile(std::string_view name, std::string_view text) {
    if (!valid_profile_name(name) || (data_.profiles.size() >= max_profiles && !data_.profiles.contains(name)))
        return false;
    auto settings = Settings::import(text);
    if (!settings) return false;
    auto data = data_;
    data.profiles.insert_or_assign(std::string(name), std::move(*settings));
    return save(std::move(data));
}

bool Store::delete_profile(std::string_view name) {
    if (!data_.profiles.contains(name)) return false;
    auto data = data_;
    data.profiles.erase(std::string(name));
    return save(std::move(data));
}

bool Store::rename_profile(std::string_view name, std::string_view replacement) {
    if (!valid_profile_name(replacement) || !data_.profiles.contains(name) || data_.profiles.contains(replacement))
        return false;
    auto data = data_;
    auto node = data.profiles.extract(data.profiles.find(name));
    node.key() = replacement;
    data.profiles.insert(std::move(node));
    return save(std::move(data));
}

} // namespace hailstone::app::nameplates
