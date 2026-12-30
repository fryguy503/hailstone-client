#include "app/addon_cfg.h"

#include <algorithm>
#include <set>
#include <system_error>

#include "core/ascii_case.h"
#include "core/atomic_file.h"
#include "core/file_writer.h"
#include "core/log.h"
#include "core/path_utf8.h"

namespace hailstone::app {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kInGame = "InGame.cfg";
constexpr std::string_view kBom = "\xEF\xBB\xBF";
constexpr std::size_t kMaxFollowed = 64; // files looked at for one InGame.cfg, however they load each other

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = ascii_lower(c);
    return out;
}

bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// The folder of a place's own InGame.cfg.
const fs::path& own_folder(const CfgFolders& f, const AddonCfgPlace& place) {
    return !place.character.empty() ? f.character : !place.profile.empty() ? f.server : f.global;
}

fs::path canonical_of(const fs::path& p) {
    std::error_code ec;
    fs::path c = fs::weakly_canonical(p, ec);
    return ec ? p : c;
}

std::string relative_text(const fs::path& data_dir, const fs::path& file) {
    return generic_path_utf8(file.lexically_relative(data_dir));
}

// The place's InGame.cfg as it is found (its autoexec/ folder first, any case), else where a new one goes.
fs::path own_file(const CfgFolders& folders, const AddonCfgPlace& place) {
    CfgFolders only;
    only.global = own_folder(folders, place);
    if (auto found = find_cfg(only, kInGame)) return *found;
    return only.global / kInGame;
}

// The files that run when `file` does: itself, then each one a /loadcfg line of them loads, as far as it can be
// told from the text.
std::vector<fs::path> files_run(const CfgFolders& folders, const fs::path& file) {
    std::vector<fs::path> out;
    std::set<fs::path> seen;
    std::vector<fs::path> todo{file};
    while (!todo.empty() && out.size() < kMaxFollowed) {
        const fs::path at = todo.back();
        todo.pop_back();
        if (!seen.insert(canonical_of(at)).second) continue;
        const auto read = read_cfg(at);
        if (!read || !read->refused.empty()) continue;
        out.push_back(at);
        for (const std::string& line : read->lines) {
            constexpr std::string_view kLoad = "/loadcfg";
            if (line.size() <= kLoad.size() || !iequals(std::string_view(line).substr(0, kLoad.size()), kLoad) ||
                !blank(line[kLoad.size()]))
                continue;
            std::string_view name = std::string_view(line).substr(kLoad.size());
            while (!name.empty() && blank(name.front())) name.remove_prefix(1);
            while (!name.empty() && blank(name.back())) name.remove_suffix(1);
            if (auto next = resolve_cfg(folders, name, true)) todo.push_back(*next);
        }
    }
    return out;
}

// The file `line` runs from at a world entry with these folders.
std::optional<fs::path> runs_in(const CfgFolders& folders, std::string_view line) {
    const auto start = find_cfg(folders, kInGame);
    if (!start) return std::nullopt;
    for (const fs::path& f : files_run(folders, *start))
        if (const auto text = read_text_file(f); text && cfg_has_line(*text, line)) return f;
    return std::nullopt;
}

bool loads(const CfgFolders& folders, const fs::path& file, const fs::path& target) {
    const fs::path want = canonical_of(target);
    const auto run = files_run(folders, file);
    return std::any_of(run.begin(), run.end(), [&](const fs::path& f) { return canonical_of(f) == want; });
}

// The folders' names in `dir`, sorted without case; hidden ones (a copy being made) left out.
std::vector<std::string> folder_names(const fs::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_ec;
        std::string name = path_utf8(it->path().filename());
        if (it->is_directory(type_ec) && !name.starts_with('.')) out.push_back(std::move(name));
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        const std::string la = lower(a), lb = lower(b);
        return la != lb ? la < lb : a < b;
    });
    return out;
}

std::vector<AddonCfgPlace> characters_of(const fs::path& data_dir, const std::string& profile) {
    std::vector<AddonCfgPlace> out;
    const fs::path dir = data_dir / "servers" / path_from_utf8(profile) / "characters";
    for (const std::string& world : folder_names(dir))
        for (const std::string& name : folder_names(dir / path_from_utf8(world)))
            // (a folder from before the files were kept per world is a character's own: its cfg/ is no character)
            if (!iequals(name, "cfg")) out.push_back({profile, world, name});
    std::stable_sort(out.begin(), out.end(), [](const AddonCfgPlace& a, const AddonCfgPlace& b) {
        return lower(a.character) < lower(b.character);
    });
    return out;
}

