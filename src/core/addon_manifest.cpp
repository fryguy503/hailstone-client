#include "core/addon_manifest.h"

#include <algorithm>
#include <charconv>
#include <set>

#include "core/addon_source.h"
#include "core/ascii_case.h"
#include "core/update_manifest.h"

namespace hailstone {

namespace {

constexpr std::size_t kMaxManifest = 64 * 1024;
constexpr std::size_t kMaxPackages = 32;
constexpr std::size_t kMaxText = 200;
// The same value-size bound as server management. Leave room for the package records and signature in the manifest.
constexpr std::size_t kMaxTloList = 8192;
constexpr std::string_view kTloSeparators = ", \t";

struct TloNameLess {
    bool operator()(std::string_view a, std::string_view b) const { return icompare(a, b) < 0; }
};

bool addon_tlo_name_ok(std::string_view name) {
    const auto identifier = [](char c) {
        c = ascii_lower(c);
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    };
    return !name.empty() && identifier(name.front()) &&
           std::all_of(name.begin() + 1, name.end(), [&](char c) { return identifier(c) || c == '-'; });
}

std::vector<std::string_view> fields(std::string_view line) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        std::size_t j = i;
        while (j < line.size() && line[j] != ' ' && line[j] != '\t') ++j;
        if (j > i) out.push_back(line.substr(i, j - i));
        i = j;
    }
    return out;
}

// The rest of the line after its record's word, trimmed.
std::string_view rest_of(std::string_view line, std::string_view word) {
    std::string_view r = line.substr(line.find(word) + word.size());
    while (!r.empty() && (r.front() == ' ' || r.front() == '\t')) r.remove_prefix(1);
    while (!r.empty() && (r.back() == ' ' || r.back() == '\t')) r.remove_suffix(1);
    return r;
}

// Text to show the player: printable, no control characters, at most kMaxText bytes.
bool shown_text(std::string_view s) {
    if (s.empty() || s.size() > kMaxText) return false;
    for (char c : s)
        if (static_cast<unsigned char>(c) < ' ' || c == 0x7f) return false;
    return true;
}

bool platform_word(std::string_view s) {
    if (s.empty() || s.size() > 32) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    return true;
}

// A release asset's or a repository file's name: no folders, nothing a URL or a path could misread.
bool file_name(std::string_view s) {
    if (s.empty() || s.size() > 200 || s[0] == '.') return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
              c == '.'))
            return false;
    return true;
}

bool package_file(std::string_view s) {
    if (s.size() > 500) return false;
    if (s.substr(0, 8) == "https://") {
        for (char c : s)
            if (static_cast<unsigned char>(c) <= ' ' || c == 0x7f || c == '\\') return false;
        return addon_download_allowed(s);
    }
    return file_name(s);
}

bool web_address(std::string_view s) {
    if (s.size() > 500) return false;
    if (s.substr(0, 8) != "https://" && s.substr(0, 7) != "http://") return false;
    for (char c : s)
        if (static_cast<unsigned char>(c) <= ' ' || c == 0x7f) return false;
    return true;
}

bool cap_word(std::string_view s) {
    if (s.empty() || s.size() > 16) return false;
    for (char c : s)
        if (!(c >= 'a' && c <= 'z')) return false;
    return true;
}

std::nullopt_t fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return std::nullopt;
}

} // namespace

std::optional<std::vector<std::string>> parse_addon_tlo_list(std::string_view text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos) return std::nullopt;
    text = text.substr(first, text.find_last_not_of(" \t") - first + 1);
    if (text.size() > kMaxTloList) return std::nullopt;

    std::vector<std::string> roots;
    if (iequals(text, "none")) return roots;
    std::set<std::string_view, TloNameLess> seen;
    for (auto pos = text.find_first_not_of(kTloSeparators); pos != std::string_view::npos;) {
        const auto end = text.find_first_of(kTloSeparators, pos);
        const std::string_view root = text.substr(pos, end - pos);
        if (!addon_tlo_name_ok(root) || iequals(root, "none")) return std::nullopt;
        if (seen.insert(root).second) roots.emplace_back(root);
        pos = text.find_first_not_of(kTloSeparators, end);
    }
    if (roots.empty()) return std::nullopt;
    return roots;
}

void remove_required_tlos(const std::vector<std::string>& required, std::vector<std::string>& suggested) {
    const std::set<std::string_view, TloNameLess> required_roots(required.begin(), required.end());
    std::erase_if(suggested, [&](const std::string& root) { return required_roots.contains(root); });
}

