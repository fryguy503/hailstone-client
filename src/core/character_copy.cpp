#include "core/character_copy.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <set>
#include <system_error>
#include <utility>

#include "core/ascii_case.h"
#include "core/atomic_file.h"
#include "core/character_files.h"
#include "core/config.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/server_profile.h"

namespace hailstone {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view kManifestHeader = "hailstone character copy 1";
constexpr const char* kManifestName = "manifest.txt";

fs::path utf8_path(std::string_view s) { return fs::path(std::u8string(s.begin(), s.end())); }

bool all_digits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool has(unsigned parts, CopyPart p) { return (parts & static_cast<unsigned>(p)) != 0; }

bool in_parts(std::string_view name, unsigned parts) {
    if (has(parts, CopyPart::Layout) &&
        (iequals(name, "UI.ini") || iequals(name, "hailstone-windows.ini") ||
         (name.size() > 7 && istarts_with(name, "ui-") && iends_with(name, ".txt"))))
        return true;
    if (has(parts, CopyPart::HotButtons) &&
        (iequals(name, "hotbuttons.ini") ||
         (name.size() > 7 && istarts_with(name, "HB_") && iends_with(name, ".ini") &&
          all_digits(name.substr(3, name.size() - 7)))))
        return true;
    if (has(parts, CopyPart::Chat) && iequals(name, "chat.ini")) return true;
    if (has(parts, CopyPart::Options) && iequals(name, "options.ini")) return true;
    if (has(parts, CopyPart::Settings) && iequals(name, "hailstone.ini")) return true;
    if (has(parts, CopyPart::Scripts) && iequals(name, "scripts.ini")) return true;
    return false;
}

// The names of the regular files in `dir` (none when it does not exist).
std::vector<std::string> folder_files(const fs::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_ec;
        if (it->is_regular_file(type_ec)) out.push_back(path_utf8(it->path().filename()));
    }
    return out;
}

struct ManifestTarget {
    std::string world;
    std::string character;
    std::vector<std::string> had;     // backed up, put back by undo
    std::vector<std::string> created; // made by the copy, removed by undo
};

std::vector<std::string_view> split_tabs(std::string_view line) {
    std::vector<std::string_view> out;
    for (;;) {
        const std::size_t tab = line.find('\t');
        out.push_back(line.substr(0, tab));
        if (tab == std::string_view::npos) return out;
        line.remove_prefix(tab + 1);
    }
}

// Lines: the header, then per target "target\t<world>\t<character>" followed by "had\t<file>" and "new\t<file>".
std::optional<std::vector<ManifestTarget>> read_manifest(const fs::path& backup) {
    auto text = read_text_file(backup / kManifestName);
    if (!text) return std::nullopt;
    std::vector<ManifestTarget> targets;
    bool header = false;
    std::string_view rest = *text;
    while (!rest.empty()) {
        const std::size_t nl = rest.find('\n');
        std::string_view line = rest.substr(0, nl);
        rest.remove_prefix(nl == std::string_view::npos ? rest.size() : nl + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) continue;
        if (!header) {
            if (line != kManifestHeader) return std::nullopt;
            header = true;
            continue;
        }
        const auto fields = split_tabs(line);
        if (fields[0] == "target" && fields.size() == 3 && !fields[1].empty() && !fields[2].empty()) {
            targets.push_back({std::string(fields[1]), std::string(fields[2]), {}, {}});
        } else if ((fields[0] == "had" || fields[0] == "new") && fields.size() == 2) {
            // Only a file a copy can write is ever named: a damaged manifest must not reach other files.
            if (targets.empty() || !in_parts(fields[1], kCopyAll) ||
                fields[1].find_first_of("/\\:") != std::string_view::npos)
                return std::nullopt;
            (fields[0] == "had" ? targets.back().had : targets.back().created).emplace_back(fields[1]);
        } else if (fields[0] == "source" || fields[0] == "parts") {
            // for people reading the file
        } else {
            return std::nullopt;
        }
    }
    if (!header) return std::nullopt;
    return targets;
}

