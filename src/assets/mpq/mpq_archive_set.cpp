#include "assets/mpq/mpq_archive_set.h"

#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <unordered_map>

#include "core/log.h"
#include "core/path_utf8.h"

namespace hailstone::assets {

namespace {

// The base archives the reference client opens, in its table's order, the first searched first (OpenArchives
// @0x405dd0; that client gives each a priority one lower than the one before). "****" is the locale: those archives
// are in the locale's folder. The first names are earlier clients' archives, there in the table for installs that
// still have them. alternate.MPQ and the streaming archives, which that client opens apart, are not searched.
constexpr std::string_view kBaseArchives[] = {
    "interface.MPQ",
    "misc.MPQ",
    "model.MPQ",
    "texture.MPQ",
    "terrain.MPQ",
    "wmo.MPQ",
    "sound.MPQ",
    "fonts.MPQ",
    "dbc.MPQ",
    "speech.MPQ",
    "expansionloc.MPQ",
    "lichkingloc.MPQ",
    "expansionspeech.MPQ",
    "lichkingspeech.MPQ",
    "expansion.MPQ",
    "lichking.MPQ",
    "common.MPQ",
    "common-2.MPQ",
    "****/locale-****.MPQ",
    "****/speech-****.MPQ",
    "****/expansion-locale-****.MPQ",
    "****/lichking-locale-****.MPQ",
    "****/expansion-speech-****.MPQ",
    "****/lichking-speech-****.MPQ",
    "development.MPQ",
};

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
    return out;
}

bool iequals(std::string_view a, std::string_view b) { return upper(a) == upper(b); }

// The regular files of `dir` ending in .MPQ (any case), by upper-case name.
std::map<std::string, std::filesystem::path> archives_in(const std::filesystem::path& dir) {
    std::map<std::string, std::filesystem::path> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string name = upper(path_utf8(it->path().filename()));
        if (name.size() > 4 && name.ends_with(".MPQ")) out.emplace(name, it->path());
    }
    return out;
}

// The child folder of `dir` named `name` in any case, or nullopt.
std::optional<std::filesystem::path> child_folder(const std::filesystem::path& dir, std::string_view name) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec) && iequals(path_utf8(it->path().filename()), name)) return it->path();
    return std::nullopt;
}

std::string replace_locale(std::string_view pattern, std::string_view locale) {
    std::string out(pattern);
    for (std::size_t at = out.find("****"); at != std::string::npos; at = out.find("****", at + locale.size()))
        out.replace(at, 4, locale);
    return out;
}

} // namespace

std::optional<std::filesystem::path> mpq_data_folder(const std::filesystem::path& folder) {
    std::error_code ec;
    if (folder.empty() || !std::filesystem::is_directory(folder, ec)) return std::nullopt;
    if (auto data = child_folder(folder, "Data")) return data;
    return folder;
}

std::vector<std::string> mpq_locales(const std::filesystem::path& data) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(data, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec)) continue;
        const std::string name = path_utf8(it->path().filename());
        if (name.size() != 4) continue;
        if (archives_in(it->path()).contains(upper("locale-" + name + ".MPQ"))) out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::filesystem::path> mpq_search_order(const std::filesystem::path& data, std::string_view locale) {
    auto root = archives_in(data);
    std::map<std::string, std::filesystem::path> local;
    std::string loc_key; // "<LOCALE>/"
    if (!locale.empty()) {
        if (auto dir = child_folder(data, locale)) {
            local = archives_in(*dir);
            loc_key = upper(locale) + "/";
        }
    }
    // Every archive by its upper-case path from the data folder ("ENUS/PATCH-ENUS-2.MPQ"); taken as it is placed.
    std::map<std::string, std::filesystem::path> left;
    for (const auto& [name, path] : root) left.emplace(name, path);
    for (const auto& [name, path] : local) left.emplace(loc_key + name, path);

    std::vector<std::filesystem::path> order;
    auto take = [&](const std::string& key) {
        if (auto it = left.find(key); it != left.end()) {
            order.push_back(it->second);
            left.erase(it);
        }
    };

    // The patches the client finds by pattern, sorted by path from the data folder down, in reverse (PatchFiles::
    // PatchFiles sorts with the reverse of a case-insensitive comparison): patch-3 before patch-2, and the folder's
    // before the locale's ("PATCH-..." after "ENUS/..."). The keys are upper case; whether the client's comparison
    // folds to upper or lower case only matters against '_' and the like (docs/unknowns.md). Any name after
    // "patch-", as the reference fork reads them; the stock client's pattern may be narrower, which only ever drops
    // names a stock folder does not have.
    std::vector<std::string> patches;
    for (const auto& [key, path] : left) {
        const std::string_view k = key;
        const bool in_root = k.find('/') == std::string_view::npos && k.starts_with("PATCH-");
        const bool in_locale = !loc_key.empty() && k.starts_with(loc_key + "PATCH-" + upper(locale) + "-");
        if (in_root || in_locale) patches.push_back(key);
    }
    std::sort(patches.begin(), patches.end(), std::greater<>());
    for (const std::string& key : patches) take(key);
    take("PATCH.MPQ");
    if (!loc_key.empty()) take(loc_key + upper("patch-" + std::string(locale) + ".MPQ"));

    for (std::string_view base : kBaseArchives) {
        if (base.find("****") != std::string_view::npos && loc_key.empty()) continue;
        take(upper(replace_locale(base, locale)));
    }

    // Not the client's: the folder's other archives, by path (the folder's, then the locale's when its name sorts so).
    for (const auto& [key, path] : left) order.push_back(path);
    return order;
}

