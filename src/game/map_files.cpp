#include "game/map_files.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <system_error>

#include "core/byte_io.h"
#include "core/game_dir.h"
#include "core/native_world.h"
#include "game/map_data.h"

namespace hailstone::game {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// A file in `dir` by name in any case (map files come from Windows).
std::optional<fs::path> find_in(const fs::path& dir, const std::string& name) {
    std::error_code ec;
    fs::path exact = dir / name;
    if (fs::is_regular_file(exact, ec)) return exact;
    if (!fs::is_directory(dir, ec)) return std::nullopt;
    std::string want = lower(name);
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file(ec) && lower(e.path().filename().string()) == want) return e.path();
    return std::nullopt;
}

// A subfolder of `dir` by name in any case, or `dir` itself for "".
std::optional<fs::path> subdir(const fs::path& dir, std::string_view name) {
    std::error_code ec;
    if (dir.empty() || !fs::is_directory(dir, ec)) return std::nullopt;
    if (name.empty()) return dir;
    std::string want = lower(std::string(name));
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_directory(ec) && lower(e.path().filename().string()) == want) return e.path();
    return std::nullopt;
}

// The layers one source has in one maps directory ("" maps itself).
MapFiles look(const MapFolders& f, MapSource s, std::string_view zone, std::string_view dir) {
    MapFiles out;
    out.dir = std::string(dir);
    const auto folder = subdir(s == MapSource::Own ? f.own : s == MapSource::Global ? f.global : fs::path{}, dir);
    auto find = [&](const std::string& name) -> std::optional<fs::path> {
        if (s == MapSource::Own || s == MapSource::Global) return folder ? find_in(*folder, name) : std::nullopt;
        if (!f.game) return std::nullopt;
        std::string rel = dir.empty() ? "maps/" + name : "maps/" + std::string(dir) + "/" + name;
        if (f.game->from_overlay(rel) != (s == MapSource::Server)) return std::nullopt;
        return f.game->find(rel);
    };
    if (f.game && uses_native_world(*f.game, zone)) out.native = find(std::string(zone) + ".hsmap");
    if (out.native) {
        out.source = s;
        return out;
    }
    for (int layer = 0; layer < 4; ++layer) {
        auto& slot = out.layers[static_cast<std::size_t>(layer)];
        slot = find(map_layer_file_name(zone, layer));
        if (slot) out.source = s;
    }
    return out;
}

constexpr std::size_t kMaxLines = 500000;
constexpr std::size_t kMaxLabels = 4096;

bool valid_point(const glm::vec3& p) {
    return glm::all(glm::lessThanEqual(glm::abs(p), glm::vec3(1000000.0f)));
}
bool valid_label(const MapLabel& label) {
    return label.size >= 1 && label.size <= 3 && !label.text.empty() && label.text.size() <= 1024 &&
           label.text.find('\0') == std::string::npos && valid_point(label.pos);
}
} // namespace

bool read_native_map(std::string_view bytes, MapView& view) {
    ByteReader r(bytes.data(), bytes.size());
    try {
        if (r.fixed_string(5) != "HSMAP" || r.le<std::uint8_t>() != 1) return false;
        const auto lines = r.le<std::uint32_t>();
        const auto labels = r.le<std::uint32_t>();
        if (lines > kMaxLines || labels > kMaxLabels || 28 * lines + 20 * labels > r.remaining()) return false;
        auto point = [&] {
            const glm::vec3 world{r.f32(), r.f32(), r.f32()};
            return world_to_map(world);
        };
        auto style = [&](int& layer, std::uint32_t& color) {
            layer = r.le<std::uint8_t>();
            color = 0xff;
            for (int i = 0; i < 3; ++i) color = (color << 8) | r.le<std::uint8_t>();
            return layer <= 3;
        };
        // Parse privately so even a truncated last label leaves the old view intact.
        MapView parsed;
        for (std::uint32_t i = 0; i < lines; ++i) {
            auto& line = parsed.lines.emplace_front();
            if (!style(line.layer, line.color)) return false;
            line.start = point();
            line.end = point();
            if (!valid_point(line.start) || !valid_point(line.end)) return false;
        }
        for (std::uint32_t i = 0; i < labels; ++i) {
            auto& label = parsed.labels.emplace_front();
            if (!style(label.layer, label.color)) return false;
            label.pos = point();
            label.size = r.le<std::uint8_t>();
            const auto length = r.le<std::uint16_t>();
            if (length == 0 || length > 1024) return false;
            label.text = r.fixed_string(length);
            if (label.text.size() != length || !valid_label(label)) return false;
            label.id = ++parsed.next_label_id;
        }
        if (!r.empty()) return false;
        view.clear();
        view.lines.swap(parsed.lines);
        view.labels.swap(parsed.labels);
        view.next_label_id = parsed.next_label_id;
        view.relayout = true;
        return true;
    } catch (const std::out_of_range&) {
        return false;
    }
}