std::string manifest_block(const ManifestTarget& t) {
    std::string out = "target\t" + t.world + "\t" + t.character + "\n";
    for (const std::string& f : t.had) out += "had\t" + f + "\n";
    for (const std::string& f : t.created) out += "new\t" + f + "\n";
    return out;
}

// The target's subfolder of a backup: <world folder>/<character>, as character_files() names them.
fs::path backup_subdir(const fs::path& backup, const fs::path& character_dir) {
    return backup / character_dir.parent_path().filename() / character_dir.filename();
}

bool clean_name(std::string_view s) { return !s.empty() && s.find_first_of("\t\r\n") == std::string_view::npos; }

// Folder names in "natural" order, digit runs by value: "...-153000-10" after "...-153000-9".
bool natural_less(std::string_view a, std::string_view b) {
    std::size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const bool da = a[i] >= '0' && a[i] <= '9';
        const bool db = b[j] >= '0' && b[j] <= '9';
        if (da && db) {
            std::size_t ei = i, ej = j;
            while (ei < a.size() && a[ei] >= '0' && a[ei] <= '9') ++ei;
            while (ej < b.size() && b[ej] >= '0' && b[ej] <= '9') ++ej;
            std::string_view na = a.substr(i, ei - i), nb = b.substr(j, ej - j);
            while (na.size() > 1 && na.front() == '0') na.remove_prefix(1);
            while (nb.size() > 1 && nb.front() == '0') nb.remove_prefix(1);
            if (na.size() != nb.size()) return na.size() < nb.size();
            if (na != nb) return na < nb;
            i = ei;
            j = ej;
            continue;
        }
        if (a[i] != b[j]) return a[i] < b[j];
        ++i;
        ++j;
    }
    return a.size() - i < b.size() - j;
}

std::string plural(int n, const char* one, const char* many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}

} // namespace

bool copy_window_key(std::string_view key) {
    return key.starts_with("window.") || key == "display.window_mode" || key == "display.resolution" ||
           key == "display.max_fps" || key == "display.background_fps";
}

std::vector<std::string> copy_part_files(const fs::path& from, unsigned parts) {
    std::vector<std::string> out;
    for (std::string& name : folder_files(from))
        if (in_parts(name, parts)) out.push_back(std::move(name));
    std::sort(out.begin(), out.end());
    return out;
}