std::shared_ptr<const MpqArchiveSet> MpqArchiveSet::open(const std::filesystem::path& folder, std::string_view locale) {
    const auto data = mpq_data_folder(folder);
    if (!data) throw std::runtime_error(path_utf8(folder) + ": not a folder");
    auto set = std::make_shared<MpqArchiveSet>();
    set->data_ = *data;
    if (locale.empty()) {
        const auto locales = mpq_locales(*data);
        const auto en = std::find_if(locales.begin(), locales.end(), [](const std::string& l) { return iequals(l, "enUS"); });
        if (en != locales.end())
            set->locale_ = *en;
        else if (!locales.empty())
            set->locale_ = locales.front();
    } else {
        set->locale_ = locale;
    }
    for (const auto& path : mpq_search_order(*data, set->locale_)) {
        std::error_code ec;
        const auto relative = std::filesystem::relative(path, *data, ec);
        std::string name = generic_path_utf8(ec ? path.filename() : relative);
        try {
            set->archives_.push_back({std::move(name), MpqArchive::open(path)});
        } catch (const std::exception& e) {
            log::warn("MPQ archives: {} left out: {}", path_utf8(path), e.what());
        }
    }
    if (set->archives_.empty()) throw std::runtime_error(path_utf8(*data) + ": no MPQ archive opens");
    log::info("MPQ archives: {} in {}{}{}", set->archives_.size(), path_utf8(*data),
              set->locale_.empty() ? "" : ", locale ", set->locale_);
    return set;
}

std::optional<std::vector<std::byte>> MpqArchiveSet::read(std::string_view name) const {
    for (const Archive& a : archives_) {
        switch (a.mpq.entry(name)) {
        case MpqArchive::Entry::Present: return a.mpq.read(name);
        case MpqArchive::Entry::Deleted: return std::nullopt;
        case MpqArchive::Entry::Missing: break;
        }
    }
    return std::nullopt;
}

const MpqArchiveSet::Archive* MpqArchiveSet::source(std::string_view name) const {
    for (const Archive& a : archives_) {
        switch (a.mpq.entry(name)) {
        case MpqArchive::Entry::Present: return &a;
        case MpqArchive::Entry::Deleted: return nullptr;
        case MpqArchive::Entry::Missing: break;
        }
    }
    return nullptr;
}

std::vector<std::string> MpqArchiveSet::listed_names() const {
    std::unordered_map<std::string, std::string> seen; // upper case, with '\\' -> as first listed
    for (const Archive& a : archives_)
        for (std::string& n : a.mpq.listfile()) {
            std::string key = upper(n);
            std::replace(key.begin(), key.end(), '/', '\\');
            seen.try_emplace(std::move(key), std::move(n));
        }
    std::vector<std::string> out;
    out.reserve(seen.size());
    for (auto& [key, name] : seen) out.push_back(std::move(name));
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return upper(a) < upper(b); });
    return out;
}

namespace {

struct GlobalSet {
    std::mutex mutex;
    std::filesystem::path folder;
    std::string locale;
    std::shared_ptr<const MpqArchiveSet> set;
    bool tried = false;
};

GlobalSet& global_set() {
    static GlobalSet g;
    return g;
}

} // namespace

void set_mpq_folder(const std::filesystem::path& folder, std::string_view locale) {
    GlobalSet& g = global_set();
    std::lock_guard lock(g.mutex);
    if (folder == g.folder && locale == g.locale) return;
    g.folder = folder;
    g.locale = locale;
    g.set.reset();
    g.tried = false;
}

std::shared_ptr<const MpqArchiveSet> mpq_archives() {
    GlobalSet& g = global_set();
    std::lock_guard lock(g.mutex);
    if (g.folder.empty()) return nullptr;
    if (!g.tried) {
        g.tried = true;
        try {
            g.set = MpqArchiveSet::open(g.folder, g.locale);
        } catch (const std::exception& e) {
            log::warn("MPQ archives (m2/assets.txt): {}", e.what());
        }
    }
    return g.set;
}

} // namespace hailstone::assets