// The place whose own InGame.cfg `file` (relative to the data folder) is.
std::optional<AddonCfgPlace> place_of(std::string_view file) {
    std::vector<std::string> parts;
    for (const auto& p : path_from_utf8(file)) parts.push_back(path_utf8(p));
    if (parts.empty() || !iequals(parts.back(), kInGame)) return std::nullopt;
    if (std::find(parts.begin(), parts.end(), "..") != parts.end()) return std::nullopt;
    if (parts.size() >= 2 && parts[0] == "cfg") return AddonCfgPlace{};
    if (parts.size() >= 4 && parts[0] == "servers" && parts[2] == "cfg") return AddonCfgPlace{parts[1], {}, {}};
    if (parts.size() >= 7 && parts[0] == "servers" && parts[2] == "characters" && parts[5] == "cfg")
        return AddonCfgPlace{parts[1], parts[3], parts[4]};
    return std::nullopt;
}

bool save(const fs::path& file, std::string text) {
    // (a link stays a link: what it points to is written)
    return core::file_writer().replace_now(canonical_of(file), std::move(text));
}

// Takes a line out of a file; one left with nothing in it goes, so that it does not stand in a broader file's place.
bool take_out(const fs::path& file, std::string_view line) {
    std::error_code ec;
    if (!fs::exists(file, ec)) return !ec;
    const auto text = read_text_file(file);
    if (!text) return false;
    if (!cfg_has_line(*text, line)) return true;
    std::string left = cfg_without_line(*text, line);
    std::string_view rest = left;
    if (rest.starts_with(kBom)) rest.remove_prefix(kBom.size());
    if (std::all_of(rest.begin(), rest.end(), blank)) return fs::remove(file, ec) && !ec;
    return save(file, std::move(left));
}

bool same_line(std::string_view a, std::string_view b) { return cfg_line_key(a) == cfg_line_key(b); }

bool has_line(const std::vector<std::string>& lines, std::string_view line) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) { return same_line(l, line); });
}

} // namespace