CopyReport copy_character_settings(std::string_view profile, const CopyTarget& from, const std::vector<CopyTarget>& to,
                                   unsigned parts, const fs::path& backups_root, std::string_view stamp,
                                   const fs::path& servers, const fs::path& shared_settings) {
    CopyReport report;
    const CharacterFiles src = character_files(profile, from.world, from.character, servers);
    if (src.empty() || (parts & kCopyAll) == 0 || stamp.empty()) return report;

    std::vector<std::pair<std::string, std::string>> source; // name, contents
    for (const std::string& name : copy_part_files(src.dir, parts)) {
        auto text = read_text_file(src.dir / utf8_path(name));
        if (!text) {
            report.failed.push_back(from.character + ": could not read " + name);
            return report;
        }
        source.emplace_back(name, std::move(*text));
    }
    // CopyPart::Window: the source's window keys, set in each target's own hailstone.ini below (the whole file goes
    // with Settings already).
    std::vector<std::pair<std::string, std::string>> window_keys;
    if (has(parts, CopyPart::Window) && !has(parts, CopyPart::Settings)) {
        const std::vector<std::string> settings = copy_part_files(src.dir, static_cast<unsigned>(CopyPart::Settings));
        if (!settings.empty()) {
            auto text = read_text_file(src.dir / utf8_path(settings.front()));
            if (!text) {
                report.failed.push_back(from.character + ": could not read " + settings.front());
                return report;
            }
            Config cfg;
            cfg.parse(*text);
            for (auto& [k, v] : cfg.entries())
                if (copy_window_key(k)) window_keys.emplace_back(std::move(k), std::move(v));
        }
    }
    if (source.empty() && window_keys.empty()) return report;

    std::error_code ec;
    fs::path backup = backups_root / utf8_path(stamp);
    for (int n = 2; fs::exists(backup, ec); ++n) backup = backups_root / utf8_path(std::string(stamp) + "-" + std::to_string(n));

    std::string manifest = std::string(kManifestHeader) + "\n" + "source\t" + from.world + "\t" + from.character + "\n" +
                           "parts\t" + std::to_string(parts & kCopyAll) + "\n";
    std::set<fs::path> done{src.dir};

    for (const CopyTarget& target : to) {
        if (!clean_name(target.world) || !clean_name(target.character)) {
            report.failed.push_back(target.character + ": not a character name");
            continue;
        }
        const CharacterFiles dst = character_files(profile, target.world, target.character, servers);
        if (dst.empty()) {
            report.failed.push_back(target.character + ": not a character name");
            continue;
        }
        if (!done.insert(dst.dir).second) continue;

        // The target's own names for the files, so a differently cased file is replaced rather than doubled.
        const bool had_folder = fs::exists(dst.dir, ec);
        const std::vector<std::string> existing = folder_files(dst.dir);
        ManifestTarget entry{target.world, target.character, {}, {}};
        std::vector<std::pair<std::string, std::string>> before; // target name, old contents
        std::vector<std::string> names;                          // target name per file written
        std::vector<std::pair<std::string, std::string>> files = source; // name, contents: what this target gets
        std::string why;
        if (!window_keys.empty()) {
            // its own hailstone.ini with the window keys over it; none yet: the shared settings a first entry takes
            Config cfg;
            auto own = std::find_if(existing.begin(), existing.end(),
                                    [](const std::string& e) { return iequals(e, "hailstone.ini"); });
            if (own != existing.end()) {
                if (auto text = read_text_file(dst.dir / utf8_path(*own))) cfg.parse(*text);
                else why = "could not read " + *own;
            } else if (!shared_settings.empty()) {
                if (auto text = read_text_file(shared_settings)) {
                    Config shared;
                    shared.parse(*text);
                    for (const auto& [k, v] : shared.entries())
                        if (!Config::is_shared_key(k)) cfg.set(k, v);
                }
            }
            for (const auto& [k, v] : window_keys) cfg.set(k, v);
            files.emplace_back("hailstone.ini", cfg.to_string());
        }
        for (const auto& [name, contents] : files) {
            if (!why.empty()) break;
            auto same = std::find_if(existing.begin(), existing.end(),
                                     [&n = name](const std::string& e) { return iequals(e, n); });
            if (same == existing.end()) {
                names.push_back(name);
                entry.created.push_back(name);
                continue;
            }
            auto old = read_text_file(dst.dir / utf8_path(*same));
            if (!old) {
                why = "could not read " + *same;
                break;
            }
            names.push_back(*same);
            entry.had.push_back(*same);
            before.emplace_back(*same, std::move(*old));
        }

        const fs::path saved = backup_subdir(backup, dst.dir);
        if (why.empty())
            for (const auto& [name, contents] : before)
                if (!write_file_atomic(saved / utf8_path(name), contents)) {
                    why = "could not back up " + name;
                    break;
                }
        // The manifest names the target before it is written: a copy cut short can still be undone.
        const std::string manifest_was = manifest;
        if (why.empty()) {
            manifest += manifest_block(entry);
            if (!write_file_atomic(backup / kManifestName, manifest)) why = "could not write the backup's list";
        }
        std::size_t written = 0;
        if (why.empty())
            for (; written < files.size(); ++written)
                if (!write_file_atomic(dst.dir / utf8_path(names[written]), files[written].second)) {
                    why = "could not write " + names[written];
                    break;
                }
        if (why.empty()) {
            ++report.characters;
            report.files += static_cast<int>(files.size());
            continue;
        }

        // Put back what this target had.
        for (std::size_t i = 0; i < written; ++i) {
            auto old = std::find_if(before.begin(), before.end(),
                                    [&](const auto& b) { return b.first == names[i]; });
            if (old != before.end()) write_file_atomic(dst.dir / utf8_path(names[i]), old->second);
            else fs::remove(dst.dir / utf8_path(names[i]), ec);
        }
        if (!had_folder) fs::remove(dst.dir, ec); // a folder this copy made, now empty again
        fs::remove_all(saved, ec);
        if (manifest != manifest_was) {
            manifest = manifest_was;
            write_file_atomic(backup / kManifestName, manifest);
        }
        log::warn("character copy: {} left as it was: {}", target.character, why);
        report.failed.push_back(target.character + ": " + why);
    }

    if (report.characters == 0) fs::remove_all(backup, ec);
    else report.backup = backup;
    return report;
}

