#include "assets/mpq/mpq_archive_set.h"

#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <unordered_map>

#include "assets/file_ids.h"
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

std::shared_ptr<const MpqArchiveSet> MpqArchiveSet::open(const std::filesystem::path& folder, std::string_view locale,
                                                         const CascFolder& casc) {
    auto set = std::make_shared<MpqArchiveSet>();
    set->numbered_ = std::make_shared<Numbered>();
    set->locale_ = locale;
    if (!folder.empty() || casc.folder.empty()) set->open_archives(folder, locale);
    if (!casc.folder.empty()) {
        try {
            set->casc_ = platform::CascStorage::open(casc.folder, casc.product, set->locale_);
            log::info("CASC install: {}{}{}", path_utf8(casc.folder), casc.product.empty() ? "" : ", product ",
                      casc.product);
        } catch (const std::exception& e) {
            if (set->archives_.empty()) throw;
            log::warn("CASC install left out: {}", e.what());
        }
    }
    if (set->archives_.empty() && !set->casc_)
        throw std::runtime_error(path_utf8(set->data_) + ": no MPQ archive opens");
    return set;
}

void MpqArchiveSet::open_archives(const std::filesystem::path& folder, std::string_view locale) {
    const auto data = mpq_data_folder(folder);
    if (!data) throw std::runtime_error(path_utf8(folder) + ": not a folder");
    MpqArchiveSet* set = this;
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
    if (!set->archives_.empty())
        log::info("MPQ archives: {} in {}{}{}", set->archives_.size(), path_utf8(*data),
                  set->locale_.empty() ? "" : ", locale ", set->locale_);
}

// The listed names by the number their file names are, read once.
struct MpqArchiveSet::Numbered {
    std::once_flag once;
    std::unordered_map<std::uint32_t, std::string> names;
};

namespace {

// The first archive in search order that has `name` by that name, or null: none does (`deleted` false), or the first
// that knows it holds a delete marker (`deleted` true).
const MpqArchiveSet::Archive* holder(const std::vector<MpqArchiveSet::Archive>& archives, std::string_view name,
                                     bool& deleted) {
    deleted = false;
    for (const MpqArchiveSet::Archive& a : archives) {
        switch (a.mpq.entry(name)) {
        case MpqArchive::Entry::Present: return &a;
        case MpqArchive::Entry::Deleted: deleted = true; return nullptr;
        case MpqArchive::Entry::Missing: break;
        }
    }
    return nullptr;
}

} // namespace

const MpqArchiveSet::Archive* MpqArchiveSet::numbered_holder(std::string_view name, std::string& real) const {
    // A name file_id_name made, or another whose file name is a number (a modified client's tables name such files
    // "retail\\<folder>\\5926159.m2"): the file listed as that number.
    auto id = file_id_of(name);
    if (!id) id = file_name_number(name);
    if (!id) return nullptr;
    auto listed = numbered_name(*id);
    if (!listed) return nullptr;
    bool deleted = false;
    const Archive* a = holder(archives_, *listed, deleted);
    if (a) real = std::move(*listed);
    return a;
}

std::optional<std::vector<std::byte>> MpqArchiveSet::read(std::string_view name) const {
    bool deleted = false;
    if (const Archive* a = holder(archives_, name, deleted)) return a->mpq.read(name);
    if (deleted) return std::nullopt;
    std::string real;
    if (const Archive* a = numbered_holder(name, real)) return a->mpq.read(real);
    if (!casc_) return std::nullopt;
    auto id = file_id_of(name);
    if (!id) id = file_name_number(name);
    return id ? casc_->read(*id) : casc_->read_named(name);
}

std::optional<std::vector<std::byte>> MpqArchiveSet::read_table(std::string_view name) const {
    bool deleted = false;
    if (const Archive* a = holder(archives_, name, deleted)) return a->mpq.read(name);
    if (deleted) return std::nullopt;
    std::string real;
    if (const Archive* a = numbered_holder(name, real)) return a->mpq.read(real);
    if (!casc_) return std::nullopt;
    auto id = file_id_of(name);
    if (!id) id = file_name_number(name);
    if (!id) return casc_->read_named(name);
    return casc_->read_zero_filling(*id);
}

bool MpqArchiveSet::in_casc(std::string_view name) const {
    if (!casc_) return false;
    bool deleted = false;
    if (holder(archives_, name, deleted) || deleted) return false;
    std::string real;
    if (numbered_holder(name, real)) return false;
    auto id = file_id_of(name);
    if (!id) id = file_name_number(name);
    return id ? casc_->has(*id) : casc_->read_named(name).has_value();
}

bool MpqArchiveSet::has_numbered(std::uint32_t id) const {
    return numbered_name(id) || (casc_ && casc_->has(id));
}

const MpqArchiveSet::Archive* MpqArchiveSet::source(std::string_view name) const {
    bool deleted = false;
    if (const Archive* a = holder(archives_, name, deleted)) return a;
    if (deleted) return nullptr;
    std::string real;
    return numbered_holder(name, real);
}

std::optional<std::string> MpqArchiveSet::numbered_name(std::uint32_t id) const {
    if (!numbered_) return std::nullopt;
    std::call_once(numbered_->once, [&] {
        for (std::string& n : listed_names())
            if (const auto number = file_name_number(n)) numbered_->names.try_emplace(*number, std::move(n));
    });
    const auto it = numbered_->names.find(id);
    if (it == numbered_->names.end()) return std::nullopt;
    return it->second;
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
    struct Setting {
        std::filesystem::path folder;
        std::string locale;
        CascFolder casc;
        std::shared_ptr<const MpqArchiveSet> set;
        bool tried = false;
        bool same(const std::filesystem::path& f, std::string_view l, const CascFolder& c) const {
            return f == folder && l == locale && c == casc;
        }
    };
    std::mutex mutex;
    Setting now;
    // The setting before, its archives kept open: a window showing boxes whose characters use different texture
    // packs goes back and forth, and opening a CASC install takes seconds.
    Setting before;
};

GlobalSet& global_set() {
    static GlobalSet g;
    return g;
}

} // namespace

void set_mpq_folder(const std::filesystem::path& folder, std::string_view locale, const CascFolder& casc) {
    GlobalSet& g = global_set();
    std::lock_guard lock(g.mutex);
    if (g.now.same(folder, locale, casc)) return;
    std::swap(g.now, g.before);
    if (g.now.same(folder, locale, casc)) return; // (back to the one before: still open)
    g.now = GlobalSet::Setting{folder, std::string(locale), casc, nullptr, false};
}

void close_mpq_archives() {
    GlobalSet& g = global_set();
    std::lock_guard lock(g.mutex);
    g.now = {};
    g.before = {};
}

std::shared_ptr<const MpqArchiveSet> mpq_archives() {
    GlobalSet& g = global_set();
    std::lock_guard lock(g.mutex);
    if (g.now.folder.empty() && g.now.casc.folder.empty()) return nullptr;
    if (!g.now.tried) {
        g.now.tried = true;
        try {
            g.now.set = MpqArchiveSet::open(g.now.folder, g.now.locale, g.now.casc);
        } catch (const std::exception& e) {
            log::warn("MPQ archives (m2/assets.txt): {}", e.what());
        }
    }
    return g.now.set;
}

} // namespace hailstone::assets