std::string cfg_line_key(std::string_view line) {
    std::string out;
    for (char c : line) {
        if (!blank(c)) out += ascii_lower(c);
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool cfg_has_line(std::string_view text, std::string_view line) { return has_line(cfg_lines(text), line); }

std::string cfg_with_line(std::string text, std::string_view line) {
    const std::string_view end = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    if (!text.empty() && text != kBom && text.back() != '\n') text += end;
    text += line;
    text += end;
    return text;
}

std::string cfg_without_line(std::string_view text, std::string_view line) {
    std::string out;
    if (text.starts_with(kBom)) {
        out = kBom;
        text.remove_prefix(kBom.size());
    }
    const std::string key = cfg_line_key(line);
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        const std::string_view one = text.substr(0, end == std::string_view::npos ? end : end + 1);
        text.remove_prefix(one.size());
        if (cfg_line_key(one) == key) {
            out += text;
            break;
        }
        out += one;
    }
    return out;
}

std::string AddonCfgPlace::key() const {
    if (!character.empty()) return "character:" + world + "/" + character;
    return profile.empty() ? "all" : "server";
}

std::vector<AddonCfgPlace> addon_cfg_places(const fs::path& data_dir, std::string_view profile) {
    std::vector<AddonCfgPlace> out{{}};
    if (profile.empty()) return out;
    out.push_back({std::string(profile), {}, {}});
    for (auto& c : characters_of(data_dir, std::string(profile))) out.push_back(std::move(c));
    return out;
}

CfgFolders addon_cfg_folders(const fs::path& data_dir, const AddonCfgPlace& place) {
    CfgFolders f;
    f.data = data_dir;
    f.global = data_dir / "cfg";
    if (place.profile.empty()) return f;
    const fs::path server = data_dir / "servers" / path_from_utf8(place.profile);
    f.server = server / "cfg";
    if (!place.character.empty())
        f.character = server / "characters" / path_from_utf8(place.world) / path_from_utf8(place.character) / "cfg";
    return f;
}

AddonCfgState addon_cfg_state(const fs::path& data_dir, const AddonCfgPlace& place,
                              const std::vector<std::string>& lines) {
    AddonCfgState out;
    const CfgFolders folders = addon_cfg_folders(data_dir, place);
    const fs::path file = own_file(folders, place);
    out.file = relative_text(data_dir, file);
    out.has = !lines.empty();
    for (const std::string& line : lines) {
        const auto in = runs_in(folders, line);
        if (!in) out.has = false;
        else if (out.has_in.empty()) out.has_in = relative_text(data_dir, *in);
    }
    if (!out.has) out.has_in.clear();
    std::error_code ec;
    if (!out.has && !fs::exists(file, ec))
        if (const auto broader = find_cfg(folders, kInGame)) out.loads = relative_text(data_dir, *broader);
    if (!place.character.empty()) return out;

    // The more specific files run instead of this one, unless they load it.
    auto look = [&](const AddonCfgPlace& p) {
        const CfgFolders f = addon_cfg_folders(data_dir, p);
        CfgFolders only;
        only.global = own_folder(f, p);
        const auto theirs = find_cfg(only, kInGame);
        if (!theirs || loads(f, *theirs, file)) return;
        if (std::all_of(lines.begin(), lines.end(), [&](const std::string& l) { return runs_in(f, l).has_value(); }))
            return;
        out.not_in.push_back(relative_text(data_dir, *theirs));
    };
    const std::vector<std::string> servers =
        place.profile.empty() ? folder_names(data_dir / "servers") : std::vector<std::string>{place.profile};
    for (const std::string& s : servers) {
        if (place.profile.empty()) look({s, {}, {}});
        for (const auto& c : characters_of(data_dir, s)) look(c);
    }
    return out;
}

bool addon_cfg_pending(const fs::path& data_dir, const InstalledAddon& addon) {
    const CfgFolders everyone = addon_cfg_folders(data_dir, {});
    return std::any_of(addon.ingame.begin(), addon.ingame.end(), [&](const std::string& line) {
        return !has_line(addon.ingame_asked, line) && !runs_in(everyone, line);
    });
}

std::vector<std::string> addon_cfg_replaced(const InstalledAddon& addon) {
    std::vector<std::string> out;
    for (const AddonCfgLine& a : addon.ingame_added)
        if (!has_line(addon.ingame, a.line) && !has_line(out, a.line)) out.push_back(a.line);
    return out;
}

bool add_addon_cfg_lines(const fs::path& data_dir, const AddonCfgPlace& place, InstalledAddon& addon,
                         std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    const CfgFolders folders = addon_cfg_folders(data_dir, place);
    const fs::path file = own_file(folders, place);
    const std::string name = relative_text(data_dir, file);
    std::vector<std::string> add;
    for (const std::string& line : addon.ingame)
        if (!runs_in(folders, line) && !has_line(add, line)) add.push_back(line);
    if (!add.empty()) {
        std::error_code ec;
        std::string text;
        if (fs::exists(file, ec)) {
            auto now = read_text_file(file);
            if (!now) return fail("cannot read " + name);
            text = std::move(*now);
        } else if (ec) {
            return fail("cannot read " + name + ": " + ec.message());
        } else if (const auto broader = find_cfg(folders, kInGame)) {
            // The new file runs instead of this one: it loads it, so nothing of it is lost.
            text = cfg_with_line({}, "/loadcfg " + relative_text(data_dir, *broader));
        }
        for (const std::string& line : add) text = cfg_with_line(std::move(text), line);
        if (text.size() > kMaxCfgBytes)
            return fail(name + " would be larger than " + std::to_string(kMaxCfgBytes / 1024) + " KB, and would not run");
        if (!save(file, std::move(text))) return fail("cannot write " + name);
        for (const std::string& line : add) {
            log::info("Add-ons: '{}' added to {} for {}", line, name, addon.name);
            addon.ingame_added.push_back({line, name});
        }
    }
    addon.ingame_asked = addon.ingame;

    std::string left;
    std::erase_if(addon.ingame_added, [&](const AddonCfgLine& a) {
        const bool old = !has_line(addon.ingame, a.line);
        if (!old) {
            // Runs from here too now? Only where a more specific file loads this one.
            const auto at = place_of(a.file);
            if (a.file == name || !at || !loads(addon_cfg_folders(data_dir, *at), data_dir / path_from_utf8(a.file), file))
                return false;
            const auto here = read_text_file(file);
            if (!here || !cfg_has_line(*here, a.line)) return false;
        }
        if (take_out(data_dir / path_from_utf8(a.file), a.line)) return true;
        left += (left.empty() ? "" : ", ") + a.file;
        return false;
    });
    if (!left.empty()) return fail("an earlier line could not be taken out of " + left);
    return true;
}

std::vector<std::string> remove_addon_cfg_lines(const fs::path& data_dir, const InstalledAddon& addon) {
    std::vector<std::string> left;
    for (const AddonCfgLine& a : addon.ingame_added) {
        // (installed.txt names the file: only an InGame.cfg in one of the cfg folders is touched)
        if (place_of(a.file) && take_out(data_dir / path_from_utf8(a.file), a.line)) {
            log::info("Add-ons: '{}' taken out of {}", a.line, a.file);
            continue;
        }
        if (std::find(left.begin(), left.end(), a.file) == left.end()) left.push_back(a.file);
    }
    return left;
}

bool remove_addon_with_lines(const fs::path& data_dir, std::string_view name, bool take_lines, std::string* note,
                             std::string* error) {
    std::optional<InstalledAddon> addon;
    if (take_lines) {
        const auto all = read_installed_addons(data_dir);
        if (const InstalledAddon* a = find_addon(all, name)) addon = *a;
    }
    if (!remove_addon(data_dir, name, error)) return false;
    if (!addon) return true;
    for (const std::string& file : remove_addon_cfg_lines(data_dir, *addon))
        if (note) *note += (note->empty() ? "" : ", ") + file;
    return true;
}

} // namespace hailstone::app