namespace {
// "managed", "native" or "managed,native", each once.
bool code_words(std::string_view what, bool& managed, bool& native) {
    managed = native = false;
    while (!what.empty()) {
        const std::size_t comma = what.find(',');
        const std::string_view w = what.substr(0, comma);
        what = comma == std::string_view::npos ? std::string_view() : what.substr(comma + 1);
        if (w == "managed" && !managed) managed = true;
        else if (w == "native" && !native) native = true;
        else return false;
    }
    return managed || native;
}

// "runtime/mono": 1 to 3 parts, each a name an add-on could have.
bool bundle_folder_ok(std::string_view folder) {
    int parts = 0;
    while (true) {
        const std::size_t slash = folder.find('/');
        if (!addon_name_ok(folder.substr(0, slash)) || ++parts > 3) return false;
        if (slash == std::string_view::npos) return true;
        folder.remove_prefix(slash + 1);
    }
}

// Whether `path` is `folder` or lies in it, in any case.
bool within_folder(std::string_view path, std::string_view folder) {
    return path.size() >= folder.size() && iequals(path.substr(0, folder.size()), folder) &&
           (path.size() == folder.size() || path[folder.size()] == '/');
}
} // namespace

std::optional<AddonHostSlot> parse_addon_host_slot(std::string_view text) {
    const auto f = fields(text);
    if (f.size() != 2 || !addon_name_ok(f[0])) return std::nullopt;
    AddonHostSlot slot;
    slot.slot = std::string(f[0]);
    if (!code_words(f[1], slot.managed, slot.native)) return std::nullopt;
    return slot;
}

std::optional<AddonBundle> parse_addon_bundle(std::string_view text) {
    const auto f = fields(text);
    if (f.size() != 2 || !bundle_folder_ok(f[0])) return std::nullopt;
    AddonBundle b;
    b.folder = std::string(f[0]);
    if (!code_words(f[1], b.managed, b.native)) return std::nullopt;
    return b;
}

const AddonBundle* addon_bundle_of(const std::vector<AddonBundle>& bundles, std::string_view path) {
    for (const auto& b : bundles)
        if (path.size() > b.folder.size() && within_folder(path, b.folder)) return &b;
    return nullptr;
}

std::string addon_host_slot_text(const AddonHostSlot& slot) {
    std::string out = slot.slot + " ";
    if (slot.managed) out += "managed";
    if (slot.managed && slot.native) out += ",";
    if (slot.native) out += "native";
    return out;
}

const AddonHostSlot* addon_host_slot(const std::vector<AddonHostSlot>& hosts, std::string_view slot) {
    for (const auto& h : hosts)
        if (iequals(h.slot, slot)) return &h;
    return nullptr;
}

std::uint64_t addon_max_unpacked(AddonKind kind) {
    if (kind == AddonKind::Animation) return kAddonMaxAnimationBytes;
    if (kind == AddonKind::Scene) return kAddonMaxSceneBytes;
    return kind == AddonKind::Script || kind == AddonKind::Ui ? kAddonMaxScriptBytes : kAddonMaxPluginBytes;
}

std::uint64_t addon_max_package(AddonKind kind) {
    // 16 MiB covers the local and central headers of the most files a package may hold, with long names.
    return addon_max_unpacked(kind) + 16ull * 1024 * 1024;
}

const AddonPackage* addon_package_for(const AddonManifest& manifest, std::string_view platform) {
    for (const auto& p : manifest.packages)
        if (p.platform == platform) return &p;
    return nullptr;
}

const AddonPackage* addon_package_to_install(const AddonManifest& manifest, std::string_view platform) {
    if (manifest.kind == AddonKind::Script || manifest.kind == AddonKind::Ui || manifest.kind == AddonKind::Animation ||
        manifest.kind == AddonKind::Scene)
        return addon_package_for(manifest, "any");
    const AddonPackage* own = platform.empty() ? nullptr : addon_package_for(manifest, platform);
    if (own || manifest.kind != AddonKind::Hosted) return own;
    return addon_package_for(manifest, "any");
}

bool addon_web_address_ok(std::string_view s) { return web_address(s); }

