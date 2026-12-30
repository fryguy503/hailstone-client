#include "app/settings_profile_store.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <span>
#include <stdexcept>
#include <system_error>
#include <utility>

#include <zlib.h>

#include "app/settings_profile_fields.h"
#include "core/ascii_case.h"
#include "core/atomic_file.h"
#include "core/byte_io.h"
#include "core/file_writer.h"
#include "core/sha256.h"
#include "core/windows_names.h"
#include "platform/read_only_directory.h"
#include "ui/layout_profile.h"

namespace hailstone::app {
namespace {

namespace fs = std::filesystem;
using Directory = platform::ReadOnlyDirectory;

constexpr std::size_t kMaxBytes = 2 * 1024 * 1024;
constexpr std::size_t kMaxFields = 8192;
constexpr std::size_t kMaxValue = 4096; // a complete social includes its five escaped lines
constexpr std::size_t kMaxGroups = 64;
constexpr std::string_view kProfile = "HSP1";
constexpr std::string_view kPreferences = "HSG1";
constexpr std::string_view kCode = "HSP1:";
constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string folded(std::string_view name) {
    std::string out(name);
    for (char& c : out) c = ascii_lower(c);
    return out;
}

fs::path filename(std::string_view name) { return "profile-" + folded(name) + ".hsprofile"; }

bool identifier(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '.' || c == '_' || c == '-';
}

// Version, length-prefixed strings and counted lists, then CRC-32. All lengths and counts are LE u32.
// Read raw bytes instead of fixed_string so embedded NULs cannot hide a suffix from validation.
void put(ByteWriter& w, std::string_view text) {
    w.le(static_cast<std::uint32_t>(text.size()));
    w.fixed_string(text, text.size());
}

std::string get(ByteReader& r, std::size_t limit) {
    const auto length = r.le<std::uint32_t>();
    if (length > limit) throw std::out_of_range("oversized profile field");
    const auto data = r.bytes(length);
    return {reinterpret_cast<const char*>(data.data()), data.size()};
}

std::uint32_t checksum(std::span<const std::byte> data) {
    return static_cast<std::uint32_t>(::crc32(0, reinterpret_cast<const Bytef*>(data.data()),
                                               static_cast<uInt>(data.size())));
}

std::string finish(ByteWriter& w) {
    w.le(checksum(w.data()));
    return {reinterpret_cast<const char*>(w.data().data()), w.size()};
}

ByteReader body(std::string_view bytes, std::string_view version) {
    if (bytes.size() > kMaxBytes || bytes.size() < version.size() + 4 || !bytes.starts_with(version))
        throw std::out_of_range("bad profile header");
    ByteReader r(bytes.data(), bytes.size());
    const auto contents = r.bytes(bytes.size() - 4);
    if (r.le<std::uint32_t>() != checksum(contents)) throw std::out_of_range("bad profile checksum");
    return ByteReader(contents.subspan(version.size()));
}

bool valid(const SettingsProfile& p, bool portable) {
    if (!ui::valid_layout_profile_name(p.name) || p.pack.empty() || p.pack.size() > 128 ||
        !std::ranges::all_of(p.pack, identifier) || is_windows_aliased_part(p.pack) ||
        p.fields.empty() || p.fields.size() > kMaxFields) return false;
    std::size_t size = kProfile.size() + 16 + p.name.size() + p.pack.size();
    std::set<std::string> seen;
    for (const auto& f : p.fields) {
        if (f.group >= ProfileGroup::Count || f.section.size() > 96 || f.key.size() > 128 || f.value.size() > kMaxValue ||
            !valid_profile_field(f, portable) || !seen.insert(profile_field_id(f)).second) return false;
        size += 13 + f.section.size() + f.key.size() + f.value.size();
        if (size > kMaxBytes) return false;
    }
    return true;
}

std::string serialize(const SettingsProfile& p, bool portable) {
    if (!valid(p, portable)) return {};
    ByteWriter w;
    w.fixed_string(kProfile, kProfile.size());
    put(w, p.name);
    put(w, p.pack);
    w.le(static_cast<std::uint32_t>(p.fields.size()));
    for (const auto& f : p.fields) {
        w.le(static_cast<std::uint8_t>(f.group));
        put(w, f.section);
        put(w, f.key);
        put(w, f.value);
    }
    return finish(w);
}

std::optional<SettingsProfile> parse(std::string_view bytes, bool portable) {
    try {
        auto r = body(bytes, kProfile);
        SettingsProfile p;
        p.name = get(r, 48);
        p.pack = get(r, 128);
        const auto count = r.le<std::uint32_t>();
        if (count > kMaxFields || count > r.remaining() / 13) return {};
        p.fields.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            auto& f = p.fields.emplace_back();
            f.group = static_cast<ProfileGroup>(r.le<std::uint8_t>());
            f.section = get(r, 96);
            f.key = get(r, 128);
            f.value = get(r, kMaxValue);
        }
        if (r.empty() && valid(p, portable)) return p;
    } catch (const std::out_of_range&) {}
    return {};
}

bool valid_id(std::string_view id) {
    // profile_field_id: group/section/key. The section may be empty for a top-level setting.
    static_assert(static_cast<int>(ProfileGroup::Count) <= 10);
    if (id.size() < 4 || id[0] < '0' || id[0] - '0' >= static_cast<int>(ProfileGroup::Count) || id[1] != '/')
        return false;
    const auto slash = id.find('/', 2);
    if (slash == id.npos || slash - 2 > 96 || slash + 1 == id.size() || id.size() - slash - 1 > 128) return false;
    return std::ranges::all_of(id.substr(2, slash - 2), identifier) &&
           std::ranges::all_of(id.substr(slash + 1), [](char c) { return identifier(c) || c == ':'; });
}

bool valid(const ProfilePreferences& prefs) {
    if (prefs.groups.size() > kMaxGroups || prefs.rules.size() > static_cast<std::size_t>(ProfileEvent::Count))
        return false;
    std::size_t size = kPreferences.size() + 12;
    const auto selection = [&](const ProfileSelection& ids) {
        if (ids.empty() || ids.size() > kMaxFields) return false;
        std::set<std::string_view> seen;
        size += 4;
        for (const auto& id : ids) {
            if (!valid_id(id) || !seen.insert(id).second) return false;
            size += 4 + id.size();
            if (size > kMaxBytes) return false;
        }
        return true;
    };
    std::set<std::string> names;
    for (const auto& g : prefs.groups) {
        if (!ui::valid_layout_profile_name(g.name) || !names.insert(folded(g.name)).second) return false;
        size += 4 + g.name.size();
        if (!selection(g.ids)) return false;
    }
    std::set<ProfileEvent> events;
    for (const auto& rule : prefs.rules) {
        if (rule.event >= ProfileEvent::Count || !events.insert(rule.event).second ||
            rule.mode > ProfileMode::Automatic || !ui::valid_layout_profile_name(rule.profile) ||
            !parse_sha256(rule.revision)) return false;
        size += 10 + rule.profile.size() + rule.revision.size();
        if (!selection(rule.ids)) return false;
    }
    return true;
}

std::string serialize(const ProfilePreferences& prefs) {
    if (!valid(prefs)) return {};
    ByteWriter w;
    w.fixed_string(kPreferences, kPreferences.size());
    const auto selection = [&](const ProfileSelection& ids) {
        w.le(static_cast<std::uint32_t>(ids.size()));
        for (const auto& id : ids) put(w, id);
    };
    w.le(static_cast<std::uint32_t>(prefs.groups.size()));
    for (const auto& g : prefs.groups) {
        put(w, g.name);
        selection(g.ids);
    }
    w.le(static_cast<std::uint32_t>(prefs.rules.size()));
    for (const auto& rule : prefs.rules) {
        w.le(static_cast<std::uint8_t>(rule.event));
        w.le(static_cast<std::uint8_t>(rule.mode));
        put(w, rule.profile);
        put(w, rule.revision);
        selection(rule.ids);
    }
    return finish(w);
}

std::optional<ProfilePreferences> preferences(std::string_view bytes) {
    try {
        auto r = body(bytes, kPreferences);
        ProfilePreferences prefs;
        const auto selection = [&](ProfileSelection& ids) {
            const auto count = r.le<std::uint32_t>();
            if (!count || count > kMaxFields || count > r.remaining() / 8) return false;
            ids.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                ids.push_back(get(r, 228));
                if (ids.back().size() < 4) return false;
            }
            return true;
        };
        const auto groups = r.le<std::uint32_t>();
        if (groups > kMaxGroups) return {};
        for (std::uint32_t i = 0; i < groups; ++i) {
            auto& g = prefs.groups.emplace_back();
            g.name = get(r, 48);
            if (!selection(g.ids)) return {};
        }
        const auto rules = r.le<std::uint32_t>();
        if (rules > static_cast<std::uint32_t>(ProfileEvent::Count)) return {};
        for (std::uint32_t i = 0; i < rules; ++i) {
            auto& rule = prefs.rules.emplace_back();
            rule.event = static_cast<ProfileEvent>(r.le<std::uint8_t>());
            rule.mode = static_cast<ProfileMode>(r.le<std::uint8_t>());
            rule.profile = get(r, 48);
            rule.revision = get(r, 64);
            if (!selection(rule.ids)) return {};
        }
        if (r.empty() && valid(prefs)) return prefs;
    } catch (const std::out_of_range&) {}
    return {};
}