std::optional<std::string> write_native_map(const MapView& view) {
    if (view.lines.size() > kMaxLines || view.labels.size() > kMaxLabels) return std::nullopt;
    ByteWriter w;
    w.fixed_string("HSMAP", 5);
    w.le<std::uint8_t>(1);
    w.le(static_cast<std::uint32_t>(view.lines.size()));
    w.le(static_cast<std::uint32_t>(view.labels.size()));
    auto style = [&](int layer, std::uint32_t color) {
        w.le(static_cast<std::uint8_t>(layer));
        for (int shift : {16, 8, 0}) w.le(static_cast<std::uint8_t>(color >> shift));
        return layer >= 0 && layer <= 3;
    };
    auto point = [&](const glm::vec3& map) {
        const auto p = map_to_world(map);
        w.f32(p.x);
        w.f32(p.y);
        w.f32(p.z);
    };
    // Oldest first on disk preserves the painting order after edits and reloads.
    for (auto it = view.lines.rbegin(); it != view.lines.rend(); ++it) {
        if (!style(it->layer, it->color) || !valid_point(it->start) || !valid_point(it->end)) return std::nullopt;
        point(it->start);
        point(it->end);
    }
    for (auto it = view.labels.rbegin(); it != view.labels.rend(); ++it) {
        if (!style(it->layer, it->color) || !valid_label(*it)) return std::nullopt;
        point(it->pos);
        w.le(static_cast<std::uint8_t>(it->size));
        w.le(static_cast<std::uint16_t>(it->text.size()));
        w.fixed_string(it->text, it->text.size());
    }
    return std::string(reinterpret_cast<const char*>(w.data().data()), w.size());
}

const char* map_source_name(MapSource s) {
    switch (s) {
    case MapSource::Own: return "own";
    case MapSource::Server: return "server";
    case MapSource::Global: return "global";
    case MapSource::Game: return "game";
    case MapSource::None: break;
    }
    return "none";
}

MapFiles find_map_files(const MapFolders& f, std::string_view zone, std::string_view skin) {
    if (map_layer_file_name(zone, 0).empty()) return {}; // not a zone short name: no file of it is read
    std::vector<std::string_view> dirs;
    if (!skin.empty()) dirs.push_back(skin);
    dirs.push_back({});
    for (std::string_view dir : dirs)
        for (MapSource s : {MapSource::Own, MapSource::Server, MapSource::Global, MapSource::Game})
            if (MapFiles m = look(f, s, zone, dir); m.source != MapSource::None) return m;
    return {};
}

std::vector<std::string> map_skins(const MapFolders& f) {
    std::map<std::string, std::string> by_lower; // the first source's spelling
    auto add = [&](std::string name) {
        if (name.empty() || name[0] == '.') return;
        by_lower.try_emplace(lower(name), std::move(name));
    };
    std::error_code ec;
    for (const fs::path& root : {f.own, f.global})
        if (!root.empty() && fs::is_directory(root, ec))
            for (const auto& e : fs::directory_iterator(root, ec))
                if (e.is_directory(ec)) add(e.path().filename().string());
    if (f.game)
        for (auto& d : f.game->list_dirs("maps")) add(std::move(d));
    std::vector<std::string> out;
    for (auto& [k, v] : by_lower) out.push_back(std::move(v));
    return out;
}

} // namespace hailstone::game