namespace {
// Well-formed UTF-8: no bad lead or continuation byte, no overlong form, no surrogate, nothing past U+10FFFF.
bool well_formed_utf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        // The continuation bytes that follow: how many, and the range of the first one (narrower after some leads).
        std::size_t extra = 0;
        unsigned char first_lo = 0x80;
        unsigned char first_hi = 0xBF;
        if (c >= 0xC2 && c <= 0xDF) {
            extra = 1;
        } else if (c >= 0xE0 && c <= 0xEF) {
            extra = 2;
            if (c == 0xE0) first_lo = 0xA0; // no overlong form
            if (c == 0xED) first_hi = 0x9F; // no surrogates
        } else if (c >= 0xF0 && c <= 0xF4) {
            extra = 3;
            if (c == 0xF0) first_lo = 0x90; // no overlong form
            if (c == 0xF4) first_hi = 0x8F; // nothing past U+10FFFF
        } else {
            return false;
        }
        if (i + extra >= s.size()) return false;
        for (std::size_t k = 1; k <= extra; ++k) {
            const auto b = static_cast<unsigned char>(s[i + k]);
            const unsigned char lo = k == 1 ? first_lo : 0x80;
            const unsigned char hi = k == 1 ? first_hi : 0xBF;
            if (b < lo || b > hi) return false;
        }
        i += extra + 1;
    }
    return true;
}
} // namespace

bool addon_title_ok(std::string_view s) {
    return s.size() <= kMaxAddonTitle && shown_text(s) && s.find("##") == std::string_view::npos &&
           well_formed_utf8(s);
}

bool addon_cfg_line_ok(std::string_view line) {
    if (line.size() < 2 || line.size() > kMaxAddonCfgLine || line[0] != '/') return false;
    const char first = ascii_lower(line[1]);
    if (first < 'a' || first > 'z') return false;
    return std::all_of(line.begin(), line.end(), [](char c) { return c >= ' ' && c <= '~'; });
}