// Share one zlib stream in unpadded base64url. Ignoring extra bytes or leftover bits would let two
// different codes appear to contain the same settings, or hide a second payload after the first one.
std::string base64(std::span<const Bytef> bytes) {
    std::string code(kCode);
    code.reserve(kCode.size() + (bytes.size() * 4 + 2) / 3);
    std::uint32_t word = 0;
    int bits = 0;
    for (const auto b : bytes) {
        word = (word << 8) | b;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            code += kAlphabet[(word >> bits) & 63];
        }
    }
    if (bits) code += kAlphabet[(word << (6 - bits)) & 63];
    return code;
}

std::optional<SettingsProfile> unpack(std::string_view code) {
    if (code.size() > kMaxSettingsProfileCode || !code.starts_with(kCode)) return {};
    code.remove_prefix(kCode.size());
    if (code.empty() || code.size() % 4 == 1) return {};
    std::vector<Bytef> packed;
    packed.reserve(code.size() * 3 / 4);
    std::uint32_t word = 0;
    int bits = 0;
    for (char c : code) {
        const auto pos = kAlphabet.find(c);
        if (pos == kAlphabet.npos) return {};
        word = (word << 6) | static_cast<std::uint32_t>(pos);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            packed.push_back(static_cast<Bytef>(word >> bits));
        }
    }
    if (word & ((1u << bits) - 1)) return {};
    std::string data(kMaxBytes + 1, '\0');
    z_stream stream{};
    stream.next_in = packed.data();
    stream.avail_in = static_cast<uInt>(packed.size());
    stream.next_out = reinterpret_cast<Bytef*>(data.data());
    stream.avail_out = static_cast<uInt>(data.size());
    if (inflateInit(&stream) != Z_OK) return {};
    const int result = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);
    if (result != Z_STREAM_END || stream.avail_in || stream.total_out > kMaxBytes) return {};
    data.resize(stream.total_out);
    return parse(data, true);
}

