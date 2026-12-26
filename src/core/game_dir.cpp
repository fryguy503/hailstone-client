#include "core/game_dir.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <stdexcept>
#include <type_traits>

#include "core/ascii_case.h"
#include "core/config.h"
#include "core/ini_file.h"
#include "core/path_utf8.h"

namespace hailstone {

namespace {
void require_directory(const std::filesystem::path& root) {
    if (!std::filesystem::is_directory(root))
        throw std::runtime_error("game directory not found: " + root.string());
}

// The folder part of a normalized relative path, with a trailing '/' ("" for the top).
std::string dir_prefix(std::string_view relative_dir) {
    std::string prefix = GameDir::normalize(relative_dir);
    while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
    while (!prefix.empty() && prefix.front() == '/') prefix.erase(prefix.begin());
    if (!prefix.empty()) prefix.push_back('/');
    return prefix;
}

// A native path of `prefix` followed by the UTF-8 relative name.
template <class Char>
std::filesystem::path joined_path(const std::basic_string<Char>& prefix, std::string_view name) {
    if constexpr (std::is_same_v<Char, char>) {
        std::string out;
        out.reserve(prefix.size() + name.size());
        out.append(prefix);
        out.append(name);
        return std::filesystem::path(std::move(out));
    } else {
        return std::filesystem::path(prefix + path_from_utf8(name).make_preferred().native());
    }
}
} // namespace

GameDir::GameDir() : index_(std::make_shared<const Index>()) {}

GameDir::GameDir(std::filesystem::path root) : GameDir(std::move(root), std::nullopt) {}

GameDir::GameDir(std::filesystem::path root, std::optional<std::filesystem::path> overlay)
    : base_(std::move(root)), overlay_(std::move(overlay)) {
    require_directory(base_);
    base_index_ = scan(base_, false);
    if (overlay_) overlay_index_ = scan(*overlay_, true);
    merge_locked();
}

GameDir::GameDir(const GameDir& other) {
    std::lock_guard lock(other.mutex_);
    client_defaults_ = other.client_defaults_;
    shared_file_cache_ = other.shared_file_cache_;
    base_ = other.base_;
    overlay_ = other.overlay_;
    base_index_ = other.base_index_;
    overlay_index_ = other.overlay_index_;
    classic_ = other.classic_;
    classic_index_ = other.classic_index_;
    classic_prefer_ = other.classic_prefer_;
    overlay_keep_ = other.overlay_keep_;
    overlay_links_ = other.overlay_links_;
    index_ = other.index_;
}

GameDir& GameDir::operator=(const GameDir& other) {
    if (this == &other) return *this;
    std::scoped_lock lock(mutex_, other.mutex_);
    client_defaults_ = other.client_defaults_;
    shared_file_cache_ = other.shared_file_cache_;
    base_ = other.base_;
    overlay_ = other.overlay_;
    base_index_ = other.base_index_;
    overlay_index_ = other.overlay_index_;
    classic_ = other.classic_;
    classic_index_ = other.classic_index_;
    classic_prefer_ = other.classic_prefer_;
    overlay_keep_ = other.overlay_keep_;
    overlay_links_ = other.overlay_links_;
    index_ = other.index_;
    return *this;
}

GameDir::GameDir(GameDir&& other) noexcept {
    std::lock_guard lock(other.mutex_);
    client_defaults_ = std::move(other.client_defaults_);
    shared_file_cache_ = std::move(other.shared_file_cache_);
    base_ = std::move(other.base_);
    overlay_ = std::move(other.overlay_);
    base_index_ = std::move(other.base_index_);
    overlay_index_ = std::move(other.overlay_index_);
    classic_ = std::move(other.classic_);
    classic_index_ = std::move(other.classic_index_);
    classic_prefer_ = std::move(other.classic_prefer_);
    overlay_keep_ = std::move(other.overlay_keep_);
    overlay_links_ = std::move(other.overlay_links_);
    index_ = std::move(other.index_);
    other.index_ = std::make_shared<const Index>();
}

GameDir& GameDir::operator=(GameDir&& other) noexcept {
    if (this == &other) return *this;
    std::scoped_lock lock(mutex_, other.mutex_);
    client_defaults_ = std::move(other.client_defaults_);
    shared_file_cache_ = std::move(other.shared_file_cache_);
    base_ = std::move(other.base_);
    overlay_ = std::move(other.overlay_);
    base_index_ = std::move(other.base_index_);
    overlay_index_ = std::move(other.overlay_index_);
    classic_ = std::move(other.classic_);
    classic_index_ = std::move(other.classic_index_);
    classic_prefer_ = std::move(other.classic_prefer_);
    overlay_keep_ = std::move(other.overlay_keep_);
    overlay_links_ = std::move(other.overlay_links_);
    index_ = std::move(other.index_);
    other.index_ = std::make_shared<const Index>();
    return *this;
}

void GameDir::set_client_defaults(const Config& config) {
    auto defaults = std::make_shared<IniFile>();
    constexpr std::string_view prefix = "initial.";
    for (const auto& [key, value] : config.entries()) {
        if (!key.starts_with(prefix)) continue;
        const std::string_view field = std::string_view(key).substr(prefix.size());
        const auto dot = field.find('.');
        if (dot != field.npos) defaults->set(field.substr(0, dot), field.substr(dot + 1), value);
    }
    client_defaults_ = std::move(defaults);
}

const IniFile& GameDir::client_defaults() const {
    static const IniFile empty;
    return client_defaults_ ? *client_defaults_ : empty;
}

void GameDir::set_shared_file_cache(std::shared_ptr<SharedFileCache> cache) {
    std::lock_guard lock(mutex_);
    shared_file_cache_ = std::move(cache);
}

std::shared_ptr<SharedFileCache> GameDir::shared_file_cache() const {
    std::lock_guard lock(mutex_);
    return shared_file_cache_;
}

std::shared_ptr<const GameDir::Layer> GameDir::scan(const std::filesystem::path& root, bool overlay, bool classic) {
    auto layer = std::make_shared<Layer>();
    layer->overlay = overlay;
    layer->classic = classic;
    layer->prefix = (root / "").native();
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) return layer;
    std::vector<Pending> pending;
    auto opts = std::filesystem::directory_options::skip_permission_denied;
    for (auto it = std::filesystem::recursive_directory_iterator(root, opts, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code type_ec;
        // Hailstone's own folder inside a game folder (kOwnFolder) is not walked. An overlay is a folder of
        // Hailstone's already (servers/<id>/assets), so it is walked whole.
        if (!overlay && it.depth() == 0 && it->is_directory(type_ec)) {
            const std::u8string name = it->path().filename().u8string();
            if (iequals(std::string_view(reinterpret_cast<const char*>(name.data()), name.size()), kOwnFolder)) {
                it.disable_recursion_pending();
                continue;
            }
        }
        if (!it->is_regular_file(type_ec)) continue;
        // (as UTF-8: generic_string() could throw for a file name, and then no folder with it would open)
        const auto rel_path = std::filesystem::relative(it->path(), root, type_ec);
        if (type_ec) continue;
        std::string rel = generic_path_utf8(rel_path);
        const std::string key = normalize(rel);
        // A symlink (fs::relative resolves it) does not sit at <root>/<relative>: keep its own path.
        std::filesystem::path own;
        const std::filesystem::path* own_path = nullptr;
        if (joined_path(layer->prefix, rel).native() != it->path().native()) {
            own = it->path();
            own_path = &own;
        }
        stage_file(*layer, pending, key, rel, own_path);
    }
    finish_layer(*layer, pending);
    return layer;
}

void GameDir::stage_file(Layer& layer, std::vector<Pending>& pending, std::string_view key, std::string_view name,
                         const std::filesystem::path* own_path) {
    const auto key_at = static_cast<std::uint32_t>(layer.names.size());
    layer.names.append(key.data(), key.size());
    std::uint32_t relative_at = key_at;
    if (name != key) {
        relative_at = static_cast<std::uint32_t>(layer.names.size());
        layer.names.append(name.data(), name.size());
    }
    File file;
    file.relative_at = relative_at;
    if (own_path) {
        file.own_path = static_cast<std::uint32_t>(layer.own_paths.size());
        layer.own_paths.push_back(*own_path);
    }
    pending.push_back(Pending{key_at, static_cast<std::uint32_t>(key.size()), file});
}

void GameDir::finish_layer(Layer& layer, const std::vector<Pending>& pending) {
    layer.names.shrink_to_fit();
    layer.own_paths.shrink_to_fit();
    layer.files.reserve(pending.size());
    const std::string_view names = layer.names;
    for (const Pending& p : pending) layer.files.emplace(names.substr(p.key_at, p.key_size), p.file);
}

std::string_view GameDir::Layer::relative(std::string_view key, const File& f) const {
    return std::string_view(names).substr(f.relative_at, key.size());
}

std::filesystem::path GameDir::Layer::path(std::string_view key, const File& f) const {
    if (f.own_path != kNoOwnPath) return own_paths[f.own_path];
    return joined_path(prefix, relative(key, f));
}

// Rebuilds index_ from the layer indexes; the caller holds mutex_ (or is the constructor).
void GameDir::merge_locked() {
    auto merged = std::make_shared<Index>();
    const std::size_t base_size = base_index_ ? base_index_->files.size() : 0;
    const std::size_t overlay_size = overlay_index_ ? overlay_index_->files.size() : 0;
    merged->files.reserve(base_size + overlay_size);
    auto add = [&merged](const std::shared_ptr<const Layer>& layer, const PreferRule* keep) {
        if (!layer) return;
        merged->layers.push_back(layer);
        for (const auto& [key, file] : layer->files) {
            if (keep && !(*keep)(key)) continue;
            merged->files.emplace(key, Found{layer.get(), file});
        }
    };
    add(overlay_index_, overlay_keep_ ? &overlay_keep_ : nullptr);
    if (overlay_) add(overlay_links_, overlay_keep_ ? &overlay_keep_ : nullptr);
    // emplace keeps what a higher layer put there first.
    if (classic_prefer_) add(classic_index_, &classic_prefer_);
    add(base_index_, nullptr);
    add(classic_index_, nullptr);
    index_ = std::move(merged);
}

std::shared_ptr<const GameDir::Index> GameDir::index() const {
    std::lock_guard lock(mutex_);
    return index_;
}

std::optional<std::filesystem::path> GameDir::overlay() const {
    std::lock_guard lock(mutex_);
    return overlay_;
}

std::optional<std::filesystem::path> GameDir::classic() const {
    std::lock_guard lock(mutex_);
    return classic_;
}

std::vector<std::filesystem::path> GameDir::roots() const {
    std::lock_guard lock(mutex_);
    std::vector<std::filesystem::path> out;
    if (overlay_) out.push_back(*overlay_);
    if (!base_.empty()) out.push_back(base_);
    if (classic_) out.push_back(*classic_);
    return out;
}

void GameDir::set_base(std::filesystem::path root) {
    require_directory(root);
    auto index = scan(root, false);
    std::lock_guard lock(mutex_);
    base_ = std::move(root);
    base_index_ = std::move(index);
    merge_locked();
}

void GameDir::set_overlay(std::optional<std::filesystem::path> overlay) {
    std::shared_ptr<const Layer> index;
    if (overlay) index = scan(*overlay, true);
    std::lock_guard lock(mutex_);
    overlay_ = std::move(overlay);
    overlay_index_ = std::move(index);
    merge_locked();
}

void GameDir::take_overlay(const GameDir& from) {
    if (this == &from) return;
    std::scoped_lock lock(mutex_, from.mutex_);
    overlay_ = from.overlay_;
    overlay_index_ = from.overlay_index_;
    overlay_keep_ = from.overlay_keep_;
    overlay_links_ = from.overlay_links_;
    if (base_index_ == from.base_index_ && classic_index_ == from.classic_index_) index_ = from.index_;
    else merge_locked(); // this one's other layers were read again since the copy
}

void GameDir::set_classic(std::optional<std::filesystem::path> classic, PreferRule prefer) {
    std::shared_ptr<const Layer> index;
    if (classic) index = scan(*classic, false, true);
    std::lock_guard lock(mutex_);
    classic_ = std::move(classic);
    classic_index_ = std::move(index);
    classic_prefer_ = std::move(prefer);
    merge_locked();
}

void GameDir::set_overlay_filter(PreferRule keep) {
    std::lock_guard lock(mutex_);
    overlay_keep_ = std::move(keep);
    merge_locked();
}

void GameDir::set_overlay_links(std::vector<OverlayLink> links) {
    std::shared_ptr<const Layer> layer;
    if (!links.empty()) {
        auto built = std::make_shared<Layer>();
        built->overlay = true;
        std::vector<Pending> pending;
        pending.reserve(links.size());
        for (const auto& link : links) {
            const std::string key = normalize(link.relative);
            stage_file(*built, pending, key, link.relative, &link.path);
        }
        finish_layer(*built, pending);
        layer = std::move(built);
    }
    std::lock_guard lock(mutex_);
    overlay_links_ = std::move(layer);
    merge_locked();
}

void GameDir::rescan() {
    std::filesystem::path base;
    std::optional<std::filesystem::path> overlay, classic;
    {
        std::lock_guard lock(mutex_);
        base = base_;
        overlay = overlay_;
        classic = classic_;
    }
    std::shared_ptr<const Layer> base_index = base.empty() ? nullptr : scan(base, false);
    std::shared_ptr<const Layer> overlay_index = overlay ? scan(*overlay, true) : nullptr;
    std::shared_ptr<const Layer> classic_index = classic ? scan(*classic, false, true) : nullptr;
    std::lock_guard lock(mutex_);
    base_index_ = std::move(base_index);
    overlay_index_ = std::move(overlay_index);
    classic_index_ = std::move(classic_index);
    merge_locked();
}

std::string GameDir::normalize(std::string_view relative) {
    std::string out;
    out.reserve(relative.size());
    for (char c : relative) {
        if (c == '\\') c = '/';
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

std::optional<std::filesystem::path> GameDir::find(std::string_view relative) const {
    auto idx = index();
    auto it = idx->files.find(normalize(relative));
    if (it == idx->files.end()) return std::nullopt;
    return it->second.layer->path(it->first, it->second.file);
}

bool GameDir::exists(std::string_view relative) const {
    auto idx = index();
    return idx->files.contains(normalize(relative));
}

std::optional<std::filesystem::path> GameDir::find_base(std::string_view relative) const {
    std::shared_ptr<const Layer> layer;
    {
        std::lock_guard lock(mutex_);
        layer = base_index_;
    }
    if (!layer) return std::nullopt;
    const std::string key = normalize(relative);
    auto it = layer->files.find(key);
    if (it == layer->files.end()) return std::nullopt;
    return layer->path(it->first, it->second);
}

std::optional<std::filesystem::path> GameDir::find_below_overlay(std::string_view relative) const {
    const std::string key = normalize(relative);
    std::lock_guard lock(mutex_);
    auto lookup = [&key](const std::shared_ptr<const Layer>& layer) -> std::optional<std::filesystem::path> {
        if (!layer) return std::nullopt;
        auto it = layer->files.find(key);
        if (it == layer->files.end()) return std::nullopt;
        return layer->path(it->first, it->second);
    };
    // merge_locked's order without the overlay.
    if (classic_index_ && classic_prefer_ && classic_prefer_(key))
        if (auto path = lookup(classic_index_)) return path;
    if (auto path = lookup(base_index_)) return path;
    if (auto path = lookup(classic_index_)) return path;
    return std::nullopt;
}

bool GameDir::from_overlay(std::string_view relative) const {
    auto idx = index();
    auto it = idx->files.find(normalize(relative));
    return it != idx->files.end() && it->second.layer->overlay;
}

bool GameDir::from_classic(std::string_view relative) const {
    auto idx = index();
    auto it = idx->files.find(normalize(relative));
    return it != idx->files.end() && it->second.layer->classic;
}

std::optional<std::vector<std::byte>> GameDir::read(std::string_view relative) const {
    auto path = find(relative);
    if (!path) return std::nullopt;
    return read_file(*path);
}

std::vector<GameDir::Entry> GameDir::list(std::string_view relative_dir) const {
    const std::string prefix = dir_prefix(relative_dir);
    std::map<std::string, Entry> sorted;
    // Held here: a temporary in the loop's range would die before the walk (and a rebuild could free the map).
    const auto idx = index();
    for (const auto& [key, found] : idx->files) {
        if (!key.starts_with(prefix)) continue;
        if (key.find('/', prefix.size()) != std::string::npos) continue;
        const Layer& layer = *found.layer;
        const std::string_view rel = layer.relative(key, found.file);
        sorted.emplace(std::string(key),
                       Entry{std::string(rel.substr(prefix.size())), std::string(rel), layer.path(key, found.file)});
    }
    std::vector<Entry> out;
    out.reserve(sorted.size());
    for (auto& [key, entry] : sorted) out.push_back(std::move(entry));
    return out;
}

std::vector<std::string> GameDir::list_dirs(std::string_view relative_dir) const {
    const std::string prefix = dir_prefix(relative_dir);
    // lower-cased name -> spelling; the overlay's spelling wins over the base's
    std::map<std::string, std::pair<bool, std::string>> sorted;
    // Held here: a temporary in the loop's range would die before the walk (and a rebuild could free the map).
    const auto idx = index();
    for (const auto& [key, found] : idx->files) {
        if (!key.starts_with(prefix)) continue;
        auto slash = key.find('/', prefix.size());
        if (slash == std::string::npos) continue;
        const Layer& layer = *found.layer;
        const std::string_view rel = layer.relative(key, found.file);
        std::string lower(key.substr(prefix.size(), slash - prefix.size()));
        std::string name(rel.substr(prefix.size(), slash - prefix.size()));
        auto [it, added] = sorted.emplace(std::move(lower), std::pair{layer.overlay, name});
        if (!added && layer.overlay && !it->second.first) it->second = {true, name};
    }
    std::vector<std::string> out;
    out.reserve(sorted.size());
    for (auto& [lower, named] : sorted) out.push_back(std::move(named.second));
    return out;
}

std::optional<std::vector<std::byte>> read_file(const std::filesystem::path& path, std::uint64_t max_size) {
    // Only a regular file: a directory has no bytes to read, and a FIFO would block the open and has no size.
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return std::nullopt;
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return std::nullopt;
    const std::streamoff end = f.tellg();
    if (end < 0 || static_cast<std::uint64_t>(end) > max_size) return std::nullopt;
    const auto size = static_cast<std::size_t>(end);
    std::vector<std::byte> data(size);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    if (!f) return std::nullopt;
    return data;
}

} // namespace hailstone