fs::path copy_backups_dir(std::string_view id, const fs::path& servers) {
    return profile_dir(id, servers) / "copy-backups";
}

fs::path last_copy_backup(const fs::path& backups_root) {
    fs::path best;
    std::string best_name;
    std::error_code ec;
    for (fs::directory_iterator it(backups_root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_ec;
        if (!it->is_directory(type_ec) || !fs::is_regular_file(it->path() / kManifestName, type_ec)) continue;
        std::string name = path_utf8(it->path().filename());
        if (best.empty() || natural_less(best_name, name)) {
            best = it->path();
            best_name = std::move(name);
        }
    }
    return best;
}

std::string describe_copy_backup(const fs::path& backup) {
    auto targets = read_manifest(backup);
    if (!targets) return {};
    int files = 0;
    for (const ManifestTarget& t : *targets) files += static_cast<int>(t.had.size() + t.created.size());
    std::string out = plural(static_cast<int>(targets->size()), "character", "characters") + ", " +
                      plural(files, "file", "files");
    // "YYYYMMDD-HHMMSS", maybe with a "-<n>" after it
    const std::string name = path_utf8(backup.filename());
    if (name.size() >= 15 && name[8] == '-' && all_digits(std::string_view(name).substr(0, 8)) &&
        all_digits(std::string_view(name).substr(9, 6)))
        out += ", " + name.substr(0, 4) + "-" + name.substr(4, 2) + "-" + name.substr(6, 2) + " " + name.substr(9, 2) +
               ":" + name.substr(11, 2);
    return out;
}

int undo_character_copy(std::string_view profile, const fs::path& backup, const fs::path& servers) {
    auto targets = read_manifest(backup);
    if (!targets) return -1;

    struct Restore {
        fs::path dir;
        std::vector<std::pair<std::string, std::string>> had; // name, contents
        std::vector<std::string> created;
    };
    // Everything is read before anything is touched: a backup with a file missing changes nothing.
    std::vector<Restore> plan;
    for (const ManifestTarget& t : *targets) {
        const CharacterFiles dst = character_files(profile, t.world, t.character, servers);
        if (dst.empty()) return -1;
        Restore r{dst.dir, {}, t.created};
        for (const std::string& name : t.had) {
            auto text = read_text_file(backup_subdir(backup, dst.dir) / utf8_path(name));
            if (!text) return -1;
            r.had.emplace_back(name, std::move(*text));
        }
        plan.push_back(std::move(r));
    }

    int count = 0;
    bool failed = false;
    std::error_code ec;
    for (const Restore& r : plan) {
        for (const auto& [name, contents] : r.had) {
            if (write_file_atomic(r.dir / utf8_path(name), contents)) ++count;
            else failed = true;
        }
        for (const std::string& name : r.created) {
            const fs::path file = r.dir / utf8_path(name);
            if (fs::remove(file, ec)) ++count;
            else if (ec) {
                log::warn("character copy: could not remove {}: {}", path_utf8(file), ec.message());
                failed = true;
            }
        }
    }
    if (failed) return -1;
    fs::remove_all(backup, ec);
    return count;
}

} // namespace hailstone