bool missing(const fs::path& path) {
    std::error_code ec;
    const auto type = fs::symlink_status(path, ec).type();
    return ec == std::errc::no_such_file_or_directory || (!ec && type == fs::file_type::not_found);
}

// As for character import, hold the path through the operation and refuse links in the chain.
std::optional<Directory> open_dir(const fs::path& path, bool create = false) {
    if (!path.is_absolute()) return {};
    auto current = path.root_path();
    auto dir = Directory::open(current, Directory::Sharing::Writes);
    if (!dir) return {};
    for (const auto& part : path.relative_path()) {
        current /= part;
        auto child = dir->child(part);
        if (!child && create && missing(current)) {
            std::error_code ec;
            fs::create_directory(current, ec);
            if (ec) return {};
            child = dir->child(part);
        }
        if (!child) return {};
        dir = std::move(child);
    }
    return dir;
}

std::optional<SettingsProfile> read(const Directory& dir, const fs::path& path) {
    core::file_writer().settle(path);
    const auto bytes = dir.read(path.filename(), kMaxBytes);
    if (!bytes) return {};
    auto profile = parse(*bytes, false);
    if (!profile || filename(profile->name) != path.filename()) return {};
    return profile;
}

} // namespace

std::vector<std::string> list_settings_profiles(const fs::path& dir) {
    std::vector<std::string> names;
    const auto folder = open_dir(dir);
    if (!folder) return names;
    const auto entries = folder->list(4096);
    if (!entries) return names;
    for (const auto& entry : *entries) {
        if (entry.type != Directory::EntryType::File || entry.name.extension() != ".hsprofile") continue;
        if (auto p = read(*folder, dir / entry.name)) names.push_back(std::move(p->name));
    }
    std::ranges::sort(names, {}, folded);
    return names;
}