std::optional<AddonManifest> parse_addon_manifest(std::string_view text, std::string* error) {
    if (text.size() > kMaxManifest) return fail(error, "the add-on's manifest is too large");
    // The signature, as the update manifest's: everything before its line, which ends the file.
    const std::string_view body = update_manifest_signed_part(text);
    std::optional<std::array<std::uint8_t, 64>> signature;
    if (body.size() != text.size()) {
        std::string_view sig_line = text.substr(body.size());
        if (!sig_line.empty() && sig_line.back() == '\n') sig_line.remove_suffix(1);
        if (!sig_line.empty() && sig_line.back() == '\r') sig_line.remove_suffix(1);
        if (sig_line.find('\n') != std::string_view::npos)
            return fail(error, "the add-on's manifest has lines after its signature");
        signature = hex_decode<64>(sig_line.substr(std::string_view("signature ").size()));
        if (!signature) return fail(error, "the add-on's signature is not readable");
    }

    AddonManifest m;
    bool header = false, have_name = false, have_kind = false, have_version = false, have_caps = false, have_autoload = false;
    std::vector<AddonDependency> requires_and_wants; // the host goes first, wherever its record is
    std::optional<Ed25519PublicKey> key;
    std::size_t at = 0;
    int line_no = 0;
    while (at < body.size()) {
        std::size_t nl = body.find('\n', at);
        if (nl == std::string_view::npos) nl = body.size();
        std::string_view line = body.substr(at, nl - at);
        at = nl + 1;
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const auto f = fields(line);
        if (f.empty() || f[0][0] == '#') continue;
        const std::string where = "line " + std::to_string(line_no) + " of the add-on's manifest";
        if (!header) {
            if (f.size() != 2 || f[0] != "hailstone-addon") return fail(error, "this is not a Hailstone add-on manifest");
            if (f[1] != "1")
                return fail(error, "the add-on needs a newer Hailstone (its manifest is version " + std::string(f[1]) + ")");
            header = true;
        } else if (f[0] == "name") {
            if (f.size() != 2 || !addon_name_ok(f[1]) || have_name) return fail(error, where + " has a bad name");
            m.name = std::string(f[1]);
            have_name = true;
        } else if (f[0] == "kind") {
            if (f.size() != 2 || have_kind ||
                (f[1] != "script" && f[1] != "plugin" && f[1] != "tool" && f[1] != "upscaler" && f[1] != "ui" &&
                 f[1] != "hosted" && f[1] != "animation" && f[1] != "scene"))
                return fail(error, where + ": the kind is script, plugin, tool, upscaler, ui, hosted, animation or "
                                    "scene");
            m.kind = f[1] == "script"     ? AddonKind::Script
                     : f[1] == "plugin"   ? AddonKind::Plugin
                     : f[1] == "tool"     ? AddonKind::Tool
                     : f[1] == "upscaler" ? AddonKind::Upscaler
                     : f[1] == "ui"       ? AddonKind::Ui
                     : f[1] == "hosted"   ? AddonKind::Hosted
                     : f[1] == "scene"    ? AddonKind::Scene
                                           : AddonKind::Animation;
            have_kind = true;
        } else if (f[0] == "autoload") {
            if (f.size() != 2 || have_autoload || (f[1] != "0" && f[1] != "1"))
                return fail(error, where + " has a bad autoload switch");
            have_autoload = true;
            m.autoload = f[1] == "1";
        } else if (f[0] == "version" || f[0] == "min_client") {
            auto v = f.size() == 2 ? parse_version(f[1]) : std::nullopt;
            const bool version = f[0] == "version";
            if (!v || (version ? have_version : m.min_client.has_value()))
                return fail(error, where + " has a bad " + std::string(f[0]));
            if (version) {
                m.version = *v;
                m.version_text = std::string(f[1]);
                have_version = true;
            } else {
                m.min_client = *v;
                m.min_client_text = std::string(f[1]);
            }
        } else if (f[0] == "title") {
            // Once: a second title is refused, and so is one addon_title_ok does not pass (see there).
            const std::string_view r = rest_of(line, f[0]);
            if (!addon_title_ok(r) || !m.title.empty())
                return fail(error, where + " has a bad title");
            m.title = std::string(r);
        } else if (f[0] == "author" || f[0] == "description") {
            const std::string_view r = rest_of(line, f[0]);
            if (!shown_text(r)) return fail(error, where + " has a bad " + std::string(f[0]));
            (f[0] == "author" ? m.author : m.description) = std::string(r);
        } else if (f[0] == "removal_reason") {
            const std::string_view reason = rest_of(line, f[0]);
            if (!shown_text(reason) || !m.removal_reason.empty()) return fail(error, where + " has a bad removal_reason");
            m.removal_reason = reason;
        } else if (f[0] == "caps") {
            if (have_caps) return fail(error, where + " repeats caps");
            have_caps = true;
            // "caps read,ui", "caps read, ui" or "caps none"
            std::string_view r = rest_of(line, "caps");
            while (!r.empty()) {
                std::size_t end = r.find_first_of(", \t");
                std::string_view w = r.substr(0, end);
                r = end == std::string_view::npos ? std::string_view() : r.substr(end + 1);
                if (w.empty()) continue;
                if (!cap_word(w)) return fail(error, where + " has a bad capability");
                if (w == "none") continue;
                bool seen = false;
                for (const auto& c : m.caps) seen = seen || c == w;
                if (!seen && m.caps.size() < 32) m.caps.emplace_back(w);
            }
        } else if (f[0] == "required_tlos" || f[0] == "suggested_tlos") {
            auto& roots = f[0] == "required_tlos" ? m.required_tlos : m.suggested_tlos;
            if (roots) return fail(error, where + " repeats " + std::string(f[0]));
            roots = parse_addon_tlo_list(rest_of(line, f[0]));
            if (!roots) return fail(error, where + " has a bad " + std::string(f[0]));
        } else if (f[0] == "requires" || f[0] == "wants") {
            auto dep = parse_addon_dependency(rest_of(line, f[0]), f[0] == "requires");
            if (!dep) return fail(error, where + " has a bad " + std::string(f[0]));
            for (const auto& d : requires_and_wants)
                if (iequals(d.name, dep->name)) return fail(error, where + " names " + dep->name + " again");
            if (m.host && iequals(m.host->name, dep->name))
                return fail(error, where + " names " + dep->name + " again (it is the host)");
            if (requires_and_wants.size() + (m.host ? std::size_t{1} : std::size_t{0}) >= kMaxAddonDependencies)
                return fail(error, "the add-on's manifest names too many other add-ons");
            requires_and_wants.push_back(std::move(*dep));
        } else if (f[0] == "host") {
            auto dep = parse_addon_dependency(rest_of(line, f[0]), true);
            if (!dep || m.host) return fail(error, where + " has a bad host");
            for (const auto& d : requires_and_wants)
                if (iequals(d.name, dep->name)) return fail(error, where + " names " + dep->name + " again");
            if (requires_and_wants.size() >= kMaxAddonDependencies)
                return fail(error, "the add-on's manifest names too many other add-ons");
            m.host = std::move(*dep);
        } else if (f[0] == "slot") {
            if (f.size() != 2 || !addon_name_ok(f[1]) || !m.slot.empty()) return fail(error, where + " has a bad slot");
            m.slot = std::string(f[1]);
        } else if (f[0] == "hosts") {
            auto slot = parse_addon_host_slot(rest_of(line, f[0]));
            if (!slot) return fail(error, where + " has a bad hosts record (hosts <slot> managed,native)");
            if (addon_host_slot(m.hosts, slot->slot)) return fail(error, where + " repeats the slot " + slot->slot);
            if (m.hosts.size() >= kMaxAddonHostSlots) return fail(error, "the add-on's manifest offers too many slots");
            m.hosts.push_back(std::move(*slot));
        } else if (f[0] == "bundles") {
            auto b = parse_addon_bundle(rest_of(line, f[0]));
            if (!b) return fail(error, where + " has a bad bundles record (bundles <folder> managed,native)");
            // Folders apart: a file is in one bundle or none.
            for (const auto& o : m.bundles)
                if (within_folder(b->folder, o.folder) || within_folder(o.folder, b->folder))
                    return fail(error, where + " bundles " + b->folder + ", which overlaps " + o.folder);
            if (m.bundles.size() >= kMaxAddonBundles)
                return fail(error, "the add-on's manifest bundles too many folders");
            m.bundles.push_back(std::move(*b));
        } else if (f[0] == "notes") {
            if (f.size() != 2 || !web_address(f[1])) return fail(error, where + " has a bad notes address");
            m.notes = std::string(f[1]);
        } else if (f[0] == "ingame") {
            const std::string_view r = rest_of(line, f[0]);
            if (!addon_cfg_line_ok(r)) return fail(error, where + " has a bad ingame line (ingame /command ...)");
            for (const auto& had : m.ingame)
                if (iequals(had, r)) return fail(error, where + " repeats an ingame line");
            if (m.ingame.size() >= kMaxAddonCfgLines)
                return fail(error, "the add-on's manifest asks for too many InGame.cfg lines");
            m.ingame.emplace_back(r);
        } else if (f[0] == "package") {
            if (f.size() != 5) return fail(error, where + " is not a package");
            AddonPackage p;
            p.platform = std::string(f[1]);
            auto [end, ec] = std::from_chars(f[2].data(), f[2].data() + f[2].size(), p.size);
            auto digest = parse_sha256(f[3]);
            if (!platform_word(f[1]) || ec != std::errc{} || end != f[2].data() + f[2].size() || p.size == 0 ||
                !digest || !package_file(f[4]))
                return fail(error, where + " is not a package");
            p.sha256 = *digest;
            p.file = std::string(f[4]);
            if (addon_package_for(m, p.platform)) return fail(error, where + " repeats a platform");
            if (m.packages.size() >= kMaxPackages) return fail(error, "the add-on's manifest has too many packages");
            m.packages.push_back(std::move(p));
        } else if (f[0] == "key") {
            if (f.size() != 2 || key) return fail(error, where + " has a bad key");
            key = hex_decode<32>(f[1]);
            if (!key) return fail(error, where + " has a bad key");
        } else if (f[0] == "pack_key") {
            if (f.size() != 2 || m.pack_key) return fail(error, where + " has a bad pack key");
            m.pack_key = parse_pack_key(f[1]);
            if (!m.pack_key) return fail(error, where + " has a bad pack key");
        }
        // Any other record is a later version's.
    }
    if (!header) return fail(error, "this is not a Hailstone add-on manifest");
    if (!have_name) return fail(error, "the add-on's manifest has no name");
    if (!have_kind) return fail(error, "the add-on's manifest has no kind");
    if (m.autoload && m.kind != AddonKind::Script) return fail(error, "autoload is only for managed Lua add-ons");
    if (!have_version) return fail(error, "the add-on's manifest has no version");
    if (!have_caps && m.kind != AddonKind::Ui && m.kind != AddonKind::Animation && m.kind != AddonKind::Scene)
        return fail(error, "the add-on's manifest does not say what it needs (caps)");
    if (m.packages.empty()) return fail(error, "the add-on's manifest has no package");
    for (const auto& p : m.packages) {
        if ((m.kind == AddonKind::Script || m.kind == AddonKind::Ui) && p.platform != "any")
            return fail(error, "a script or UI package is for any platform (package any ...)");
        if (m.kind == AddonKind::Animation && p.platform != "any")
            return fail(error, "an animation pack is for any platform (package any ...)");
        if (m.kind == AddonKind::Scene && p.platform != "any")
            return fail(error, "a scene is for any platform (package any ...)");
        if (m.kind == AddonKind::Plugin && p.platform == "any")
            return fail(error, "a plugin's packages are each for one platform (package linux-x64 ...)");
        if (m.kind == AddonKind::Tool && p.platform == "any")
            return fail(error, "a tool's packages are each for one platform (package linux-x64 ...)");
        if (m.kind == AddonKind::Upscaler && p.platform == "any")
            return fail(error, "an upscaler's packages are each for one platform (package windows-x64 ...)");
        // (A hosted add-on's may be either: its platform's is taken before "any", addon_package_to_install.)
        if (p.size > addon_max_package(m.kind)) return fail(error, "the add-on's package is too large");
    }
    // A tool is a program of its own, and an upscaler sees only the frames it upscales: the client grants neither
    // anything to ask for.
    if (m.kind == AddonKind::Tool && !m.caps.empty()) return fail(error, "a tool asks for no capabilities (caps none)");
    if (m.kind == AddonKind::Upscaler && !m.caps.empty())
        return fail(error, "an upscaler asks for no capabilities (caps none)");
    if (m.kind == AddonKind::Ui && !m.caps.empty()) return fail(error, "a UI pack asks for no capabilities (caps none)");
    // An animation pack is data: nothing of it runs.
    if (m.kind == AddonKind::Animation && !m.caps.empty())
        return fail(error, "an animation pack asks for no capabilities (caps none)");
    if (m.kind == AddonKind::Scene && !m.caps.empty()) return fail(error, "a scene asks for no capabilities (caps none)");
    if (m.pack_key && m.kind != AddonKind::Animation) return fail(error, "only an animation pack has a pack key");
    // A hosted add-on runs with what its host may do: it has nothing of its own to ask for.
    if (m.kind == AddonKind::Hosted && !m.caps.empty())
        return fail(error, "a hosted add-on asks for no capabilities (caps none): it has its host's");
    if (m.kind == AddonKind::Hosted && (!m.host || m.slot.empty()))
        return fail(error, "a hosted add-on names its host and the host's slot it goes in (host, slot)");
    if (m.kind != AddonKind::Hosted && (m.host || !m.slot.empty()))
        return fail(error, "only a hosted add-on names a host and a slot");
    if (!m.hosts.empty() && m.kind != AddonKind::Plugin) return fail(error, "only a plugin hosts other add-ons (hosts)");
    if (!m.bundles.empty() && m.kind != AddonKind::Plugin)
        return fail(error, "only a plugin bundles libraries of its own (bundles)");
    for (const auto& b : m.bundles) {
        // ui/ holds its windows, and a slot hosted add-ons of their own: neither may be the plugin's libraries.
        if (within_folder(b.folder, "ui")) return fail(error, "bundles " + b.folder + ": ui/ holds the plugin's windows");
        for (const auto& h : m.hosts)
            if (within_folder(b.folder, h.slot))
                return fail(error, "bundles " + b.folder + ": " + h.slot + " is a slot for hosted add-ons");
    }
    if (m.host && have_name && iequals(m.host->name, m.name)) return fail(error, "the add-on's manifest names itself as its host");
    if (m.host) m.dependencies.push_back(*m.host);
    for (auto& d : requires_and_wants) m.dependencies.push_back(std::move(d));
    if (!m.dependencies.empty() && m.kind != AddonKind::Script && m.kind != AddonKind::Plugin &&
        m.kind != AddonKind::Hosted)
        return fail(error, "only a script, a plugin or a hosted add-on names other add-ons (requires, wants)");
    for (const auto& d : m.dependencies)
        if (have_name && iequals(d.name, m.name)) return fail(error, "the add-on's manifest names itself in " +
                                                                         std::string(d.required ? "requires" : "wants"));
    if (!m.ingame.empty() && m.kind != AddonKind::Script && m.kind != AddonKind::Plugin &&
        m.kind != AddonKind::Hosted)
        return fail(error, "only a script, a plugin or a hosted add-on asks for InGame.cfg lines (ingame)");
    if (key && !signature) return fail(error, "the add-on's manifest has a key but no signature");
    if (signature && !key) return fail(error, "the add-on's manifest is signed but does not give its key");
    if (key) {
        if (!ed25519_verify(*signature, *key, body))
            return fail(error, "the add-on's signature does not match its key");
        m.key = key;
    }
    if (m.required_tlos && m.suggested_tlos) remove_required_tlos(*m.required_tlos, *m.suggested_tlos);
    return m;
}

} // namespace hailstone