std::optional<SettingsProfile> read_settings_profile(const fs::path& dir, std::string_view name, std::string& error) {
    error.clear();
    if (ui::valid_layout_profile_name(name))
        if (const auto folder = open_dir(dir))
            if (auto p = read(*folder, dir / filename(name))) return p;
    error = "The settings profile is missing, invalid or unreadable.";
    return {};
}

bool save_settings_profile(const fs::path& dir, const SettingsProfile& p, bool overwrite, std::string& error) {
    error.clear();
    const auto data = serialize(p, false);
    if (data.empty()) {
        error = "Invalid profile name or settings, or too many settings.";
        return false;
    }
    const auto folder = open_dir(dir, true);
    const auto path = dir / filename(p.name);
    if (folder) {
        if (overwrite) {
            if ((missing(path) || read(*folder, path)) && write_file_atomic(path, data)) return true;
        } else {
            const auto result = create_file_atomic(path, data);
            if (result == AtomicCreate::Created) return true;
            if (result == AtomicCreate::Exists) {
                error = "A profile with that name already exists.";
                return false;
            }
        }
    }
    error = "Could not save the settings profile.";
    return false;
}

bool remove_settings_profile(const fs::path& dir, std::string_view name, std::string& error) {
    error.clear();
    if (ui::valid_layout_profile_name(name)) {
        const auto folder = open_dir(dir);
        const auto path = dir / filename(name);
        std::error_code ec;
        if (folder && read(*folder, path) && fs::remove(path, ec)) return true;
    }
    error = "Could not remove the settings profile.";
    return false;
}

std::string settings_profile_revision(const SettingsProfile& p) {
    const auto data = serialize(p, false);
    return data.empty() ? std::string{} : to_hex(sha256(data));
}

std::string encode_settings_profile(const SettingsProfile& p, std::string& error) {
    error.clear();
    const auto data = serialize(p, true);
    if (data.empty()) {
        error = "This selection contains invalid or local-only settings.";
        return {};
    }
    std::vector<Bytef> packed((kMaxSettingsProfileCode - kCode.size()) * 3 / 4);
    auto length = static_cast<uLongf>(packed.size());
    if (compress2(packed.data(), &length, reinterpret_cast<const Bytef*>(data.data()),
                  static_cast<uLong>(data.size()), Z_BEST_COMPRESSION) != Z_OK) {
        error = "The share code is too long. Select fewer settings.";
        return {};
    }
    return base64(std::span(packed).first(length));
}

std::optional<SettingsProfile> decode_settings_profile(std::string_view code, std::string& error) {
    error.clear();
    auto p = unpack(code);
    if (!p) error = "Invalid, damaged or unsupported settings profile code.";
    return p;
}

bool load_profile_preferences(const fs::path& file, ProfilePreferences& out, std::string& error) {
    out = {};
    error.clear();
    core::file_writer().settle(file);
    if (file.is_absolute() && !file.filename().empty() && missing(file)) return true;
    if (const auto dir = open_dir(file.parent_path())) {
        const auto bytes = dir->read(file.filename(), kMaxBytes);
        if (bytes) {
            if (auto prefs = preferences(*bytes)) {
                out = std::move(*prefs);
                return true;
            }
        }
    }
    error = "Could not read quick groups and triggers. No rules are active.";
    return false;
}

bool save_profile_preferences(const fs::path& file, const ProfilePreferences& prefs, std::string& error) {
    error.clear();
    const auto data = serialize(prefs);
    if (data.empty()) {
        error = "Invalid quick group or trigger. Use a unique name and one trigger per event.";
        return false;
    }
    const auto dir = open_dir(file.parent_path(), true);
    if (dir && !file.filename().empty() && (missing(file) || dir->read(file.filename(), kMaxBytes)) &&
        write_file_atomic(file, data)) return true;
    error = "Could not save quick groups and triggers.";
    return false;
}

} // namespace hailstone::app
