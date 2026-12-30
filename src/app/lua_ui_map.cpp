// The map: MapViewWnd (CMapViewWnd), MapToolbarWnd (CMapToolbarWnd), EditLabelWnd (CEditLabelWnd) and the map's
// own drawing and mouse, hs.DrawMap / MapZoom / MapMouseDown / MapMouseUp / MapPanReset / MapRightClick
// (for the packs' map.lua and maptoolbar.lua). The map's
// state and rules are game/map_data.h (MapViewMap); this file reads and writes the map files, keeps the window
// settings in the character's UI ini as CMapViewWnd::LoadIniInfo / StoreIniInfo do, and draws as
// MapViewMap::Draw @0x6cd4a0 draws:
//   - the lines in their colours, yellow (0xffffff00) when hovered (editing), marked (editing) or in the lasso;
//   - the line being walked, from its last point to the player, in the current colour;
//   - the find path (PlayerPath, game/player_path.h) from the player to the destination with an X there, else a
//     failed find's X, else the selected label's X;
//   - each label's 3-pixel cross and, with Labels on, a leader line and its text where the label placement put it
//     (FontsArray[size - 1], wrapped at 300 pixels); hovered or marked, yellow and shown even with Labels off;
//   - group members as an X in the group colour (alpha 0xbf, 0xff and named when hovered);
//   - the player: with Sense Heading above 190 an arrow along the heading, else a plus;
//   - "Range = n" in black at the bottom right (FontsArray[1]).
// The map shows only these: no other players, NPCs or the target (the XML's ShowPCsButton, ShowNPCsButton and
// CustomFilterEditbox have no code behind them in RoF2's CMapViewWnd, whose 40 child lookups skip them). A server's
// plugin may add spawns (ServerExtension::map_spawn), as that server's own client does: a plus in its colour, named
// like the labels; the minimap and the zone map show them too.
//
// Pixels are the original's: the render area's size in XML pixels; DrawMap's scale argument (the window's) puts
// them on the screen.

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui_map_clock.h"
#include "app/lua_ui_map_io.h"
#include "app/lua_ui_map_overlay.h"
#include "app/lua_ui_windows.h"
#include "app/map_pick.h"
#include "app/ui_input.h"
#include "core/file_writer.h"
#include "core/ascii_case.h"
#include "core/atomic_file.h"
#include "core/frame_sections.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/ui_revision.h"
#include "game/eq_names.h"
#include "game/atlas.h"
#include "game/combat.h"
#include "game/coords.h"
#include "game/doors.h"
#include "game/map_data.h"
#include "game/map_files.h"
#include "game/mechanics/abilities.h"
#include "game/mechanics/character.h"
#include "game/sine_table.h"
#include "game/slash_commands.h"
#include "game/server_ext.h"
#include "game/world_state.h"
#include "game/zone_names.h"
#include "game/zone_routes.h"
#include "mq/map_filter.h"
#include "mq/spawn_search.h"
#include "net/game_connection.h"
#include "plugin/lua_keep.h"
#include "ui/dev_screens.h"
#include "ui/lua/lua_host.h"
#include "ui/text_floor.h"
#include "ui/ui_ini.h"
#include "ui/lua/paint_tracking.h"

namespace hailstone::app {

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kHighlight = 0xffffff00; // MapViewMap::Draw's highlight colour
constexpr std::uint32_t kEqStrManualZoom = 5459; // "Manually zooming and panning is disabled ..."
constexpr std::uint32_t kEqStrRange = 6730;      // "Range = %1"
constexpr std::uint32_t kEqStrSaved = 12322;     // "%1 saved."
constexpr std::uint32_t kEqStrNoJoin = 0x3ad0;   // JoinLinesAtIntersect's refusal
constexpr int kSenseHeading = 40;
constexpr int kToggleFindWindow = 0x162;         // __ExecuteCmd: the Find window (MVW_Find)
constexpr int kToggleZoneGuide = 0x1c6;          // __ExecuteCmd: the zone guide (MVW_MapZoneGuide)

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The EQ fonts by CXWndManager::FontsArray index: the XML <Font> numbers. Font 0 is not loaded here; it is drawn
// as font 1 (docs/unknowns.md).
constexpr std::array<float, 7> kFontPixels = {10, 10, 12, 13, 14, 16, 20};

struct MapFont {
    ImFont* font = nullptr;
    float scale = 1.0f; // ImGui pixels per original pixel (the font is rasterized at the display scale)
    float height = 12.0f; // in original pixels
};

// File offsets stay in original pixels. Only the drawn font and its measured box follow the Font Size option and the
// text floor.
MapFont map_font(int index, float scale = 0.0f) {
    const int n = std::clamp(index, 1, 6);
    MapFont f;
    f.font = ui::ui_font(n);
    f.height = kFontPixels[static_cast<std::size_t>(n)];
    if (scale > 0.0f) {
        const float pixels = f.font ? f.height * scale * ui::text_scale() : ImGui::GetFontSize();
        f.height = ui::floor_text_px(pixels, ui::text_floor_px()) / scale;
    }
    if (f.font) f.scale = f.font->LegacySize / f.height;
    return f;
}

float text_width(const MapFont& f, std::string_view text) {
    if (!f.font || !ImGui::GetCurrentContext()) return static_cast<float>(text.size()) * f.height * 0.5f;
    return f.font->CalcTextSizeA(f.font->LegacySize, FLT_MAX, 0.0f, text.data(), text.data() + text.size()).x / f.scale;
}

// GetTextExtent / GetHeight of FontsArray[size - 1].
std::pair<int, int> measure_label(std::string_view text, int size) {
    MapFont f = map_font(size - 1);
    return {static_cast<int>(std::lround(text_width(f, text))), static_cast<int>(std::lround(f.height))};
}

// A reader can outlive both the window and the host. GameDir copies share the immutable file index.
struct MapRoots {
    fs::path own;
    std::optional<GameDir> assets;
    fs::path global;

    game::MapFolders folders() const { return {own, assets ? &*assets : nullptr, global}; }
};

struct LayerRequest {
    MapRoots roots;
    std::string zone, skin;
    bool current_zone;
};

struct LayerResult {
    std::unique_ptr<game::MapView> parsed;
    bool complete;
    bool native;
};

std::optional<std::string> read_layer(const fs::path& path) {
    auto text = read_text_file(path); // the queued save, or settle it on the reader
    if (!text) return std::nullopt;
    // "rt": CR LF reads as LF.
    std::size_t n = 0;
    for (std::size_t i = 0; i < text->size(); ++i)
        if (!((*text)[i] == '\r' && i + 1 < text->size() && (*text)[i + 1] == '\n')) (*text)[n++] = (*text)[i];
    text->resize(n);
    return text;
}

// Called only by the reader. No ImGui or font access here.
bool read_layers(core::FileWriter& writer, const LayerRequest& request, game::MapView& out, bool& native) {
    const auto& roots = request.roots;
    const auto& zone = request.zone;
    const auto& skin = request.skin;
    // A first save may still be creating the directory. Settle before deciding which source owns all four files.
    if (!roots.own.empty() && !game::map_layer_file_name(zone, 0).empty()) {
        // find_map_files falls back to Default even when a pack is selected.
        for (int layer = -1; layer < 4; ++layer) {
            const auto name = layer < 0 ? zone + ".hsmap" : game::map_layer_file_name(zone, layer);
            if (!skin.empty()) writer.settle(roots.own / skin / name);
            writer.settle(roots.own / name);
        }
    }
    const auto files = game::find_map_files(roots.folders(), zone, skin);
    bool complete = true;
    native = files.native.has_value();
    if (files.native) {
        // Binary records may contain CR LF. Never normalize them as text layers.
        constexpr std::size_t max_bytes = 18 * 1024 * 1024;
        std::error_code ec;
        const auto size = fs::file_size(*files.native, ec);
        auto bytes = !ec && size <= max_bytes ? read_file_head(*files.native, static_cast<std::size_t>(size) + 1)
                                               : std::nullopt;
        if (!bytes || bytes->size() != size || !game::read_native_map(*bytes, out)) {
            log::warn("map: could not read native map for {} from the {} maps", zone, game::map_source_name(files.source));
            return false;
        }
    } else out.load([&](int layer) -> std::optional<std::string> {
        const auto& f = files.layers[static_cast<std::size_t>(layer)];
        if (!f) return std::nullopt; // optional layer absent in this pack
        auto text = read_layer(*f);
        if (!text) {
            // An indexed file may have disappeared. Show the rest without saving over missing data.
            complete = false;
            log::warn("map: could not read layer {} for {} from the {} maps", layer, zone, game::map_source_name(files.source));
        }
        return text;
    }, {});
    if (files.source != game::MapSource::None)
        log::debug("map: {} from the {} maps ({})", zone, game::map_source_name(files.source),
                   files.dir.empty() ? "maps" : files.dir);
    if (!request.current_zone) {
        // CMapViewWnd_LoadZoneMap for another zone (0x6c8fc0): the ends' extremes, 0 included.
        glm::vec2 lo(0.0f), hi(0.0f);
        for (const auto& line : out.lines)
            for (const glm::vec3& point : {line.start, line.end}) {
                lo = glm::min(lo, glm::vec2(point));
                hi = glm::max(hi, glm::vec2(point));
            }
        out.set_zone_extents(static_cast<int>(lo.x), static_cast<int>(hi.x), static_cast<int>(lo.y), static_cast<int>(hi.y));
    }
    return complete;
}

template <class T> bool ready(const std::future<T>& job) {
    return job.valid() && job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

ImU32 color(std::uint32_t argb, int alpha = -1) {
    std::uint32_t a = alpha >= 0 ? static_cast<std::uint32_t>(alpha) : (argb >> 24);
    return IM_COL32((argb >> 16) & 0xff, (argb >> 8) & 0xff, argb & 0xff, a);
}

// A colour with its alpha scaled by Auto Z's fade (MapView::z_fade).
ImU32 faded(ImU32 c, float f) {
    if (f >= 1.0f) return c;
    auto a = static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xff);
    return (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(std::lround(a * f)) << IM_COL32_A_SHIFT);
}

float segment_distance(float px, float py, float ax, float ay, float bx, float by) {
    // MapViewMap::Draw's line hover (0x6cd9fb..): the projection on the segment, the nearer end past it.
    float dx = bx - ax, dy = by - ay;
    float t = (px - ax) * dx + (py - ay) * dy;
    float ex = px - ax, ey = py - ay;
    if (t > 0.0f) {
        float len = dx * dx + dy * dy;
        if (t < len) {
            ex = px - (t / len * dx + ax);
            ey = py - (t / len * dy + ay);
        } else {
            ex = px - bx;
            ey = py - by;
        }
    }
    return std::sqrt(ex * ex + ey * ey);
}

bool parse_bool(const std::optional<std::string>& v, bool fallback) {
    if (!v || v->empty()) return fallback;
    char c = (*v)[0];
    return c == 't' || c == 'T' || c == '1';
}

int parse_int(const std::optional<std::string>& v, int fallback) {
    if (!v) return fallback;
    return std::atoi(v->c_str());
}

// ---------------------------------------------------------------- the shared state

struct MapLineBounds {
    glm::vec2 low, high;

    bool excludes(const glm::vec3& a, const glm::vec3& b) const {
        return std::max(a.x, b.x) < low.x || std::min(a.x, b.x) > high.x ||
               std::max(a.y, b.y) < low.y || std::min(a.y, b.y) > high.y;
    }
    bool contains(const MapLineBounds& other) const {
        return low.x <= other.low.x && low.y <= other.low.y && high.x >= other.high.x && high.y >= other.high.y;
    }
};

struct MapKeep; // the spawns' marks a view keeps between two looks (below, map_markers)
// The views with marks of their own; the first two are also MapState::pick_views' entries.
enum MapViewIndex : std::size_t { kZoneMapView = 0, kMinimapView = 1, kMapWindowView = 2, kMapViews = 3 };

// Hailstone's breadcrumb trail. The map window samples the player's feet even while closed.
// The views only read this history, so opening the map cannot double the sampling rate.
struct BreadcrumbTrail {
    using Clock = std::chrono::steady_clock;
    static constexpr auto lifetime = std::chrono::seconds(30);
    static constexpr auto interval = std::chrono::milliseconds(100);
    struct Point {
        glm::vec3 pos;
        Clock::time_point time;
    };
    bool enabled = false;
    std::array<Point, lifetime / interval> points{};
    std::size_t next = 0, count = 0;

    void clear() { count = 0; }
    const Point& newest(std::size_t i) const { return points[(next + points.size() - 1 - i) % points.size()]; }

    void sample(glm::vec3 pos) {
        const auto now = ScopedMapClockForTest::read();
        while (count && now - newest(count - 1).time >= lifetime) --count;
        if (count) {
            const auto& last = newest(0);
            const glm::vec2 delta = glm::vec2(pos - last.pos);
            if (now - last.time < interval || glm::dot(delta, delta) < 4.0f * 4.0f) return;
        }
        points[next] = {pos, now};
        next = (next + 1) % points.size();
        count = std::min(count + 1, points.size());
    }
};

struct MapState {
    core::FileWriter& files = ScopedMapFilesForTest::current();
    game::MapView view;
    BreadcrumbTrail trail;
    std::optional<MapLineBounds> minimap_bounds;
    std::uint64_t minimap_line_revision = 0;
    std::vector<const game::MapLine*> minimap_lines;
    std::string zone;      // the zone whose map is loaded (CMapViewWnd +0x260 szZoneName)
    bool box_valid = false; // the scene's bounds have replaced the fallback
    bool editing = false;  // +0x354: the toolbar was opened from the map (the map is saved when it changes)
    bool automap = false;  // +0x228
    // OnProcessFrame's automap memory (0xb32f00.., 0xb32ee8): the last position and slope.
    float last_x = -424242.0f, last_y = -424242.0f, last_z = -424242.0f;
    double last_slope = -5000.0;
    // The maps directory (CEQSuiteTextureLoader skin 3, "Main" "MapSkin"): "" for maps\ itself.
    std::string skin;
    ComboData skins{{"Default"}, 0};
    struct SkinList { std::vector<std::string> maps, atlas; };
    std::future<SkinList> skin_scan;
    std::shared_ptr<const LayerRequest> request;
    std::future<LayerResult> layers;
    std::uint64_t layer_generation = 0;
    bool native_map = false;
    bool layers_ready = false; // never save or edit a placeholder or an incomplete read
    bool can_edit() const { return layers_ready && !zone.empty(); }
    // The settings file, and where map edits are written: the server's maps folder (UiHost::maps_dir), else maps/
    // in the character's folder.
    ui::UiIni* ini = nullptr;
    fs::path user_dir;
    fs::path maps_dir;
    // The search (MVW_SearchBox / MVW_SearchList).
    std::string search;
    bool search_shown = false;
    ListData search_rows;
    std::vector<int> search_ids;
    std::string min_z_text = "10", max_z_text = "10";
    // The edit label window (CEditLabelWnd_Setup): a new label, or the marked one.
    bool label_new = true;
    int label_id = 0;
    std::string label_text;
    int label_size = 1;
    std::uint32_t label_color = 0xff000000;
    // The mouse (MapViewMap::Draw's 0xf73dfc / 0xf73e00 and the drag globals 0xf73e04..).
    game::MapLine* hover_line = nullptr;
    game::MapLabel* hover_label = nullptr;
    bool panning = false, lasso = false;
    float anchor_x = 0, anchor_y = 0;
    bool drawn = false; // DrawMap ran this frame (the mouse functions use its mapping)
    // The hover found by the last DrawMap and its mapping are forgotten whenever the view's lines or labels may go (a
    // load, a clear, a removal, a join): the hover points into them, and a mouse press after would keep the pointer.
    void forget_hover() {
        hover_line = nullptr;
        hover_label = nullptr;
        drawn = false;
    }
    float ox = 0, oy = 0, k = 1, area_w = 0, area_h = 0;
    bool toolbar_open = false;
    bool label_window_open = false;
    std::string player_zone; // the zone the map was loaded for when the player came in (CDisplay::StartWorldDisplay)
    std::uint32_t player_zone_entry = 0;

    // ---- the atlas page (AtlasWnd in MVW_AtlasRenderArea)
    int tab = 0;                          // MVW_Subwindows: 0 the map page, 1 the atlas page
    std::string atlas_skin = "Default";   // Atlas\<skin>\ (CEQSuiteTextureLoader skin 1, "Main" "AtlasSkin")
    ComboData atlas_skins;
    std::string atlas_file;               // the page shown
    game::AtlasPage atlas;
    bool atlas_loaded = false;
    std::optional<game::AtlasIndex> atlas_index; // every page and zone link (built when first wanted)
    std::map<std::string, game::AtlasPage> atlas_pages; // the modern map's pages (hs.AtlasPageData), by lower-case file
    std::string atlas_pending;            // AtlasWnd +0x220: a page link clicked, opened on the next frame

    // The QoL tab's map clicks (app/map_pick.h): the living NPCs' marks the zone map (0) and the minimap (1) drew,
    // the view's mapping, the frame it was drawn in, and whether it was the player's own zone.
    struct PickView {
        std::vector<app::MapPickMark> npcs;
        app::MapScreenMapping mapping;
        int frame = -1;
        bool own_zone = false;
    };
    std::array<PickView, 2> pick_views;
    std::array<std::shared_ptr<MapKeep>, kMapViews> keeps; // by MapViewIndex, made at a view's first draw

    // CMapViewWnd's constructor: the zone box +-1000 at zoom 0 (range 200), then SetZoom(2) (range 1000), which
    // later zones keep (SetZoneExtents keeps the range while zoomed).
    MapState() {
        view.set_zone_extents(-1000, 1000, -1000, 1000);
        view.set_zoom(2.0f);
    }

    const std::vector<const game::MapLine*>& lines_near(const MapLineBounds& bounds, float margin) {
        const auto revision = view.line_geometry_revision();
        if (minimap_line_revision != revision || !minimap_bounds || !minimap_bounds->contains(bounds)) {
            // Keep nearby lines in their original painting order. The margin accommodates movement and zooming
            // between searches. Exact visibility, layer and height checks still use the current view.
            const MapLineBounds expanded{bounds.low - margin, bounds.high + margin};
            minimap_bounds.reset();
            minimap_lines.clear();
            for (const auto& line : view.lines)
                if (!expanded.excludes(line.start, line.end)) minimap_lines.push_back(&line);
            minimap_bounds = expanded;
            minimap_line_revision = revision;
        }
        return minimap_lines;
    }

    std::optional<glm::vec3> player_map(const UiHost& h) const {
        if (!h.feet_valid) return std::nullopt;
        return game::world_to_map(glm::vec3(h.feet[0], h.feet[1], h.feet[2]));
    }
    std::optional<float> feet_z(const UiHost& h) const {
        return h.feet_valid ? std::optional<float>(h.feet[2]) : std::nullopt;
    }
    // The player can move while a toolbar selection or a colour picker is open.
    bool hiding_floors() const { return view.current_zone && view.auto_z && view.auto_z_hide; }
    void discard_hidden_marks(const UiHost& h) {
        if (!hiding_floors()) return;
        const auto feet = feet_z(h);
        if (view.marked_label && !view.label_shown(*view.marked_label, feet)) view.marked_label = nullptr;
        std::erase_if(view.marked_lines, [&](const game::MapLine* line) { return !view.line_shown(*line, feet); });
    }
    bool edit_mode() const { return toolbar_open; }

    // 0x6cbfa0: the player's and the selected label's box (the original's minY, maxY, minX, maxX).
    std::optional<glm::vec4> label_box(const UiHost& h) const {
        auto p = player_map(h);
        if (!p || !view.selected_label) return std::nullopt;
        glm::vec4 b(-p->y, -p->y, -p->x, -p->x);
        float y = -view.selected_label->pos.y, x = -view.selected_label->pos.x;
        if (y < b[0]) b[0] = y;
        else if (b[1] < y) b[1] = y;
        if (x < b[2]) b[2] = x;
        else if (b[3] < x) b[3] = x;
        return b;
    }

    void say(UiHost& h, const std::string& text) {
        if (h.chat) h.chat->add(ui::ChatChannel::System, text);
    }
    std::string str(UiHost& h, std::uint32_t id, std::vector<std::string> args = {}) {
        return h.conn ? h.conn->strings().format(id, args) : std::string();
    }

    // The player's own edits on this server: empty when there is neither a server maps folder nor a character.
    fs::path user_root() const { return !maps_dir.empty() ? maps_dir : user_dir.empty() ? fs::path() : user_dir / "maps"; }
    // Where the toolbar saves: the selected maps directory in user_root().
    fs::path user_maps() const {
        fs::path p = user_root();
        return p.empty() || skin.empty() ? p : p / skin;
    }

    MapRoots roots(const UiHost& h) const {
        MapRoots result{user_root(), {}, h.global_maps_dir};
        if (h.game) result.assets.emplace(*h.game);
        return result;
    }

    // MapViewMap_SaveLayerFile @0x6cc710: the four layer files.
    bool save(UiHost& h) {
        // A zone name that is not a plain file name (from a hostile server) is never written: map_layer_file_name.
        if (!can_edit() || user_maps().empty() || game::map_layer_file_name(zone, 0).empty()) return false;
        // Hailstone: saved on the file thread (core/file_writer.h), each file whole (a crash never leaves half a
        // layer), a layer that did not change not written again; a failure is logged there.
        if (native_map) {
            auto bytes = game::write_native_map(view);
            if (!bytes) {
                say(h, "Could not save this map. Check the map size, positions and labels.");
                return false;
            }
            return files.replace(user_maps() / (zone + ".hsmap"), std::move(*bytes));
        }
        for (int layer = 0; layer < 4; ++layer)
            files.replace(user_maps() / game::map_layer_file_name(zone, layer), view.layer_text(layer));
        (void)h;
        return true;
    }

    // CMapViewWnd_ScanMapFiles: refresh on demand. Keep the last complete list while the Options page is open.
    void scan_skins(const UiHost& h) {
        if (skin_scan.valid()) return;
        skin_scan = files.read([source = roots(h)] {
            SkinList dirs;
            dirs.maps = game::map_skins(source.folders());
            if (source.assets) {
                for (auto& d : source.assets->list_dirs("Atlas"))
                    if (!d.empty() && d[0] != '.') dirs.atlas.push_back(std::move(d));
                std::sort(dirs.atlas.begin(), dirs.atlas.end());
            }
            return dirs;
        });
    }
    void poll_skins() {
        if (!ready(skin_scan)) return;
        try {
            auto dirs = skin_scan.get();
            skins = {{"Default"}, 0};
            for (auto& d : dirs.maps) {
                if (lower(d) == lower(skin)) skins.selected = static_cast<int>(skins.choices.size());
                skins.choices.push_back(std::move(d));
            }
            atlas_skins = {std::move(dirs.atlas), -1};
            for (std::size_t i = 0; i < atlas_skins.choices.size(); ++i)
                if (lower(atlas_skins.choices[i]) == lower(atlas_skin)) atlas_skins.selected = static_cast<int>(i);
            core::ui_revision::bump(core::ui_revision::Source::Ui);
        } catch (const std::exception& e) {
            log::warn("map pack scan failed: {}", e.what());
        }
    }

    void set_box(const UiHost& h) {
        box_valid = h.zone_box_valid;
        if (box_valid) {
            view.set_world_box(glm::vec3(h.zone_box_lo[0], h.zone_box_lo[1], h.zone_box_lo[2]),
                               glm::vec3(h.zone_box_hi[0], h.zone_box_hi[1], h.zone_box_hi[2]));
        } else {
            view.set_world_box(glm::vec3(-2000.0f), glm::vec3(2000.0f));
        }
    }

    void reload_current(UiHost& h) {
        if (editing) save(h);
        zone.clear(); // reload the player's map on the next frame
        request.reset();
    }

    void load_zone(UiHost& h, const std::string& name, bool current = true) {
        if (editing) save(h); // 0x6ccea0
        if (!toolbar_open) editing = false;
        if (name != zone) clear_search();
        else if (search_shown) {
            search_rows = {};
            search_ids.clear();
        }
        zone = name;
        view.current_zone = current;
        forget_hover();
        label_window_open = false;
        automap = false;
        minimap_bounds.reset();
        minimap_lines.clear();
        for (auto& pick : pick_views) pick.frame = -1;
        // Retire the old lists on the reader too. Destroying thousands of nodes can itself take a frame.
        auto parsed = std::make_unique<game::MapView>();
        parsed->lines.swap(view.lines);
        parsed->labels.swap(view.labels);
        view.clear();
        view.pan_x = view.pan_y = 0;
        if (current) set_box(h);
        ++layer_generation;
        layers_ready = false;
        // Only the current future can publish. The weak request skips work queued for a previous zone or pack,
        // even if the player has already come back to the same short name.
        request = std::make_shared<LayerRequest>(LayerRequest{roots(h), name, skin, current});
        layers = files.read([&writer = files, weak = std::weak_ptr(request), parsed = std::move(parsed),
                             previous = std::move(layers)]() mutable {
            previous = {}; // retire a completed but never displayed result off the frame thread as well
            parsed->clear();
            auto active = weak.lock();
            bool native = false;
            const bool complete = active && read_layers(writer, *active, *parsed, native);
            return LayerResult{std::move(parsed), complete, native};
        });
    }

    void poll_layers(UiHost& h) {
        if (!ready(layers)) return;
        request.reset();
        try {
            auto result = layers.get();
            auto& parsed = result.parsed;
            // Keep live view settings, zoom, Find and the latest world box. Only the font metrics need the UI.
            for (auto& label : parsed->labels) game::MapView::measure_label(label, measure_label);
            forget_hover();
            view.clear(); // advances the minimap geometry revision even if it drew an empty view while waiting
            view.lines.swap(parsed->lines);
            view.labels.swap(parsed->labels);
            view.next_label_id = parsed->next_label_id;
            if (!view.current_zone)
                view.set_zone_extents(static_cast<int>(parsed->min_x), static_cast<int>(parsed->max_x),
                                      static_cast<int>(parsed->min_y), static_cast<int>(parsed->max_y));
            view.relayout = true;
            native_map = result.native;
            layers_ready = result.complete;
            if (search_shown) run_search();
            core::ui_revision::bump(core::ui_revision::Source::Ui);
            log::info("map: {} ({} lines, {} labels, maps dir \"{}\")", zone, view.lines.size(), view.labels.size(), skin);
        } catch (const std::exception& e) {
            log::warn("map: failed to load {}: {}", zone, e.what());
        }
        if (!layers_ready)
            say(h, "Could not read all map layers for " + zone + ". Editing is disabled. Reopen the map to retry.");
    }

    // ---- the atlas
    std::optional<std::string> read_atlas(const UiHost& h, const std::string& file) const {
        if (!h.game) return std::nullopt;
        auto data = h.game->read("Atlas/" + atlas_skin + "/" + file);
        if (!data) return std::nullopt;
        return std::string(reinterpret_cast<const char*>(data->data()), data->size());
    }
    // AtlasWnd_LoadPage @0x620260 (clearing the page first): a page that cannot be read leaves an empty page with the
    // reader's error; any error says "Atlas Page Error" (the original also writes AtlasPageError.txt into the game
    // folder, which this client leaves alone).
    void load_atlas(UiHost& h, const std::string& file) {
        atlas_loaded = true;
        atlas_file = file;
        auto text = read_atlas(h, file);
        atlas = text ? game::parse_atlas_page(*text) : game::AtlasPage{};
        if (!text) atlas.errors = "Failed to open file";
        if (!atlas.errors.empty()) {
            say(h, "Atlas Page Error");
            log::info("atlas: {}: Page Error: {}", file, atlas.errors);
        }
    }
    // AtlasWnd_LoadDefaultPage @0x620760: the pages reachable from Default.xml through their page links, read for
    // their zone links (ClickAction 2), the first page linking a zone kept for it (game::index_atlas).
    const game::AtlasIndex& index_atlas(const UiHost& h) {
        if (!atlas_index) atlas_index = game::index_atlas([&](const std::string& f) { return read_atlas(h, f); });
        return *atlas_index;
    }
    // The atlas directory changed: everything read from the old one goes.
    void forget_atlas() {
        atlas_index.reset();
        atlas_pages.clear();
    }

    // Whether the server has the zone (docs/navigation.md "Zone atlas"): in the zones its list allows (its current
    // expansion and content flags), else, without that list, in the account's expansions (the profile's, else
    // world's OP_ExpansionInfo bits: expansion n is bit n - 1, Classic always). EQEmu fills those bits from
    // World:ExpansionSettings or the client version, not Expansion:CurrentExpansion, so without the script a server
    // that limits only its content shows every zone.
    bool zone_allowed(const UiHost& h, std::uint32_t id) const {
        if (!routes.server_zones().empty()) return routes.server_zones().contains(id);
        std::uint32_t mask = 0;
        if (h.conn) {
            const auto& p = h.conn->profile();
            mask = p && p->expansions ? p->expansions : h.conn->world_expansions();
        }
        const std::uint32_t e = game::zone_expansion(id);
        if (mask == 0 || e == 0 || e > 32) return true;
        return (mask & (1u << (e - 1))) != 0;
    }

    // ---- the zone links (game/zone_routes.h), kept in servers/<profile>/zone_links.txt
    game::ZoneRoutes routes;
    fs::path routes_dir;                 // the server folder they were read from
    std::future<game::ZoneRoutes> routes_read;
    std::uint32_t routes_learned_zone = 0; // the zone whose zone points were last learned
    std::uint32_t routes_serial = 0;       // the connection's zone_links_serial() taken
    std::size_t routes_zones = 0;          // routes.zones().size(), kept as the links change
    void save_routes() {
        routes_zones = routes.zones().size();
        if (routes_dir.empty()) return;
        // On the file thread (core/file_writer.h), which logs a failure; unchanged links are not written.
        files.replace(routes_dir / "zone_links.txt", routes.serialize());
    }
    // Each frame: the server's folder read once, the zone points of each zone entered learned, the server's list
    // taken when it comes.
    void update_routes(const UiHost& h) {
        if (h.server_dir != routes_dir) {
            routes_dir = h.server_dir;
            routes = {};
            routes_zones = 0;
            routes_learned_zone = 0;
            routes_serial = 0;
            routes_read = {};
            if (!routes_dir.empty())
                routes_read = files.read([&writer = files, file = routes_dir / "zone_links.txt"] {
                    writer.settle(file);
                    const auto text = read_text_file(file);
                    return text ? game::ZoneRoutes::parse(*text) : game::ZoneRoutes{};
                });
        }
        if (ready(routes_read)) {
            try {
                routes = routes_read.get();
            } catch (const std::exception& e) {
                log::warn("map: could not read zone links: {}", e.what());
            }
            routes_zones = routes.zones().size();
            core::ui_revision::bump(core::ui_revision::Source::Ui);
        }
        if (!h.conn) return;
        const std::uint32_t zid = h.conn->zone_id();
        const bool visit = zid != 0 && zid != routes_learned_zone && !h.conn->zone_points().empty();
        const auto serial = h.conn->zone_links_serial();
        if (!visit && serial == routes_serial) return;

        std::vector<std::uint32_t> to;
        if (visit) {
            routes_learned_zone = zid;
            for (const auto& p : h.conn->zone_points()) to.push_back(p.zone_id);
        }
        std::optional<net::ZoneLinks> server;
        if (serial != routes_serial) {
            routes_serial = serial;
            server = h.conn->zone_links();
        }
        if (!visit && !server) return;
        auto merge = [zid, to = std::move(to), server = std::move(server)](game::ZoneRoutes& target) {
            bool changed = target.learn(zid, to);
            if (server) {
                changed = target.set_server({server->links.begin(), server->links.end()}) || changed;
                if (server->has_zones)
                    changed = target.set_server_zones({server->zones.begin(), server->zones.end()}, server->expansion) || changed;
            }
            return changed;
        };
        if (routes_read.valid()) {
            // The reader runs in order, so the previous result is ready by the time this job runs. Queue the
            // save here even if a server switch or UI teardown discards our future. Exit drains reads before saves.
            routes_read = files.read([&writer = files, file = routes_dir / "zone_links.txt",
                                      previous = std::move(routes_read), merge = std::move(merge)]() mutable {
                auto stored = previous.get();
                if (merge(stored)) writer.replace(file, stored.serialize());
                return stored;
            });
        } else if (merge(routes)) {
            save_routes();
        }
    }
    // CMapViewWnd_LoadAtlasPageForZone @0x6c9810 (the map icon button): the page with a link to the zone, and the
    // atlas page shown; else Default.xml (the tab stays). The original also tries the zones of the same zone guide
    // continent, which EQEmu does not send.
    void atlas_for_zone(UiHost& h, const std::string& short_name) {
        if (const auto* z = index_atlas(h).find_zone(short_name)) {
            load_atlas(h, z->page);
            tab = 1;
            return;
        }
        load_atlas(h, "Default.xml");
    }
    void clear_search() {
        search.clear();
        search_shown = false;
        search_rows.rows.clear();
        search_ids.clear();
    }

    // sub_006cc480 / 0x6cc1a0: the labels whose text holds the search text (all when it is empty).
    void run_search() {
        search_rows = ListData{};
        search_ids.clear();
        std::string want = lower(search);
        for (const auto& l : view.labels) {
            if (!want.empty() && lower(l.text).find(want) == std::string::npos) continue;
            ListRow r;
            r.texts = {l.text};
            search_rows.rows.push_back(r);
            search_ids.push_back(l.id);
        }
        search_shown = true;
    }

    // CMapViewWnd::StoreIniInfo @0x6ca580.
    void store_ini() {
        if (!ini) return;
        const char* s = "MapViewWnd";
        auto put_bool = [&](const char* key, bool v) { ini->put(s, key, v ? "true" : "false"); };
        auto put_int = [&](const char* key, int v) { ini->put(s, key, std::to_string(v)); };
        auto put_color = [&](const char* key, std::uint32_t c) {
            put_int((std::string(key) + ".red").c_str(), static_cast<int>((c >> 16) & 0xff));
            put_int((std::string(key) + ".green").c_str(), static_cast<int>((c >> 8) & 0xff));
            put_int((std::string(key) + ".blue").c_str(), static_cast<int>(c & 0xff));
        };
        put_bool("ShowGroup", view.show_group);
        put_color("MyColor", view.my_color);
        put_color("GroupColor", view.group_color);
        put_bool("FindAutoZoom", view.find_auto_zoom);
        put_color("FindPathColor", view.path_color);
        char visible[8];
        std::snprintf(visible, sizeof(visible), "%d%d%d%d", view.layer_filter & 1, (view.layer_filter >> 1) & 1,
                      (view.layer_filter >> 2) & 1, (view.layer_filter >> 3) & 1);
        ini->put(s, "LayersVisible", visible);
        put_int("ActiveLayer", view.active_layer);
        put_bool("LabelsActive", view.labels_active);
        put_bool("HeightFilter", view.z_filter);
        put_int("HeightLow", view.min_z);
        put_int("HeightHigh", view.max_z);
        // Not the original's: Auto Z (MapView::auto_z).
        put_bool("AutoZ", view.auto_z);
        put_bool("AutoZHide", view.auto_z_hide);
        put_int("AutoZAbove", view.auto_z_above);
        put_int("AutoZBelow", view.auto_z_below);
        put_bool("BreadcrumbTrail", trail.enabled);
    }

    // CMapViewWnd::LoadIniInfo @0x6c9aa0 (each key's default is the current value).
    void load_ini() {
        if (!ini) return;
        const char* s = "MapViewWnd";
        view.show_group = parse_bool(ini->get(s, "ShowGroup"), view.show_group);
        auto get_color = [&](const char* key, int r, int g, int b) {
            r = parse_int(ini->get(s, std::string(key) + ".red"), r);
            g = parse_int(ini->get(s, std::string(key) + ".green"), g);
            b = parse_int(ini->get(s, std::string(key) + ".blue"), b);
            return 0xff000000u | (static_cast<std::uint32_t>(r & 0xff) << 16) | (static_cast<std::uint32_t>(g & 0xff) << 8) |
                   static_cast<std::uint32_t>(b & 0xff);
        };
        view.my_color = get_color("MyColor", 0, 0, 0);
        view.group_color = get_color("GroupColor", 0, 0, 0);
        view.find_auto_zoom = parse_bool(ini->get(s, "FindAutoZoom"), view.find_auto_zoom);
        view.path_color = get_color("FindPathColor", 255, 0, 0);
        if (auto v = ini->get(s, "LayersVisible")) {
            view.layer_filter = 0;
            for (int i = 0; i < 4 && i < static_cast<int>(v->size()); ++i)
                if ((*v)[static_cast<std::size_t>(i)] == '1') view.layer_filter |= 1 << i;
        }
        view.active_layer = parse_int(ini->get(s, "ActiveLayer"), view.active_layer);
        view.labels_active = parse_bool(ini->get(s, "LabelsActive"), view.labels_active);
        view.z_filter = parse_bool(ini->get(s, "HeightFilter"), view.z_filter);
        view.min_z = parse_int(ini->get(s, "HeightLow"), view.min_z);
        view.max_z = parse_int(ini->get(s, "HeightHigh"), view.max_z);
        view.auto_z = parse_bool(ini->get(s, "AutoZ"), view.auto_z);
        view.auto_z_hide = parse_bool(ini->get(s, "AutoZHide"), false);
        trail.enabled = parse_bool(ini->get(s, "BreadcrumbTrail"), false);
        trail.clear();
        // AutoZRange: the single range of earlier versions, the default for both sides.
        const int range = parse_int(ini->get(s, "AutoZRange"), view.auto_z_above);
        view.auto_z_above = std::clamp(parse_int(ini->get(s, "AutoZAbove"), range), 1, game::MapView::kAutoZMaxRange);
        view.auto_z_below = std::clamp(parse_int(ini->get(s, "AutoZBelow"), range), 1, game::MapView::kAutoZMaxRange);
        min_z_text = std::to_string(view.min_z);
        max_z_text = std::to_string(view.max_z);
        view.relayout = true;
        if (auto v = ini->get("Main", "MapSkin")) skin = *v;
        if (auto v = ini->get("Main", "AtlasSkin"); v && !v->empty()) atlas_skin = *v;
    }

    // The find path while one is shown (pinstPlayerPath's +0).
    const game::PlayerPath* path(const UiHost& h) const {
        return h.conn && h.conn->player_path().active() ? &h.conn->player_path() : nullptr;
    }
    // 0x6c8760: with Auto-Zoom on, the map on the player's zone and a find path or a failed find's X shown,
    // the map follows the find: zoom and pan are held (string 5459).
    bool find_locked(const UiHost& h) const {
        return view.find_auto_zoom && view.current_zone && h.feet_valid && (path(h) || view.failed_find);
    }
    // 0x6ccef0: the box of the player and the path's points (or the failed find's point), the original's
    // (minY, maxY, minX, maxX); only while the find holds the map.
    std::optional<glm::vec4> find_box(const UiHost& h) const {
        if (!find_locked(h)) return std::nullopt;
        glm::vec4 b(h.feet[0], h.feet[0], h.feet[1], h.feet[1]); // the original's Y, X are world x, y
        auto add = [&](float y, float x) {
            if (y < b[0]) b[0] = y;
            else if (b[1] < y) b[1] = y;
            if (x < b[2]) b[2] = x;
            else if (b[3] < x) b[3] = x;
        };
        if (const auto* p = path(h)) {
            for (const auto& pt : p->points()) add(pt.x, pt.y);
        } else {
            add(view.failed_point.x, view.failed_point.y);
        }
        return b;
    }
    // The zone the failed find's X belongs to (CMapViewWnd +ZoneId: a new zone takes it away).
    std::string failed_zone;

    // 0x6c9330 / 0x6cc410: the automap (MTW_AutoMapButton) starts a line where the player stands and ends it.
    void start_automap(const UiHost& h) {
        auto p = player_map(h);
        if (automap || !p || !view.current_zone) return;
        if (!view.line_active) view.start_line(*p);
        automap = true;
        last_slope = -5000.0;
    }
    void stop_automap(const UiHost& h) {
        if (automap) {
            automap = false;
            if (auto p = player_map(h)) view.end_line(*p);
        }
    }

    // CMapViewWnd::OnProcessFrame @0x6cf530's automap: a point is added where the walked direction turned.
    void automap_step(const UiHost& h) {
        auto p = player_map(h);
        if (!automap || !p) {
            last_x = last_y = last_z = -424242.0f;
            return;
        }
        float px = p->x, py = p->y, pz = p->z;
        float lx = last_x;
        if (last_x == -424242.0f) {
            last_x = lx = px;
            last_y = py;
            last_z = pz;
        }
        double dx = std::fabs(static_cast<double>(view.current_point.x) - px);
        double dy = std::fabs(static_cast<double>(view.current_point.y) - py);
        double d2 = dx * dx + dy * dy;
        if (d2 > 4.0) {
            double tol = d2 < 100.0 ? 0.05 : d2 < 400.0 ? 0.01 : d2 < 900.0 ? 0.005 : 0.001;
            double slope = dx > 0.5 ? dy / dx : 100000000.0;
            if (last_slope == -5000.0) {
                last_slope = slope;
            } else if (tol < std::fabs(last_slope - slope)) {
                last_slope = slope;
                view.add_point(glm::vec3(lx, last_y, last_z));
            }
        }
        last_x = px;
        last_y = py;
        last_z = pz;
    }
};

// ---------------------------------------------------------------- MapViewWnd (CMapViewWnd)

class MapViewWindow : public StockWindow {
public:
    explicit MapViewWindow(std::shared_ptr<MapState> s) : StockWindow("MapViewWnd", false), s_(std::move(s)) {}
    MapState& state() { return *s_; }

    void frame(UiHost& h) override {
        MapState& s = *s_;
        ++frames_;
        s.poll_skins();
        if (s.trail.enabled) {
            if (!h.in_game || !h.feet_valid || h.zone_short_name.empty() ||
                (h.map_filters && h.map_filters->vanilla_mode())) {
                s.trail.clear();
            } else {
                if (h.zone_short_name != s.player_zone || h.zone_entry != s.player_zone_entry) s.trail.clear();
                s.trail.sample(*s.player_map(h));
            }
        }
        if (!h.in_game) return;
        const std::string& zone = h.zone_short_name;
        if (zone.empty()) return;
        s.update_routes(h);
        // Choose the request before polling it. A late world box changes only the transform.
        if (zone != s.player_zone || h.zone_entry != s.player_zone_entry || s.zone.empty()) {
            s.player_zone = zone;
            s.player_zone_entry = h.zone_entry;
            s.load_zone(h, zone);
        } else if (s.view.current_zone && h.zone_box_valid && !s.box_valid) {
            s.set_box(h);
        }
        s.poll_layers(h);
        if (!s.atlas_pending.empty()) s.load_atlas(h, std::exchange(s.atlas_pending, std::string()));
        if (open_ && !s.atlas_loaded) s.load_atlas(h, "Default.xml");
        auto& v = s.view;
        if (h.conn)
            if (auto f = h.conn->take_failed_find()) {
                // 0x6c92e0: the map window shows the failed find's X.
                set_shown(h, true);
                v.failed_find = true;
                v.failed_point = f->point;
                v.failed_kind = static_cast<int>(f->kind);
                s.failed_zone = zone;
            }
        // CMapViewWnd::OnProcessFrame: the X goes with the zone, with a find path, or once the player is within 10
        // of it (in the plane for a map location).
        if (v.failed_find && s.failed_zone != zone) v.failed_find = false;
        if (v.failed_find && !s.path(h) && h.feet_valid) {
            glm::vec3 d = glm::vec3(h.feet[0], h.feet[1], h.feet[2]) - v.failed_point;
            if (v.failed_kind == static_cast<int>(game::FindKind::MapLocation)) d.z = 0.0f;
            if (glm::length(d) < 10.0f) v.failed_find = false;
        } else if (v.failed_find && s.path(h)) {
            v.failed_find = false;
        }
        if (open_) {
            if (s.can_edit()) s.automap_step(h);
            // 0x6ceec0: while the find holds the map, it is zoomed to the find's box (up to x20 for a failed
            // find's X).
            if (auto b = s.find_box(h); b && s.area_w > 0 && s.area_h > 0) {
                auto me = s.player_map(h);
                v.precalc(me ? std::optional<glm::vec2>(glm::vec2(*me)) : std::nullopt, s.label_box(h), b);
                v.zoom_to_fit((*b)[0], (*b)[1], (*b)[2], (*b)[3], v.failed_find, s.area_w, s.area_h);
            }
        }
        s.drawn = false;
    }

    void ini_loaded(UiHost& h, ui::UiIni& ini, const fs::path& user_dir) override {
        s_->reload_current(h);
        s_->skin.clear();
        s_->skin_scan = {};
        s_->skins = {{"Default"}, 0};
        s_->atlas_skins = {};
        asked_.reset();
        s_->ini = &ini;
        s_->user_dir = user_dir;
        s_->maps_dir = h.maps_dir;
        s_->load_ini();
        if (open_) s_->scan_skins(h);
    }

    void set_shown(UiHost& h, bool show) override {
        if (!show && open_ && s_->toolbar_open) s_->toolbar_open = false; // CMapViewWnd::OnShow hides the toolbar
        if (show && !open_) { // AboutToShow, including a failed Find
            s_->scan_skins(h);
            if (!s_->zone.empty() && !s_->layers_ready && !s_->layers.valid())
                s_->load_zone(h, s_->zone, s_->view.current_zone);
        }
        if (!show) s_->panning = s_->lasso = false;                       // AboutToHide
        open_ = show;
    }

    void child(UiHost& h, std::string_view id, Child& out) override {
        auto& v = s_->view;
        if (id == "MVW_ShowGroupButton") out.checked = v.show_group;
        else if (id == "MVW_FindAutoZoom") out.checked = v.find_auto_zoom;
        else if (id == "MVW_LabelsToggleButton") out.checked = v.labels_active;
        else if (id == "MVW_ZFilterButton") out.checked = v.z_filter;
        else if (id.size() == 16 && id.substr(0, 9) == "MVW_Layer" && id.substr(10) == "Button") {
            int n = id[9] - '0';
            out.checked = (v.layer_filter & (1 << n)) != 0;
        } else if (id.size() == 22 && id.substr(0, 9) == "MVW_Layer" && id.substr(10) == "ActiveButton") {
            out.checked = v.active_layer == id[9] - '0';
        } else if (id == "MVW_MinZEditBox") out.text = s_->min_z_text;
        else if (id == "MVW_MaxZEditBox") out.text = s_->max_z_text;
        else if (id == "MVW_ToolbarButton") out.enabled = pop(h); // disabled without the Planes of Power
        else if (id == "MVW_Find") out.shown = !(s_->path(h) || v.failed_find); // OnProcessFrame: Find, or
        else if (id == "MVW_EndFind") out.shown = s_->path(h) || v.failed_find;  // End Find with a find shown
        else if (id == "MVW_SearchBox") out.text = s_->search;
        // The search list, its Hide button and the layout box holding the list and its spacer show with a search
        // (sub_006cc480 shows wndSearchLayout too; hidden, its spacer would lie over the map).
        else if (id == "MVW_SearchList" || id == "MVW_SearchHideButton" || id == "MVW_Spacer") out.shown = s_->search_shown;
        else if (id == "MapPage" && !s_->zone.empty()) { // CMapViewWnd_LoadZoneMap: "%1 - Map"
            std::string name = s_->zone == h.zone_short_name ? h.zone_long_name
                                                             : game::zone_long_name(game::zone_id_by_short_name(s_->zone));
            if (!name.empty()) out.text = s_->str(h, 6729, {name});
        }
    }

    bool click(UiHost& h, std::string_view id, std::string_view button, bool) override {
        if (button != "left") return false;
        MapState& s = *s_;
        auto& v = s.view;
        auto held = [&] {
            if (!s.find_locked(h)) return false;
            s.say(h, s.str(h, kEqStrManualZoom));
            return true;
        };
        if (id == "MVW_LoadCurrent") s.reload_current(h);
        else if (id == "MVW_ZoomInButton") { if (!held()) v.zoom_in(); }
        else if (id == "MVW_ZoomOutButton") { if (!held()) v.zoom_out(); }
        else if (id == "MVW_PanUpButton") { if (!held()) v.pan_y += 5; }
        else if (id == "MVW_PanDownButton") { if (!held()) v.pan_y -= 5; }
        else if (id == "MVW_PanLeftButton") { if (!held()) v.pan_x += 5; }
        else if (id == "MVW_PanRightButton") { if (!held()) v.pan_x -= 5; }
        else if (id == "MVW_PanResetButton") { if (!held()) v.pan_x = v.pan_y = 0; }
        else if (id == "MVW_ShowGroupButton") v.show_group = !v.show_group;
        else if (id == "MVW_FindAutoZoom") v.find_auto_zoom = !v.find_auto_zoom;
        else if (id == "MVW_LabelsToggleButton") {
            v.labels_active = !v.labels_active;
            v.relayout = true;
        } else if (id == "MVW_ZFilterButton") {
            v.z_filter = !v.z_filter;
            v.relayout = true;
        } else if (id.size() == 16 && id.substr(0, 9) == "MVW_Layer" && id.substr(10) == "Button") {
            v.layer_filter ^= 1 << (id[9] - '0');
            if (!v.layer_shown(v.active_layer)) {
                v.marked_label = nullptr;
                v.mark_line(nullptr);
            }
            v.relayout = true;
        } else if (id.size() == 22 && id.substr(0, 9) == "MVW_Layer" && id.substr(10) == "ActiveButton") {
            if (v.active_layer != id[9] - '0') {
                v.marked_label = nullptr;
                v.mark_line(nullptr);
            }
            v.active_layer = id[9] - '0';
        } else if (id == "MVW_ToolbarButton") {
            if (!pop(h)) return true;
            s.toolbar_open = true; // CMapToolbarWnd's show (AboutToShow passes with the Planes of Power)
            s.editing = true;
        } else if (id == "MVW_Find" || id == "MVW_EndFind") {
            // A failed find's X goes; else the find key (0x162: the path stops, or the Find window toggles).
            if (v.failed_find) v.failed_find = false;
            else if (h.run_command) h.run_command(kToggleFindWindow);
        } else if (id == "MVW_MapZoneGuide" || id == "MVW_AtlasZoneGuide") {
            if (h.run_command) h.run_command(kToggleZoneGuide);
        } else if (id == "MVW_MapIconButton") {
            if (!s.zone.empty()) s.atlas_for_zone(h, s.zone); // CMapViewWnd_LoadAtlasPageForZone
        } else if (id == "MVW_SearchButton") s.run_search();
        else if (id == "MVW_SearchClearButton") s.clear_search();
        else if (id == "MVW_SearchHideButton" || id == "MVW_Spacer") {
            s.search_shown = false; // 0x6c7d80
            s.search_rows.rows.clear();
            s.search_ids.clear();
        } else {
            return false;
        }
        s.store_ini();
        return true;
    }

    bool set_text(UiHost&, std::string_view id, const std::string& text) override {
        MapState& s = *s_;
        // Notification 0xe: CXStr::ConvertToInt of the box's text.
        if (id == "MVW_MinZEditBox") {
            s.min_z_text = text;
            s.view.min_z = std::atoi(text.c_str());
        } else if (id == "MVW_MaxZEditBox") {
            s.max_z_text = text;
            s.view.max_z = std::atoi(text.c_str());
        } else if (id == "MVW_SearchBox") {
            s.search = text;
            return true;
        } else {
            return false;
        }
        s.view.relayout = true;
        s.store_ini();
        return true;
    }

    const ListData* list(UiHost&, std::string_view id) override {
        return id == "MVW_SearchList" && s_->search_shown ? &s_->search_rows : nullptr;
    }

    bool list_click(UiHost& h, std::string_view id, int row, bool right, int) override {
        MapState& s = *s_;
        if (id != "MVW_SearchList" || right || row < 0 || row >= static_cast<int>(s.search_ids.size())) return false;
        s.search_rows.selected = row;
        if (auto* l = s.view.label_by_id(s.search_ids[static_cast<std::size_t>(row)])) {
            s.view.selected_label = l;
            // 0x6ccdb0: back to the centre, zoomed to the player and the label.
            s.view.pan_x = s.view.pan_y = 0;
            if (auto b = s.label_box(h); b && s.area_w > 0 && s.area_h > 0) {
                s.view.precalc(s.player_map(h) ? std::optional<glm::vec2>(glm::vec2(*s.player_map(h))) : std::nullopt, b);
                s.view.zoom_to_fit((*b)[0], (*b)[1], (*b)[2], (*b)[3], false, s.area_w, s.area_h);
            }
        }
        return true;
    }

    const ComboData* combo(UiHost& h, std::string_view id) override {
        if (id == "MVW_AtlasDirCombobox") return &s_->atlas_skins;
        if (id != "MVW_MapsDirCombobox") return nullptr;
        // Hailstone: the Options window lists the maps directories with the map closed, so the list is read again
        // when something starts asking for it (not every frame: the game's listing walks its whole index), as the
        // map's AboutToShow does. A folder added since then is listed.
        if (!open_ && (!asked_ || *asked_ + 1 < frames_)) s_->scan_skins(h);
        asked_ = frames_;
        return &s_->skins;
    }

    std::optional<int> tab_page(UiHost&, std::string_view id) override {
        return id == "MVW_Subwindows" ? std::optional<int>(s_->tab) : std::nullopt;
    }
    void set_tab_page(UiHost&, std::string_view id, int page) override {
        if (id == "MVW_Subwindows") s_->tab = page == 1 ? 1 : 0;
    }

    bool combo_select(UiHost& h, std::string_view id, int index) override {
        MapState& s = *s_;
        if (id == "MVW_AtlasDirCombobox") {
            // The atlas directory: Default.xml of it, kept as Main AtlasSkin.
            if (index < 0 || index >= static_cast<int>(s.atlas_skins.choices.size())) return false;
            s.atlas_skins.selected = index;
            s.atlas_skin = s.atlas_skins.choices[static_cast<std::size_t>(index)];
            if (s.ini) s.ini->put("Main", "AtlasSkin", s.atlas_skin);
            s.forget_atlas();
            s.load_atlas(h, "Default.xml");
            return true;
        }
        if (id != "MVW_MapsDirCombobox" || index < 0 || index >= static_cast<int>(s.skins.choices.size())) return false;
        s.reload_current(h); // save to the previous pack before changing the selection
        s.skins.selected = index;
        s.skin = index == 0 ? std::string() : s.skins.choices[static_cast<std::size_t>(index)];
        if (s.ini) s.ini->put("Main", "MapSkin", s.skin);
        return true;
    }

private:
    static bool pop(const UiHost& h) {
        // 0xde09c4: the Planes of Power expansion bit (CEverQuest: Expansions >> 4 & 1).
        return !h.character || (h.character->sheet().expansions & 0x10) != 0;
    }
    std::shared_ptr<MapState> s_;
    // The frames seen, and the last one the maps directories were asked for (combo).
    std::uint64_t frames_ = 0;
    std::optional<std::uint64_t> asked_;
};

// ---------------------------------------------------------------- MapToolbarWnd (CMapToolbarWnd)

class MapToolbarWindow : public StockWindow {
public:
    explicit MapToolbarWindow(std::shared_ptr<MapState> s) : StockWindow("MapToolbarWnd", false), s_(std::move(s)) {}

    bool shown(UiHost& h) override { return s_->toolbar_open && h.in_game; }
    void set_shown(UiHost& h, bool show) override {
        // AboutToShow @0x6c6ab0: with the Planes of Power bit, or in a newbie zone (EQWorldData::IsNewbieZone).
        if (show && h.character && !(h.character->sheet().expansions & 0x10) &&
            !(h.conn && game::is_newbie_zone(h.conn->zone_id())))
            return;
        s_->toolbar_open = show;
    }

    void child(UiHost&, std::string_view id, Child& out) override {
        if (!s_->can_edit()) out.enabled = false;
        if (id == "MTW_AutoMapButton") out.checked = s_->automap;
    }

    bool click(UiHost& h, std::string_view id, std::string_view button, bool) override {
        if (button != "left") return false;
        MapState& s = *s_;
        auto& v = s.view;
        if (!s.can_edit()) return false;
        // Modern opens the toolbar through ShowWindow instead of MVW_ToolbarButton.
        if (s.toolbar_open) s.editing = true;
        auto me = s.player_map(h);
        s.forget_hover(); // a button below may remove, join or clear lines and labels
        s.discard_hidden_marks(h);
        if (id == "MTW_StartLineButton") { if (me) v.start_line(*me); }
        else if (id == "MTW_EndLineButton") { if (me) v.end_line(*me); }
        else if (id == "MTW_AddPointButton") { if (me) v.add_point(*me); }
        else if (id == "MTW_RemoveLineButton") v.remove_marked_lines();
        else if (id == "MTW_JoinAtIntersectButton") {
            if (!v.join_lines_at_intersect(ui_keys().ctrl)) s.say(h, s.str(h, kEqStrNoJoin));
        } else if (id == "MTW_AddLabelButton") {
            open_label(true, nullptr);
        } else if (id == "MTW_EditLabelButton") {
            if (v.marked_label) open_label(false, v.marked_label);
        } else if (id == "MTW_MoveLabelToMeButton") {
            if (v.marked_label && me) {
                v.marked_label->pos = *me; // 0x6c80c0
                v.relayout = true;
            }
        } else if (id == "MTW_RemoveLabelButton") {
            v.remove_marked_label();
            v.relayout = true;
        } else if (id == "MTW_SaveMapButton") {
            if (s.save(h) && !s.zone.empty()) {
                std::string zone = s.zone;
                zone[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(zone[0])));
                s.say(h, s.str(h, kEqStrSaved, {zone}));
            }
        } else if (id == "MTW_AutoMapButton") {
            if (!s.automap) s.start_automap(h);
            else s.stop_automap(h);
        } else if (id == "MTW_ClearMapButton" || id == "MTW_ClearLayerButton") {
            // ConfirmationDialog(toolbar, 0x65 / 100, string 15060 / 15061, Yes / No (0xc), no time limit); Yes is
            // the toolbar's answer: 0x6ca9e0 (the whole map) / 0x6cbee0 (the active layer).
            bool whole = id == "MTW_ClearMapButton";
            UiHost::Confirm q;
            q.text = s.str(h, whole ? 15060u : 15061u);
            auto st = s_;
            q.done = [st, whole, generation = s.layer_generation, zone = s.zone, entry = s.player_zone_entry,
                      skin = s.skin, layer = v.active_layer](bool yes) {
                if (!yes || generation != st->layer_generation || !st->can_edit() || zone != st->zone ||
                    entry != st->player_zone_entry || skin != st->skin || (!whole && layer != st->view.active_layer))
                    return;
                st->forget_hover();
                if (whole) st->view.clear();
                else st->view.clear_active_layer();
                st->view.relayout = true;
            };
            h.confirm = std::move(q);
        } else if (id == "MTW_SetCurrentColorButton") {
            // CColorPickerWnd::Open(toolbar, 0x6c8b30: the current colour); 0x25 sets it (0x6c8b50).
            auto st = s_;
            h.pick_color(v.current_color, [st](std::uint32_t c) { st->view.current_color = 0xff000000u | (c & 0xffffff); });
        } else if (id == "MTW_ChangeLineColorButton") {
            // With a marked line: Open(toolbar, 0x6c8c40: the newest marked line's colour); 0x25 colours the
            // marked lines (0x6c8bf0) and clears the marks (0x6c8b80(0)).
            if (!v.marked_lines.empty() && v.marked_lines.front()) {
                auto st = s_;
                h.pick_color(v.marked_lines.front()->color, [st, &h, generation = s.layer_generation](std::uint32_t c) {
                    if (generation != st->layer_generation || !st->can_edit()) return;
                    st->discard_hidden_marks(h);
                    st->view.set_marked_lines_color(c);
                    st->view.mark_line(nullptr);
                });
            }
        } else if (id == "MTW_SetMyColorButton" || id == "MTW_SetGroupColorButton" || id == "MTW_SetPathColorButton") {
            // Open(toolbar, the colour); 0x25 stores 0xff000000 | the colour.
            std::uint32_t game::MapView::*field = id == "MTW_SetMyColorButton"      ? &game::MapView::my_color
                                                  : id == "MTW_SetGroupColorButton" ? &game::MapView::group_color
                                                                                    : &game::MapView::path_color;
            auto st = s_;
            h.pick_color(v.*field, [st, field](std::uint32_t c) { st->view.*field = 0xff000000u | (c & 0xffffff); });
        } else {
            return false;
        }
        return true;
    }

private:
    // CEditLabelWnd_Setup: a new label (empty, small, black) or the marked one.
    void open_label(bool fresh, const game::MapLabel* l) {
        MapState& s = *s_;
        s.label_new = fresh;
        s.label_id = l ? l->id : 0;
        s.label_text = l ? l->text : std::string();
        s.label_size = l ? l->size : 1;
        s.label_color = l ? (0xff000000u | (l->color & 0xffffff)) : 0xff000000u;
        s.label_window_open = true;
    }
    std::shared_ptr<MapState> s_;
};

// ---------------------------------------------------------------- EditLabelWnd (CEditLabelWnd)

class EditLabelWindow : public StockWindow {
public:
    explicit EditLabelWindow(std::shared_ptr<MapState> s) : StockWindow("EditLabelWnd", false), s_(std::move(s)) {}

    bool shown(UiHost& h) override { return s_->label_window_open && h.in_game; }
    void set_shown(UiHost&, bool show) override { s_->label_window_open = show; }

    void child(UiHost&, std::string_view id, Child& out) override {
        MapState& s = *s_;
        if (id == "ELW_LabelTextEditbox") out.text = s.label_text;
        else if (id == "ELW_LabelSmallButton") out.checked = s.label_size == 1;
        else if (id == "ELW_LabelMediumButton") out.checked = s.label_size == 2;
        else if (id == "ELW_LabelLargeButton") out.checked = s.label_size == 3;
    }

    bool set_text(UiHost&, std::string_view id, const std::string& text) override {
        if (id != "ELW_LabelTextEditbox") return false;
        s_->label_text = text.substr(0, 255); // MaxChars 0xff
        return true;
    }

    bool click(UiHost& h, std::string_view id, std::string_view button, bool) override {
        if (button != "left") return false;
        MapState& s = *s_;
        if (id == "ELW_LabelSmallButton") s.label_size = 1;
        else if (id == "ELW_LabelMediumButton") s.label_size = 2;
        else if (id == "ELW_LabelLargeButton") s.label_size = 3;
        else if (id == "ELW_CancelButton") s.label_window_open = false;
        else if (id == "ELW_DoneButton") {
            done(h);
            s.label_window_open = false;
        } else if (id == "ELW_ChooseColorButton") {
            // CColorPickerWnd::Open(this window, its colour); its notification 0x25 keeps the colour as given.
            auto st = s_;
            h.pick_color(s.label_color, [st, generation = s.layer_generation](std::uint32_t c) {
                if (generation == st->layer_generation && st->label_window_open) st->label_color = c;
            });
        } else {
            return false;
        }
        return true;
    }

private:
    // CMapToolbarWnd::WndNotification's notification 6 from the edit label window.
    void done(UiHost& h) {
        MapState& s = *s_;
        if (!s.can_edit() || !s.label_window_open) return;
        if (s.label_new) {
            if (auto me = s.player_map(h)) s.view.add_label(*me, s.label_color, s.label_size, s.label_text, measure_label);
        } else if (auto* l = s.view.label_by_id(s.label_id)) {
            if (s.hiding_floors() && !s.view.label_shown(*l, s.feet_z(h))) return;
            l->size = s.label_size;
            l->color = (l->color & 0xff000000u) | (s.label_color & 0xffffff);
            l->text = s.label_text;
            game::MapView::measure_label(*l, measure_label);
        }
        s.view.relayout = true;
    }
    std::shared_ptr<MapState> s_;
};

// ---------------------------------------------------------------- the hs functions

MapState* state_of(lua_State* L) { return static_cast<MapState*>(lua_touserdata(L, lua_upvalueindex(1))); }
UiHost* host_of(lua_State* L) { return static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(2))); }

glm::vec3 spawn_map(const game::Spawn& s) {
    return game::world_to_map(s.display_valid ? s.display_position : s.position);
}

// The spawns a server's plugin shows on the maps (ServerExtension::map_spawn; the stock maps show none), each with
// its place in map coordinates. The plugin starts from the con colour and the name. For the minimap only the spawns
// in and just round its circle are asked about: it draws a mark only inside, and asking the plugin about every spawn
// in a busy zone each frame cost a few milliseconds.
// (`from`, here and in FilteredSpawn: the actor's place in the collection's list, map_markers.)
struct SpawnMark {
    net::GameConnection::ActorRef actor;
    game::MapSpawnMark mark;
    glm::vec3 at{0.0f};
    std::size_t from = 0;
};
// A mark keeps of its spawn only what the maps read, not the whole record: a copy of game::Spawn (800 bytes and its
// strings and lists) per NPC in view, with /mapfilter npc on in a busy zone, was a cost the minimap paid every frame.
struct GroupSpawn {
    net::GameConnection::ActorRef actor;
    glm::vec3 at{0.0f};  // map coordinates (spawn_map)
    std::string name;    // as sent: the hover label
};
// The filter geometry's inputs (add_mark_geometry, add_target_geometry): the direction arrow, the marker's turn, the
// target's melee circle.
struct MarkMotion {
    glm::vec3 velocity{0.0f};
    float speed_run = 0.0f, heading = 0.0f;
    float melee_radius = 0.0f, model_scale = 0.0f, avatar_height = 0.0f;
    static MarkMotion of(const game::Spawn& s) {
        return {s.velocity, s.speed_run, s.heading, s.melee_radius, s.heights.model_scale, s.heights.avatar_height};
    }
};
struct FilteredSpawn {
    net::GameConnection::ActorRef actor;
    MarkMotion motion;
    game::MapSpawnMark mark;
    glm::vec3 at{0.0f};
    mq::MapFilter marker_filter = mq::MapFilter::Invalid;
    bool target = false;
    bool npc_allowed = false; // a living NPC passed the server's NPC map policy (map_markers)
    std::size_t from = 0;
};
struct GroundMark {
    std::uint32_t drop_id = 0;
    game::GroundObject object;
    game::MapSpawnMark mark;
    glm::vec3 at{0.0f};
};
struct MapFilterLine {
    glm::vec3 start{0.0f}, end{0.0f};
    std::uint32_t rgb = 0;
    // The place of the mark it belongs to: the minimap leaves it out with a mark that lies outside its circle. None
    // for the target's own lines, which reach in from outside.
    std::optional<glm::vec3> mark_at = std::nullopt;
};
struct MapFilterCircle {
    glm::vec3 center{0.0f};
    float radius = 0.0f;
    std::uint32_t rgb = 0;
};
struct MapMarkers {
    std::vector<GroupSpawn> group;
    std::vector<SpawnMark> custom;
    std::vector<FilteredSpawn> filtered;
    std::vector<GroundMark> ground;
    std::vector<MapFilterLine> lines;
    std::vector<MapFilterCircle> circles;
    int layer = 0;
};

// How long a map keeps the places of the spawns it marks before it looks them up again. The map itself, the player,
// the group and what a server hides are read at every draw (map_markers).
constexpr std::chrono::milliseconds kMapLook{250};
// The minimap looks this many map units past its circle, so a player who moves between two looks (100 units a second,
// faster than any mount) finds the marks at the new edge. Past it, the map looks again at once.
constexpr float kMapLookMargin = 25.0f;

// The policy's flags join its revision: a provider need not advance the revision when only its flags change.
using MapSourceStamp = std::tuple<std::uint64_t, std::uint64_t, std::uint32_t>;

// What the kept marks were made under. Any difference and the map looks again at once, whatever the clock says.
struct MapKeepKey {
    using ActorRef = net::GameConnection::ActorRef;
    std::uint64_t context = 0; // of the connection too: no two in this process have the same (interaction_context)
    MapSourceStamp stamp{};
    std::string zone;
    std::uint32_t target_id = 0;
    std::optional<ActorRef> target;
    std::array<std::optional<ActorRef>, game::kGroupSlots> group{};
    const mq::MapFilters* filters = nullptr;
    std::uint64_t filters_revision = 0;
    int active_layer = 0;
    bool grouped = false, hooks = false, npc_level = false;
    int player_level = 0; // the consider colours
    std::int32_t pvp_rules = 0;
    bool operator==(const MapKeepKey&) const = default;
};

// One view's marks between two looks. Only owned values and issued actor references: the world may change under it.
struct MapKeep {
    // A marked spawn as the look found it.
    struct Place {
        net::GameConnection::ActorRef actor;
        glm::vec3 at{0.0f};
        MarkMotion motion;
    };
    bool valid = false;
    std::chrono::steady_clock::time_point looked{};
    MapKeepKey key;
    glm::vec2 center{0.0f};
    float radius = 0.0f; // > 0: only the spawns this near `center` were marked (the minimap)
    // The marks as last drawn. The kept ones come first: this many of each list. After them the group members', which
    // are looked up at every draw.
    MapMarkers marks;
    std::size_t custom = 0, filtered = 0, lines = 0;
    std::vector<Place> places; // the kept marks' spawns in the marks' order, when hooks must be asked at every draw
};

constexpr int kMapCircleSegments = 36;
constexpr float kMapDegreesToRadians = glm::pi<float>() / 180.0f;
constexpr float kMapCircleStep = 360.0f / static_cast<float>(kMapCircleSegments);
constexpr float kMapVectorLength = 4.0f;
constexpr float kMapDiamondScale = 0.71f;
constexpr float kMapTriangleRadiusScale = 0.8660254037844386f; // MQ2Map: size * 1.5 * sqrt(3) / 3
constexpr float kMapTriangleSideOneDegrees = 210.0f;
constexpr float kMapTriangleSideTwoDegrees = 330.0f;
constexpr int kMapRingSegments = 8;
constexpr float kMapRingStartDegrees = 22.5f;
constexpr float kMapRingStepDegrees = 45.0f;

void append_map_marker(std::vector<MapFilterLine>& lines, glm::vec3 center, mq::MapMarker shape, int size,
                       float heading, std::uint32_t rgb, std::optional<glm::vec3> mark_at) {
    if (shape == mq::MapMarker::None) return;
    const float side = static_cast<float>(std::max(size, mq::kMapFilterMinMarkerSize));
    const auto add = [&](glm::vec2 a, glm::vec2 b) {
        lines.push_back({center + glm::vec3(a, 0.0f), center + glm::vec3(b, 0.0f), rgb, mark_at});
    };
    if (shape == mq::MapMarker::Square) {
        const float h = side * 0.5f;
        add({-h, -h}, {h, -h});
        add({h, -h}, {h, h});
        add({h, h}, {-h, h});
        add({-h, h}, {-h, -h});
    } else if (shape == mq::MapMarker::Diamond) {
        const float d = side * kMapDiamondScale;
        add({0, -d}, {d, 0});
        add({d, 0}, {0, d});
        add({0, d}, {-d, 0});
        add({-d, 0}, {0, -d});
    } else if (shape == mq::MapMarker::Triangle) {
        const float angle = game::heading_to_yaw(heading);
        const float radius = side * kMapTriangleRadiusScale;
        // MQ2Map's triangle is deliberately arrow-like: its first vertex uses +sin/+cos, the other two -sin/-cos.
        const glm::vec2 a(-std::sin(angle) * radius, -std::cos(angle) * radius);
        const float a1 = angle + kMapTriangleSideOneDegrees * kMapDegreesToRadians;
        const float a2 = angle + kMapTriangleSideTwoDegrees * kMapDegreesToRadians;
        const glm::vec2 b(-std::sin(a1) * radius, -std::cos(a1) * radius);
        const glm::vec2 c(std::sin(a2) * radius, std::cos(a2) * radius);
        add(a, b);
        add(b, c);
        add(c, a);
    } else if (shape == mq::MapMarker::Ring) {
        for (int i = 0; i < kMapRingSegments; ++i) {
            const float a = (kMapRingStartDegrees + static_cast<float>(i) * kMapRingStepDegrees) * kMapDegreesToRadians;
            const float b = (kMapRingStartDegrees + static_cast<float>(i + 1) * kMapRingStepDegrees) * kMapDegreesToRadians;
            add({std::sin(a) * side, std::cos(a) * side}, {std::sin(b) * side, std::cos(b) * side});
        }
    }
}

game::mechanics::SkillActor map_melee_actor(const MarkMotion& spawn) {
    game::mechanics::SkillActor actor;
    actor.melee_radius = spawn.melee_radius;
    actor.scale = spawn.model_scale;
    actor.avatar_height = spawn.avatar_height;
    return actor;
}

// The vectors and markers of the filter marks from `first` up to `last`.
void add_mark_geometry(const mq::MapFilters& filters, MapMarkers& markers, std::size_t first, std::size_t last) {
    if (!filters.enabled(mq::MapFilter::All)) return;
    for (std::size_t i = first; i < last; ++i) {
        const auto& spawn = markers.filtered[i];
        const auto mark_at = spawn.target ? std::nullopt : std::optional(spawn.at);
        if (filters.enabled(mq::MapFilter::Vector)) {
            glm::vec2 delta;
            if (spawn.motion.speed_run > 0.0f) {
                const glm::vec3 velocity = game::world_to_server(spawn.motion.velocity);
                delta = {-velocity.x, -velocity.y};
            } else {
                const float angle = game::heading_to_yaw(spawn.motion.heading);
                delta = {-std::sin(angle), -std::cos(angle)};
            }
            if (glm::dot(delta, delta) > 0.0f)
                markers.lines.push_back({spawn.at, spawn.at + glm::vec3(delta * kMapVectorLength, 0.0f), spawn.mark.rgb,
                                         mark_at});
        }
        if (filters.enabled(mq::MapFilter::Marker)) {
            const auto& state = filters.state(spawn.marker_filter);
            append_map_marker(markers.lines, spawn.at, state.marker, state.marker_size, spawn.motion.heading,
                              spawn.mark.rgb, mark_at);
        }
    }
}

// The player's circles, and the line to the target and its circles: from the player's place now to the target's mark
// as it is drawn.
void add_target_geometry(const net::GameConnection& connection, const mq::MapFilters& filters, MapMarkers& markers) {
    if (!filters.enabled(mq::MapFilter::All)) return;
    const game::Spawn* player = connection.world().player();
    if (!player) return;
    const glm::vec3 me = game::world_to_map(mq::spawn_position(*player));
    auto circle = [&](mq::MapFilter filter, glm::vec3 center, float radius) {
        if (radius <= 0.0f) return;
        markers.circles.push_back({center, radius, filters.state(filter).rgb});
    };
    if (filters.enabled(mq::MapFilter::CastRadius)) circle(mq::MapFilter::CastRadius, me, filters.state(mq::MapFilter::CastRadius).radius);
    if (filters.enabled(mq::MapFilter::SpellRadius)) circle(mq::MapFilter::SpellRadius, me, filters.state(mq::MapFilter::SpellRadius).radius);

    const auto target = std::find_if(markers.filtered.begin(), markers.filtered.end(),
                                     [](const FilteredSpawn& spawn) { return spawn.target; });
    if (target == markers.filtered.end()) return;
    if (filters.enabled(mq::MapFilter::TargetLine))
        markers.lines.push_back({me, target->at, filters.state(mq::MapFilter::TargetLine).rgb, std::nullopt});
    if (filters.enabled(mq::MapFilter::TargetRadius))
        circle(mq::MapFilter::TargetRadius, target->at, filters.state(mq::MapFilter::TargetRadius).radius);
    if (filters.enabled(mq::MapFilter::TargetMelee)) {
        const auto a = map_melee_actor(MarkMotion::of(*player)), b = map_melee_actor(target->motion);
        circle(mq::MapFilter::TargetMelee, target->at, game::mechanics::melee_range(&a, &b));
    }
}

// Collect every marker source before drawing. Providers may synchronously change the world, roster or their own
// permissions: only owned values and issued actor references cross those calls. The local player's direct marker
// never enters this path, and MARKER admission does not consult Find/navigation flags.
//
// The spawns' places are looked up every kMapLook and kept in the view's MapKeep, in map units, so the marks move with
// the map in between; at once when anything in MapKeepKey changes. At every draw: the group members, the target line's
// start and the player's circles, and the server's word on each kept mark (map_visible, NPC Find and map_spawn), since
// a provider may change its answer without a new revision and what it hides may not stay in view.
//
// `reach` > 0: only the marks within this many map units of `from` can show (the minimap's circle). The answer may hold
// some just past it, which the draw leaves out. It stays valid until the view's next call.
const MapMarkers& map_markers(UiHost& h, MapState& s, MapViewIndex view, float reach = 0.0f, glm::vec2 from = {}) {
    static const MapMarkers none;
    static thread_local bool collecting = false;
    if (collecting) return none; // a provider's own draw: the outer collection may be using this view's marks
    auto& slot = s.keeps[view];
    if (!slot) slot = std::make_shared<MapKeep>();
    const auto keep_owner = slot; // a provider may end the state while it runs
    MapKeep& keep = *keep_owner;
    const bool was_valid = std::exchange(keep.valid, false); // until this collection ends well
    mq::MapFilters* const filters = h.map_filters;
    if (!h.conn || (filters && filters->vanilla_mode())) return none;
    const int active_layer = s.view.active_layer;
    const bool show_group = s.view.show_group;
    collecting = true;
    struct Finish { ~Finish() { collecting = false; } } finish;
    try {
        const net::GameConnection& c = *h.conn;
        const auto context = c.interaction_context();
        auto current = [&] { return h.conn == &c && c.interaction_context() == context; };
        auto source = [&]() -> std::optional<MapSourceStamp> {
            if (!current()) return std::nullopt;
            const auto policy = c.server_ext().map_policy(c);
            if (!current()) return std::nullopt;
            const auto life = c.server_ext().lifecycle_revision(c);
            if (!current()) return std::nullopt;
            return MapSourceStamp{policy.revision, life, policy.flags};
        };
        const auto stamp = source();
        if (!stamp) return none;
        // /mapfilter's marks for living NPCs follow the server's NPC map policy as the packs' Find overlays do: none
        // when it hides stock NPCs, disables NPC Find or supplies its own spawn marks; only listed NPCs with
        // server-only Find; and each one through the Find visibility hook. The current target is exempt (the player
        // already has it; its line, circles and mark stay), and so are corpses, which Find never lists.
        const game::MapPolicy npc_policy{std::get<2>(*stamp), {}, 0};
        const bool npc_marks = npc_policy.npc_find_enabled() &&
            !(npc_policy.flags & (game::MapPolicyHideStockNpcs | game::MapPolicyCustomSpawns));
        const bool npc_server_only = npc_policy.npc_find_server_only();
        auto policy_npc = [](const std::optional<mq::MapFilterMark>& mark, const game::Spawn& sp) {
            return mark && !mark->is_target() && sp.is_npc && !sp.is_corpse;
        };
        std::array<std::string, game::kGroupSlots> names{};
        const bool grouped = show_group && c.group().active;
        if (grouped)
            for (std::size_t i = 0; i < names.size(); ++i) names[i] = c.group().slots[i].name;
        auto same_group = [&] {
            if (!grouped || !c.group().active) return false;
            for (std::size_t i = 0; i < names.size(); ++i)
                if (names[i] != c.group().slots[i].name) return false;
            return true;
        };
        auto member = [&](const game::Spawn& sp) {
            return std::any_of(names.begin(), names.end(), [&](const std::string& name) {
                return !name.empty() && iequals(name, sp.name);
            });
        };
        // The roster's slot order and its first matching actor each, including when two actors share a name.
        std::array<std::optional<net::GameConnection::ActorRef>, game::kGroupSlots> group_actors{};
        if (grouped)
            for (const auto& [id, sp] : c.world().spawns) {
                if (id == c.world().player_id) continue;
                for (std::size_t i = 0; i < names.size(); ++i)
                    if (!group_actors[i] && !names[i].empty() && iequals(names[i], sp.name))
                        group_actors[i] = c.captureActorRef(id);
            }
        auto group_actor = [&](const net::GameConnection::ActorRef& actor) {
            return std::any_of(group_actors.begin(), group_actors.end(),
                               [&](const auto& candidate) { return candidate && *candidate == actor; });
        };
        auto lookup = [&](const net::GameConnection::ActorRef& actor) -> const game::Spawn* {
            if (!current() || !c.matches(actor)) return nullptr;
            return &c.world().spawns.at(actor.id);
        };
        const bool npc_level = h.get_option && h.get_option("qol_npc_level") > 0; // the QoL tab's NPC level
        // Whether a plugin's or script's map_visible or map_spawn can answer (ServerExtension::map_hooks). Without
        // one, nothing in the loop below runs a provider's code: the live spawn is read in place (nothing can change
        // the world under it), and no spawn is asked for a custom mark, the stock answer being none. With one, each
        // provider call is given an owned copy and the spawn is looked up again after it. Either way a mark takes only
        // the fields it needs, in the checks after the final source query: copies of every spawn in view each
        // frame were the minimap's hitches in a busy zone.
        const bool hooks = c.server_ext().map_hooks(c);
        if (!current()) return none;

        MapKeepKey key;
        key.context = context;
        key.stamp = *stamp;
        key.zone = s.zone;
        key.target_id = c.world().target_id;
        key.target = c.captureActorRef(key.target_id);
        key.group = group_actors;
        key.filters = filters;
        key.filters_revision = filters ? filters->revision() : 0;
        key.active_layer = active_layer;
        key.grouped = grouped;
        key.hooks = hooks;
        key.npc_level = npc_level;
        key.player_level = static_cast<int>(c.player_status().level);
        key.pvp_rules = c.pvp_rules();
        const auto now = ScopedMapClockForTest::read();
        // With server-only Find the server's list decides, and it changes without the policy.
        constexpr std::uint32_t kMaxListedId = 0xffff; // the list's ids are 16 bits
        auto listed = [&](std::uint32_t id) { return id <= kMaxListedId && c.findable_npcs().contains(id); };
        auto unlisted = [&](const FilteredSpawn& f) { return f.npc_allowed && !listed(f.actor.id); };
        const bool in_reach = reach > 0.0f
            ? keep.radius > 0.0f && glm::distance(from, keep.center) + reach <= keep.radius
            : keep.radius <= 0.0f;
        const bool in_time = now >= keep.looked && now - keep.looked < kMapLook;
        const bool kept = was_valid && in_time && in_reach && keep.key == key &&
            !(npc_server_only && std::any_of(keep.marks.filtered.begin(), keep.marks.filtered.end(), unlisted));
        if (!kept) {
            keep.looked = now;
            keep.key = std::move(key);
            keep.center = from;
            keep.radius = reach > 0.0f ? reach + kMapLookMargin : 0.0f;
            keep.custom = keep.filtered = keep.lines = 0;
            keep.places.clear();
        } else if (hooks) {
            keep.custom = keep.filtered = keep.lines = 0; // asked about again below, at their kept places
        }
        auto in_view = [&](const glm::vec3& at) {
            return keep.radius <= 0.0f || glm::distance(glm::vec2(at), keep.center) <= keep.radius;
        };

        // The spawns to go over: at a look every one; between two looks the group members, and with hooks the marked
        // ones, each at its kept place. The group members come last, so what is kept is the front of every list.
        struct Candidate {
            net::GameConnection::ActorRef actor;
            const MapKeep::Place* kept = nullptr;
            bool group = false;
        };
        std::vector<Candidate> actors;
        if (!kept) {
            for (const auto& [id, sp] : c.world().spawns) {
                (void)sp;
                if (id == c.world().player_id) continue;
                if (auto actor = c.captureActorRef(id); actor && !group_actor(*actor)) actors.push_back({*actor});
            }
        } else if (hooks) {
            for (const auto& place : keep.places) actors.push_back({place.actor, &place});
        }
        for (const auto& member_actor : group_actors)
            if (member_actor && std::none_of(actors.begin(), actors.end(), [&](const Candidate& known) {
                    return known.actor == *member_actor; // (two slots of one name)
                }))
                actors.push_back({*member_actor, nullptr, true});
        auto place_of = [](const Candidate& candidate, const game::Spawn& sp) {
            return candidate.kept ? candidate.kept->at : spawn_map(sp);
        };
        std::optional<mq::SpawnSearchMatcher> custom_matcher;
        if (!actors.empty() && filters && filters->custom_enabled() && filters->custom_search()) {
            mq::SearchSources search_sources = mq::sources_of(c);
            if (h.tlo_context) search_sources.can_see = h.tlo_context().can_see;
            custom_matcher.emplace(*filters->custom_search(), c.world(), search_sources);
        }
        auto filter_input = [&](const game::Spawn& sp, bool group) {
            mq::MapFilterSpawnInput input;
            input.npc_level = npc_level;
            input.target = sp.id == c.world().target_id;
            input.group = group;
            input.player_level = static_cast<int>(c.player_status().level);
            input.pvp_rules = c.pvp_rules();
            input.custom = custom_matcher ? &*custom_matcher : nullptr;
            return input;
        };
        MapMarkers out = std::move(keep.marks); // (its lists keep their memory from draw to draw)
        keep.marks = {};
        out.layer = active_layer;
        out.group.clear();
        out.circles.clear();
        out.custom.resize(keep.custom);
        out.filtered.resize(keep.filtered);
        out.lines.resize(keep.lines);
        if (!kept) out.ground.clear();
        for (std::size_t from_index = 0; from_index < actors.size(); ++from_index) {
            const Candidate& candidate = actors[from_index];
            const auto& actor = candidate.actor;
            const game::Spawn* live = lookup(actor);
            if (!live) continue;
            const bool visible = in_view(place_of(candidate, *live));
            const bool is_target = live->id == c.world().target_id;
            // Offscreen non-targets cannot contribute marker geometry.
            if (!visible && !is_target) continue;
            const bool group = candidate.group;
            const bool custom = hooks && visible;
            std::optional<mq::MapFilterMark> filtered;
            // The current target also feeds TargetLine/TargetRadius/TargetMelee when it is outside the minimap's
            // circle: those lines and arcs can still cross into view. Its own dot and label remain clipped.
            // (spawn_mark is the client's own: it calls no provider.)
            if (filters) {
                filtered = filters->spawn_mark(*live, filter_input(*live, group));
                if (filtered && !visible && !filtered->is_target()) filtered.reset();
            }
            if (!group && !custom && !filtered) continue;
            if (!visible && !(filtered && filtered->is_target())) continue;
            const bool npc_check = policy_npc(filtered, *live);
            bool admitted_visible = visible;
            bool npc_allowed = false;
            if (hooks) {
                const game::Spawn asked = *live; // owned: the provider may change the world
                const bool allowed = c.server_ext().map_visible(c, asked, 0); // HAILSTONE_MAP_VISIBLE_MARKER
                // (npc_find_visible asks the HAILSTONE_MAP_FIND hook and pins the actor it asked about)
                npc_allowed = npc_check && allowed && npc_marks && c.npc_find_visible(asked.id, npc_server_only);
                live = lookup(actor);
                if (!live || !allowed) continue;
                admitted_visible = in_view(place_of(candidate, *live));
                if (filters && (admitted_visible || live->id == c.world().target_id)) {
                    filtered = filters->spawn_mark(*live, filter_input(*live, group));
                    if (filtered && !admitted_visible && !filtered->is_target()) filtered.reset();
                } else {
                    filtered.reset();
                }
            } else {
                // map_visible is the stock yes, so only the NPC policy is left to ask.
                npc_allowed = npc_check && npc_marks && c.npc_find_visible(live->id, npc_server_only);
            }
            if (policy_npc(filtered, *live) && !npc_allowed) filtered.reset();
            if (!group && !custom && !filtered) continue;
            if (!admitted_visible && !(filtered && filtered->is_target())) continue;
            std::optional<game::MapSpawnMark> mark;
            if (custom) {
                game::MapSpawnMark d;
                game::Con con = game::con_level(*live, static_cast<int>(c.player_status().level), c.pvp_rules());
                if (con != game::Con::None) d.rgb = game::con_rgb(con);
                d.label = game::display_name(live->name);
                const game::Spawn asked = *live;
                mark = c.server_ext().map_spawn(c, asked, d);
                live = lookup(actor);
                if (!live) continue;
            }
            // A filtered mark replaces Hailstone's stock group dot for that actor, so one spawn is not drawn twice.
            // (Their places, names and motion are filled in by the checks below.)
            if (group && !filtered && same_group() && member(*live)) out.group.push_back({actor, {}, {}});
            if (filtered && (admitted_visible || filtered->is_target())) {
                game::MapSpawnMark m;
                m.rgb = filtered->rgb;
                m.layer = active_layer;
                m.label = std::move(filtered->label);
                out.filtered.push_back({actor, {}, std::move(m), place_of(candidate, *live),
                                        filtered->marker_filter, filtered->is_target(), npc_allowed, from_index});
            }
            if (mark) {
                const glm::vec3 mark_at = place_of(candidate, *live);
                if (in_view(mark_at)) out.custom.push_back({actor, std::move(*mark), mark_at, from_index});
            }
        }
        if (!kept && filters && filters->ground_visible()) {
            for (const auto& object : c.ground_objects()) {
                const glm::vec3 at = game::world_to_map(object.position);
                if (!in_view(at)) continue;
                game::MapSpawnMark mark;
                mark.rgb = filters->state(mq::MapFilter::Ground).rgb;
                mark.layer = active_layer;
                mark.label = mq::MapFilters::ground_label(object);
                out.ground.push_back({object.drop_id, object, std::move(mark), at});
            }
        }
        // The final source query can itself reenter. Validate context, actors and roster after it, without any
        // further provider calls, so a later member's callback cannot leave an earlier member's stale snapshot.
        if (!current() || source() != stamp || !current()) return none;
        if (!same_group()) out.group.clear();
        // Nothing below calls a provider, so a looked-up spawn stays valid while it is read. A mark takes the few
        // fields it needs (GroupSpawn, MarkMotion), not a copy of the spawn.
        std::erase_if(out.group, [&](GroupSpawn& g) {
            const game::Spawn* sp = lookup(g.actor);
            if (!sp || !member(*sp)) return true;
            g.at = spawn_map(*sp);
            g.name = sp->name;
            return false;
        });
        std::vector<GroupSpawn> ordered;
        for (const auto& actor : group_actors) {
            if (!actor) continue;
            const auto found = std::find_if(out.group.begin(), out.group.end(), [&](const GroupSpawn& g) {
                return g.actor == *actor;
            });
            if (found != out.group.end()) ordered.push_back(*found);
        }
        out.group = std::move(ordered);
        // Of the lists with kept marks only the part collected now.
        auto erase_new_if = [](auto& list, std::size_t first, auto&& gone) {
            list.erase(std::remove_if(list.begin() + static_cast<std::ptrdiff_t>(first), list.end(), gone), list.end());
        };
        erase_new_if(out.custom, keep.custom, [&](SpawnMark& m) {
            const game::Spawn* sp = lookup(m.actor);
            if (!sp) return true;
            m.at = place_of(actors[m.from], *sp);
            return !in_view(m.at);
        });
        erase_new_if(out.filtered, keep.filtered, [&](FilteredSpawn& f) {
            const game::Spawn* sp = lookup(f.actor);
            if (!sp) return true;
            const Candidate& candidate = actors[f.from];
            f.motion = candidate.kept ? candidate.kept->motion : MarkMotion::of(*sp);
            f.at = place_of(candidate, *sp);
            if (!filters) return true;
            const auto mark = filters->spawn_mark(*sp, filter_input(*sp, same_group() && member(*sp)));
            if (!mark) return true;
            if (policy_npc(mark, *sp) &&
                (!f.npc_allowed || (npc_server_only && !listed(sp->id))))
                return true;
            f.mark.rgb = mark->rgb;
            f.mark.label = std::move(mark->label);
            f.marker_filter = mark->marker_filter;
            f.target = mark->is_target();
            return !f.target && !in_view(f.at);
        });
        // One table of the current ground objects for every mark, not a scan of them per mark. Nothing below calls
        // a provider, so the pointers stay valid. (The first object with an id wins, as a scan would find it.)
        std::unordered_map<std::uint32_t, const game::GroundObject*> ground_now;
        if (!kept && !out.ground.empty()) {
            ground_now.reserve(c.ground_objects().size());
            for (const auto& object : c.ground_objects()) ground_now.emplace(object.drop_id, &object);
        }
        if (!kept) std::erase_if(out.ground, [&](GroundMark& g) {
            const auto found = ground_now.find(g.drop_id);
            if (found == ground_now.end()) return true;
            g.object = *found->second;
            g.at = game::world_to_map(g.object.position);
            g.mark.label = mq::MapFilters::ground_label(g.object);
            return !in_view(g.at);
        });
        // What the next draws keep: the marks before the first group member's.
        auto kept_part = [&](const auto& list) {
            return static_cast<std::size_t>(std::find_if(list.begin(), list.end(), [&](const auto& m) {
                return m.from < actors.size() && actors[m.from].group;
            }) - list.begin());
        };
        if (!kept || hooks) {
            keep.custom = kept_part(out.custom);
            keep.filtered = kept_part(out.filtered);
            if (filters) add_mark_geometry(*filters, out, 0, keep.filtered);
            keep.lines = out.lines.size();
        }
        if (!kept && hooks) {
            std::vector<bool> marked(actors.size());
            for (std::size_t i = 0; i < keep.custom; ++i) marked[out.custom[i].from] = true;
            for (std::size_t i = 0; i < keep.filtered; ++i) marked[out.filtered[i].from] = true;
            for (std::size_t i = 0; i < actors.size(); ++i) {
                if (!marked[i]) continue;
                if (const game::Spawn* sp = lookup(actors[i].actor))
                    keep.places.push_back({actors[i].actor, spawn_map(*sp), MarkMotion::of(*sp)});
            }
        }
        if (filters) {
            add_mark_geometry(*filters, out, keep.filtered, out.filtered.size());
            add_target_geometry(c, *filters, out);
        }
        keep.marks = std::move(out);
        keep.valid = true;
        // A cached HUD draws this window again only when something moves. The mob that moved last may stand still by
        // now, and these places are from before that: ask for the look that is due.
        if (kept) ui::lua::paint::note_redraw_in(keep.looked + kMapLook - now);
        return keep.marks;
    } catch (...) {
        // A failing provider cannot unwind through a Lua draw entrypoint or turn a failed filter into allowance.
        return none;
    }
}

// A mark as the view shows its labels: on a shown layer and, with the height filter, near the player's feet.
template <typename T>
bool mark_shown(const game::MapView& v, const T& m, std::optional<float> feet) {
    return v.layer_shown(m.mark.layer) && v.z_shown(m.at.z, m.at.z, feet);
}

// A screen rectangle's four numbers from argument i on, as floats (true), or false when one is not a number or lies
// past any screen: cast as they are they could overflow float (undefined) and carry the map's mapping past int's range
// (the pan and the label layout are ints).
constexpr double kMaxCoord = 1e6;
// n numbers from argument i on, as floats (true), or false when one is not finite or lies past kMaxCoord (a screen
// position, or a point of a zone's map: no zone reaches that far).
bool coords_arg(lua_State* L, int i, int n, float* out) {
    bool sound = true;
    for (int k = 0; k < n; ++k) {
        const double c = luaL_checknumber(L, i + k);
        sound = sound && std::isfinite(c) && std::fabs(c) <= kMaxCoord;
        out[k] = sound ? static_cast<float>(c) : 0.0f;
    }
    return sound;
}
bool rect_arg(lua_State* L, int i, float out[4]) { return coords_arg(L, i, 4, out); }
// An optional coordinate at argument i (fallback when missing), or nullopt when it is not finite or out of range.
std::optional<float> opt_coord_arg(lua_State* L, int i, float fallback) {
    const double c = luaL_optnumber(L, i, fallback);
    if (!std::isfinite(c) || std::fabs(c) > kMaxCoord) return std::nullopt;
    return static_cast<float>(c);
}
// A scale (screen pixels per original pixel) from argument i: 1 when missing, not a number or outside 0.05..100.
float scale_arg(lua_State* L, int i) {
    const double scale = luaL_optnumber(L, i, 1.0);
    return std::isfinite(scale) && scale >= 0.05 && scale <= 100.0 ? static_cast<float>(scale) : 1.0f;
}

// Work back from the player, spacing the dots in pixels so zooming out never turns them into a solid line.
void draw_breadcrumbs(const MapState& s, glm::vec3 me, ImDrawList* dl, const auto& project, float circle = 0.0f) {
    const auto& trail = s.trail;
    if (!trail.count || !s.view.current_zone) return;
    const auto now = ScopedMapClockForTest::read();
    const ImVec2 lo = dl->GetClipRectMin(), hi = dl->GetClipRectMax();
    const ImVec2 center = project(me.x, me.y);
    const bool mini = circle > 0.0f;
    const float gap = mini ? 8.0f : 10.0f;
    ImVec2 last = center;
    glm::vec2 previous(me);
    float walked = 0.0f;
    bool visible = false;
    for (std::size_t i = 0; i < trail.count; ++i) {
        const auto& point = trail.newest(i);
        const auto age = now - point.time;
        if (age >= BreadcrumbTrail::lifetime) break;
        const auto& p = point.pos;
        walked += glm::distance(previous, glm::vec2(p));
        previous = glm::vec2(p);
        if (!s.view.passes_height_filter(p.z, p.z, me.z)) continue;
        const ImVec2 q = project(p.x, p.y);
        if (q.x < lo.x || q.x >= hi.x || q.y < lo.y || q.y >= hi.y) continue;
        const float dx = q.x - last.x, dy = q.y - last.y;
        if (dx * dx + dy * dy < gap * gap) continue;
        // Distance makes even a short run legible. Time fades the trail away while standing still.
        float alpha = 1.0f - std::chrono::duration<float>(age).count() / BreadcrumbTrail::lifetime.count();
        alpha *= std::max(0.08f, 1.0f - walked / 460.0f) * s.view.z_fade(p.z, me.z);
        if (mini) {
            const float edge = circle - std::hypot(q.x - center.x, q.y - center.y);
            if (edge < 6.0f) continue;
            alpha *= std::min(1.0f, edge / 29.0f);
        }
        if (alpha <= 0.0f) continue;
        last = q;
        const float radius = (mini ? 3.6f : 4.0f) * (0.64f + 0.36f * alpha);
        dl->AddCircleFilled(q, radius + 1.2f, faded(IM_COL32(14, 52, 79, 245), alpha));
        dl->AddCircleFilled(q, radius, faded(IM_COL32(102, 214, 255, 255), alpha));
        dl->AddCircleFilled(q, radius * 0.62f, faded(IM_COL32(196, 242, 255, 180), alpha));
        visible = true;
    }
    if (visible) ui::lua::paint::note_redraw_in(BreadcrumbTrail::interval);
}

// hs.DrawMap(x0, y0, x1, y1 [, hovered [, scale]])   -- draws the map into that screen rectangle of the current
// window as MapViewMap::Draw draws it; scale: screen pixels per original pixel (the window's), default 1
int DrawMap(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    float area[4];
    const bool sound = rect_arg(L, 1, area);
    bool hovered = lua_toboolean(L, 5) != 0;
    const float k = scale_arg(L, 6);
    s.hover_line = nullptr;
    s.hover_label = nullptr;
    const float x0 = area[0], y0 = area[1], x1 = area[2], y1 = area[3];
    if (!sound || !h.in_game || x1 <= x0 || y1 <= y0) return 0;
    auto& v = s.view;
    float cw = (x1 - x0) / k, ch = (y1 - y0) / k; // the client area in original pixels
    s.drawn = true;
    s.ox = x0;
    s.oy = y0;
    s.k = k;
    s.area_w = cw;
    s.area_h = ch;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(ImVec2(x0, y0), ImVec2(x1, y1), true);
    auto S = [&](float gx, float gy) { return ImVec2(x0 + gx * k, y0 + gy * k); };
    auto line = [&](float ax, float ay, float bx, float by, ImU32 col) { dl->AddLine(S(ax, ay), S(bx, by), col, std::max(1.0f, k)); };
    auto cross = [&](float gx, float gy, ImU32 col) { // sub_006cb4e0: the X a find ends with
        float cx = std::trunc(gx), cy = std::trunc(gy);
        const float d[6][4] = {{6, -6, -6, 6}, {-6, -6, 6, 6}, {5, -6, -7, 6}, {-7, -6, 5, 6}, {7, -6, -5, 6}, {-5, -6, 7, 6}};
        for (const auto& o : d) line(cx + o[0], cy + o[1], cx + o[2], cy + o[3], col);
    };

    auto me = s.player_map(h);
    auto feet = s.feet_z(h);
    v.precalc(me ? std::optional<glm::vec2>(glm::vec2(*me)) : std::nullopt, s.label_box(h), s.find_box(h));
    auto T = [&](float x, float y) { return v.transform(x, y, cw, ch); };
    bool edit = s.edit_mode();
    const bool vanilla = h.map_filters && h.map_filters->vanilla_mode();
    const bool normal_labels = !h.map_filters || h.map_filters->enabled(mq::MapFilter::NormalLabels);
    const bool labels_visible = normal_labels || edit; // the editor needs the labels it edits
    auto draw_filtered_mark = [&](const auto& mk, bool show_label) {
        if (!mark_shown(v, mk, feet)) return;
        glm::vec2 p = T(mk.at.x, mk.at.y);
        const float gx = std::trunc(p.x), gy = std::trunc(p.y);
        const ImU32 col = faded(color(mk.mark.rgb, 0xff), v.z_fade(mk.at.z, feet));
        line(gx - 2, gy, gx + 3, gy, col);
        line(gx, gy - 2, gx, gy + 3, col);
        if (!show_label || mk.mark.label.empty()) return;
        MapFont f = map_font(1, k);
        const float fs = f.height * k;
        ImVec2 tp = S(gx + 4, gy - std::trunc(f.height / 2));
        dl->AddText(f.font, fs, ImVec2(std::trunc(tp.x), std::trunc(tp.y)), col, mk.mark.label.c_str(), nullptr, 300.0f * k);
    };

    // The mouse in the original's pixels; the drag's pan follows it (CMapViewWnd::OnProcessFrame).
    ImVec2 mouse = ui_mouse_pos();
    float mx = (mouse.x - x0) / k, my = (mouse.y - y0) / k;
    bool mouse_in = hovered && mx >= 0 && my >= 0 && mx < cw && my < ch;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) s.panning = s.lasso = false;
    if (s.panning) {
        v.pan_x = static_cast<int>(s.anchor_x + mx);
        v.pan_y = static_cast<int>(s.anchor_y + my);
        v.precalc(me ? std::optional<glm::vec2>(glm::vec2(*me)) : std::nullopt, s.label_box(h), s.find_box(h));
    }

    // Labels are placed again when asked (zoom, filters, a load): in the client area at the origin.
    if (!v.labels.empty() && v.relayout) {
        v.place_labels(cw, ch, 0, 0, static_cast<int>(cw), static_cast<int>(ch));
        v.relayout_zoom = v.zoom;
        v.relayout = false;
    }

    // Vanilla keeps the map's lines and its mouse mapping, but no labels, paths, marks or editor overlays. What the
    // pack draws over the map itself is the pack's to leave out (hs.MapVanilla).
    if (vanilla) {
        for (auto& l : v.lines) {
            if (!v.line_shown(l, feet)) continue;
            glm::vec2 a = T(l.start.x, l.start.y), b = T(l.end.x, l.end.y);
            line(a.x, a.y, b.x, b.y, faded(color(l.color), v.z_fade(l.start.z, l.end.z, feet)));
        }
        dl->PopClipRect();
        return 0;
    }

    // Hover: a group member within 5 pixels first; else the nearest label within 20 and, editing, the nearest line
    // within 3 (the label wins a tie).
    // Find can consult providers too. Copy its points first, so neither its storage nor marker hover/drawing
    // borrows world state across another provider call.
    const auto* find_connection = h.conn;
    const auto find_context = find_connection ? find_connection->interaction_context() : 0;
    const auto* path = s.path(h);
    const bool have_path = path != nullptr;
    const auto find_points = path ? path->points() : std::vector<glm::vec3>{};
    static const MapMarkers no_markers;
    const MapMarkers& markers = v.current_zone && me ? map_markers(h, s, kMapWindowView) : no_markers;
    const auto& members = markers.group;
    const auto& marks = markers.custom;
    const GroupSpawn* hover_member = nullptr;
    const SpawnMark* hover_mark = nullptr;
    if (mouse_in) {
        float best = 5.0f;
        for (const auto& sp : members) {
            const glm::vec3& m = sp.at;
            glm::vec2 p = T(m.x, m.y);
            float d = std::hypot(p.x - mx, p.y - my);
            if (d < best) {
                best = d;
                hover_member = &sp;
            }
        }
        // Then a plugin's spawn within 5 pixels.
        for (const auto& mk : marks) {
            if (hover_member) break;
            if (!mark_shown(v, mk, feet)) continue;
            glm::vec2 p = T(mk.at.x, mk.at.y);
            float d = std::hypot(p.x - mx, p.y - my);
            if (d < best) {
                best = d;
                hover_mark = &mk;
            }
        }
    }
    if (mouse_in && labels_visible && !hover_member && !hover_mark) {
        float best_label = 20.0f, best_line = 3.0f;
        for (auto& l : v.labels) {
            if (!v.label_shown(l, feet)) continue;
            glm::vec2 p = T(l.pos.x, l.pos.y);
            float d = std::hypot(mx - p.x, my - p.y);
            if (d < best_label) {
                best_label = d;
                s.hover_label = &l;
            }
        }
        if (edit) {
            for (auto& l : v.lines) {
                if (!v.line_shown(l, feet)) continue;
                glm::vec2 a = T(l.start.x, l.start.y), b = T(l.end.x, l.end.y);
                float d = segment_distance(mx, my, a.x, a.y, b.x, b.y);
                if (d < best_line) {
                    best_line = d;
                    s.hover_line = &l;
                }
            }
            if (s.hover_line && s.hover_label) {
                if (best_label <= best_line) s.hover_line = nullptr;
                else s.hover_label = nullptr;
            }
        }
    }

    // The lasso (Ctrl + drag while editing).
    bool lasso = s.lasso && edit;
    float lx0 = std::min(s.anchor_x, mx), lx1 = std::max(s.anchor_x, mx);
    float ly0 = std::min(s.anchor_y, my), ly1 = std::max(s.anchor_y, my);
    auto in_lasso = [&](glm::vec2 p) {
        float x = std::trunc(p.x), y = std::trunc(p.y);
        return x >= lx0 && x < lx1 && y >= ly0 && y < ly1;
    };

    // The lines.
    for (auto& l : v.lines) {
        if (!v.line_shown(l, feet)) continue;
        glm::vec2 a = T(l.start.x, l.start.y), b = T(l.end.x, l.end.y);
        bool lit = &l == s.hover_line || (edit && v.is_marked(&l)) || (lasso && in_lasso(a) && in_lasso(b));
        line(a.x, a.y, b.x, b.y, lit ? color(kHighlight) : faded(color(l.color), v.z_fade(l.start.z, l.end.z, feet)));
    }
    if (me) draw_breadcrumbs(s, *me, dl, [&](float x, float y) {
        const auto p = T(x, y);
        return S(p.x, p.y);
    });
    // The line being walked.
    if (v.line_active && me) {
        glm::vec2 a = T(v.current_point.x, v.current_point.y), b = T(me->x, me->y);
        line(a.x, a.y, b.x, b.y, color(v.current_color));
    }
    // /mapfilter's vectors, markers and target line, then its radius circles.
    if (v.layer_shown(markers.layer)) {
        for (const auto& overlay : markers.lines) {
            if (!v.z_shown(overlay.start.z, overlay.end.z, feet)) continue;
            glm::vec2 a = T(overlay.start.x, overlay.start.y), b = T(overlay.end.x, overlay.end.y);
            line(a.x, a.y, b.x, b.y, faded(color(overlay.rgb, 0xff), v.z_fade(overlay.start.z, overlay.end.z, feet)));
        }
        for (const auto& circle : markers.circles) {
            if (!v.z_shown(circle.center.z, circle.center.z, feet)) continue;
            const ImU32 col = faded(color(circle.rgb, 0xff), v.z_fade(circle.center.z, feet));
            for (int i = 0; i < kMapCircleSegments; ++i) {
                const float a = static_cast<float>(i) * kMapCircleStep * kMapDegreesToRadians;
                const float b = static_cast<float>(i + 1) * kMapCircleStep * kMapDegreesToRadians;
                const glm::vec2 p = T(circle.center.x + std::cos(a) * circle.radius, circle.center.y + std::sin(a) * circle.radius);
                const glm::vec2 q = T(circle.center.x + std::cos(b) * circle.radius, circle.center.y + std::sin(b) * circle.radius);
                line(p.x, p.y, q.x, q.y, col);
            }
        }
    }
    // The find path, from the player to its last point and on to the destination, with an X there; else a failed
    // find's X; else the selected label's X. The path and the failed X only on the player's zone.
    const bool path_current = h.conn == find_connection && (!h.conn || h.conn->interaction_context() == find_context);
    if ((have_path || v.failed_find) && !v.current_zone) {
        // another zone's map: neither (nor the label's X)
    } else if (have_path && path_current && me) {
        const auto& pts = find_points;
        glm::vec2 prev = T(me->x, me->y);
        for (std::size_t i = pts.size(); i-- > 0;) {
            glm::vec3 m = game::world_to_map(pts[i]);
            glm::vec2 p = T(m.x, m.y);
            line(prev.x, prev.y, p.x, p.y, color(v.path_color));
            prev = p;
            if (i == 0) cross(p.x, p.y, color(v.path_color));
        }
    } else if (v.failed_find) {
        glm::vec3 m = game::world_to_map(v.failed_point);
        glm::vec2 p = T(m.x, m.y);
        cross(p.x, p.y, color(v.path_color));
    } else if (v.selected_label) {
        glm::vec2 p = T(v.selected_label->pos.x, v.selected_label->pos.y);
        cross(p.x, p.y, color(v.path_color));
    }

    // The labels.
    game::MapLabel* marked = edit ? v.marked_label : nullptr;
    for (auto& l : v.labels) {
        if (!labels_visible || !v.label_shown(l, feet)) continue;
        glm::vec2 p = T(l.pos.x, l.pos.y);
        bool lit = &l == s.hover_label || &l == marked;
        ImU32 col = lit ? color(kHighlight) : faded(color(l.color), v.z_fade(l.pos.z, feet));
        line(p.x - 1, p.y, p.x + 2, p.y, col);
        line(p.x, p.y - 1, p.x, p.y + 2, col);
        const MapFont f = map_font(l.size - 1, k);
        float offx = static_cast<float>(l.offset_x), offy = static_cast<float>(l.offset_y);
        if (v.labels_active) {
            float ex, ey;
            if (std::abs(l.offset_x) < 5) {
                ex = p.x + 4;
                ey = p.y + offy + std::trunc(f.height / 2);
            } else if (l.width < std::abs(l.offset_x)) {
                ex = p.x - 4;
                ey = p.y + offy + std::trunc(f.height / 2);
            } else {
                ex = p.x;
                ey = l.offset_y < 1 ? p.y - 5 : p.y + 5;
            }
            line(p.x, p.y, ex, ey, col);
        }
        if (!(v.labels_active || lit) || l.text.empty()) continue;
        float tx = p.x + offx, ty = p.y + offy;
        if (lit && ((l.offset_x == 0 && l.offset_y == 0) || !v.labels_active)) {
            tx = p.x - std::trunc(text_width(f, l.text) / 2);
            ty = p.y - f.height - 2;
        }
        const float fs = f.height * k;
        ImVec2 at = S(tx, ty);
        dl->AddText(f.font, fs, ImVec2(std::trunc(at.x), std::trunc(at.y)), col, l.text.c_str(), nullptr, 300.0f * k);
    }

    // /mapfilter's own marks: MQ2Map's small plus and label, in the option's colour.
    for (const auto& mk : markers.filtered) draw_filtered_mark(mk, true);
    for (const auto& mk : markers.ground) draw_filtered_mark(mk, true);

    // A plugin's spawns: a small plus in the mark's colour, named as the labels are (the Labels button, or hovered).
    for (const auto& mk : marks) {
        if (!mark_shown(v, mk, feet)) continue;
        glm::vec2 p = T(mk.at.x, mk.at.y);
        bool lit = &mk == hover_mark;
        ImU32 col = lit ? color(kHighlight, 0xff) : faded(color(mk.mark.rgb, 0xff), v.z_fade(mk.at.z, feet));
        float gx = std::trunc(p.x), gy = std::trunc(p.y);
        line(gx - 2, gy, gx + 3, gy, col);
        line(gx, gy - 2, gx, gy + 3, col);
        if (!(v.labels_active || lit) || mk.mark.label.empty()) continue;
        MapFont f = map_font(1, k);
        const float fs = f.height * k;
        ImVec2 tp = S(gx + 4, gy - std::trunc(f.height / 2));
        dl->AddText(f.font, fs, ImVec2(std::trunc(tp.x), std::trunc(tp.y)), col, mk.mark.label.c_str(), nullptr,
                    300.0f * k);
    }

    if (v.current_zone && me) {
        // Group members: a thick X in the group colour, opaque and named when hovered.
        for (const auto& sp : members) {
            const glm::vec3& m = sp.at;
            glm::vec2 p = T(m.x, m.y);
            bool lit = &sp == hover_member;
            ImU32 col = color(v.group_color, lit ? 0xff : 0xbf);
            float gx = std::trunc(p.x), gy = std::trunc(p.y);
            const float d[4][4] = {{3, -3, -4, 4}, {-3, -3, 4, 4}, {4, -3, -3, 4}, {-2, -3, 5, 4}};
            for (const auto& o : d) line(gx + o[0], gy + o[1], gx + o[2], gy + o[3], col);
            if (lit) {
                MapFont f = map_font(1, k);
                std::string name = game::display_name(sp.name);
                float extent = text_width(f, sp.name);
                const float fs = f.height * k;
                dl->AddText(f.font, fs, S(gx - std::trunc(extent / 2), gy - f.height - 2), col, name.c_str(), nullptr, 500.0f * k);
            }
        }
        // The compass's points (the expedition switches, the adventure's way in): a green diamond, this client's
        // mark (the original's is not decoded).
        if (h.conn)
            for (const auto& at : h.conn->compass_points()) {
                glm::vec3 m = game::world_to_map(at);
                glm::vec2 p = T(m.x, m.y);
                float cx = std::trunc(p.x), cy = std::trunc(p.y);
                ImU32 dc = IM_COL32(64, 255, 64, 255);
                line(cx - 4, cy, cx, cy - 4, dc);
                line(cx, cy - 4, cx + 4, cy, dc);
                line(cx + 4, cy, cx, cy + 4, dc);
                line(cx, cy + 4, cx - 4, cy, dc);
            }
        // The player: an arrow along the heading (512 a turn, 0 up) with Sense Heading above 190, else a plus.
        glm::vec2 pp = T(me->x, me->y);
        float px = std::trunc(pp.x), py = std::trunc(pp.y);
        ImU32 col = color(v.my_color, 0xff);
        int sense = h.character ? h.character->sheet().skills[kSenseHeading] : 0;
        if (sense < 191) {
            line(px - 2, py, px + 3, py, col);
            line(px, py - 2, px, py + 3, col);
        } else {
            float hd = h.heading;
            auto sn = [](float u) { return game::cmath_sin(u); };
            auto cs = [](float u) { return game::cmath_cos(u); };
            float tx = px - 4 * sn(hd), ty = py - 4 * cs(hd);
            line(px + 6 * sn(hd + 48), py + 6 * cs(hd + 48), tx, ty, col);
            line(px + 6 * sn(hd + 464), py + 6 * cs(hd + 464), tx, ty, col);
            line(px + 8 * sn(hd), py + 8 * cs(hd), tx, ty, col);
        }
    }

    if (lasso) dl->AddRect(S(lx0, ly0), S(lx1, ly1), IM_COL32(255, 255, 255, 255), 0.0f, std::max(1.0f, k), 0);

    // "Range = n" in black at the bottom right.
    std::string range = s.str(h, kEqStrRange, {std::to_string(v.range)});
    if (!range.empty()) {
        MapFont f = map_font(1, k);
        float extent = std::trunc(text_width(f, range));
        const float fs = f.height * k;
        dl->AddText(f.font, fs, S(std::trunc(cw) - extent, std::trunc(ch) - std::round(f.height)), IM_COL32(0, 0, 0, 255),
                    range.c_str());
    }
    dl->PopClipRect();
    return 0;
}

// ---------------------------------------------------------------- the minimap and the zone map (client extensions)
// The original has neither: its only map is MapViewWnd above. These draw the same map (its lines, layers and height
// filter, the group, the /find path, the compass points and the player) in the modern UIs' own views: a circle
// around the player, and a large view fitted to the zone.

// Where and how one of them draws: map coordinates to the screen (P, relative to the centre), and the clip (a
// circle of radius `circle` around the centre, else the rectangle pushed on the draw list).
struct ZoneView {
    ImVec2 c;            // the screen centre
    float circle = 0.0f; // > 0: clip to this circle
    float width = 1.0f;  // line width
    float turn = 0.0f;   // the view's rotation, in heading units (the heading up)
    bool labels = false;
    bool hovered = false;
    bool select_label = false;
    bool select_center = false;
    std::function<glm::vec2(float x, float y)> P;
    // > 0: the map points that can show lie within this many map units of `reach_from` (the minimap's circle), so a
    // line wholly outside the square round it is passed over without projecting it.
    float reach = 0.0f;
    glm::vec2 reach_from{0.0f};
    // The QoL tab's map clicks: which MapState::pick_views entry this view fills (-1 none), and P's mapping.
    int pick_view = -1;
    app::MapScreenMapping mapping;
};

// The map files' colours are chosen for the map window's light background; on a dark view the dark ones are
// lightened toward white, keeping their hue.
ImU32 ink(std::uint32_t argb, int alpha = 230) {
    float rr = static_cast<float>((argb >> 16) & 0xff), gg = static_cast<float>((argb >> 8) & 0xff),
          bb = static_cast<float>(argb & 0xff);
    float lum = (0.299f * rr + 0.587f * gg + 0.114f * bb) / 255.0f;
    if (lum >= 0.45f) return color(argb, alpha);
    float t = 0.75f - lum; // the darker, the more
    auto mix = [&](float c) { return static_cast<int>(c + (225.0f - c) * t); };
    return IM_COL32(mix(rr), mix(gg), mix(bb), alpha);
}

void draw_zone_view(MapState& s, UiHost& h, const ZoneView& zv) {
    auto me = s.player_map(h);
    if (!me) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = zv.circle, w = zv.width;
    auto at = [&](glm::vec2 p) { return ImVec2(zv.c.x + p.x, zv.c.y + p.y); };
    auto inside = [&](glm::vec2 p) { return r <= 0.0f || glm::dot(p, p) <= r * r; };
    MapState::PickView* pick = zv.pick_view >= 0 ? &s.pick_views[static_cast<std::size_t>(zv.pick_view)] : nullptr;
    if (pick) {
        pick->npcs.clear();
        pick->mapping = zv.mapping;
        pick->frame = ImGui::GetFrameCount();
        pick->own_zone = s.view.current_zone;
    }
    // A segment's part inside the circle (|a + t (b - a)| <= r, t in 0..1); the rectangle clips by itself.
    auto seg = [&](glm::vec2 a, glm::vec2 b, ImU32 col, float width) {
        glm::vec2 d = b - a;
        float t0 = 0.0f, t1 = 1.0f;
        if (r > 0.0f) {
            float qa = glm::dot(d, d), qb = 2.0f * glm::dot(a, d), qc = glm::dot(a, a) - r * r;
            if (qa > 0.0f) {
                float disc = qb * qb - 4.0f * qa * qc;
                if (disc <= 0.0f) return;
                float sq = std::sqrt(disc);
                t0 = std::max(0.0f, (-qb - sq) / (2.0f * qa));
                t1 = std::min(1.0f, (-qb + sq) / (2.0f * qa));
                if (t0 >= t1) return;
            } else if (qc > 0.0f) {
                return;
            }
        }
        dl->AddLine(at(a + d * t0), at(a + d * t1), col, width);
    };
    // Its parts' time in the frame's sections (the hitch log), inside the window's own.
    core::frame_sections::Lap lap("map marker collection");
    auto& v = s.view;
    // Another zone's map (an atlas zone link, hs.ShowZoneMap) is drawn without the player, the find path and the
    // height fade, which belong to the player's zone.
    auto feet = v.current_zone ? s.feet_z(h) : std::nullopt;
    const bool vanilla = h.map_filters && h.map_filters->vanilla_mode();
    const bool normal_labels = !h.map_filters || h.map_filters->enabled(mq::MapFilter::NormalLabels);
    const glm::vec2 here = zv.P(me->x, me->y);
    // The minimap's square: in a busy zone's thousands of lines, most are outside it.
    const float reach = zv.reach > 0.0f ? zv.reach + 1.0f : 0.0f;
    const MapLineBounds bounds{zv.reach_from - reach, zv.reach_from + reach};
    auto out_of_reach = [&](const glm::vec3& a, const glm::vec3& b) {
        return reach > 0.0f && bounds.excludes(a, b);
    };
    static const MapMarkers no_markers;
    const MapMarkers& markers = !vanilla && v.current_zone
        ? map_markers(h, s, r > 0.0f ? kMinimapView : kZoneMapView, zv.reach, zv.reach_from)
        : no_markers;
    lap.mark("map marker collection", "map view lines");
    const auto draw_line = [&](const game::MapLine& l) {
        if (!out_of_reach(l.start, l.end) && v.line_shown(l, feet))
            seg(zv.P(l.start.x, l.start.y), zv.P(l.end.x, l.end.y), faded(ink(l.color), v.z_fade(l.start.z, l.end.z, feet)), w);
    };
    if (reach > 0.0f) {
        for (const auto* line : s.lines_near(bounds, reach * 0.25f)) draw_line(*line);
    } else {
        for (const auto& line : v.lines) draw_line(line);
    }
    lap.mark("map view lines", "map filter geometry");
    const ImVec2 mouse = ImGui::GetMousePos();
    const ImVec2 clip_min = dl->GetClipRectMin(), clip_max = dl->GetClipRectMax();
    const auto in_clip = [&](ImVec2 p) {
        return p.x >= clip_min.x && p.x < clip_max.x && p.y >= clip_min.y && p.y < clip_max.y;
    };
    const bool edit_labels = zv.pick_view == 0 && v.current_zone && s.edit_mode();
    const bool center = edit_labels && !vanilla && zv.select_center && in_clip(zv.c);
    const ImVec2 pick_at = center ? zv.c : mouse;
    const bool select_label = center || (edit_labels && zv.select_label && in_clip(mouse));
    if (select_label) v.marked_label = nullptr;
    if (vanilla) return;
    draw_breadcrumbs(s, *me, dl, [&](float x, float y) { return at(zv.P(x, y)); }, r);
    // Gamepad selects a saved label with labels on, a line with them off.
    // Only search on a press. Keep successive line marks for Join Lines.
    if (center) {
        if (zv.labels) {
            v.mark_line(nullptr);
        } else {
            game::MapLine* nearest = nullptr;
            float best = std::max(6.0f, 3.0f * w);
            for (auto& line : v.lines) {
                if (line.layer != v.active_layer || !v.line_shown(line, feet)) continue;
                const auto a = zv.P(line.start.x, line.start.y), b = zv.P(line.end.x, line.end.y);
                const float distance = segment_distance(0, 0, a.x, a.y, b.x, b.y);
                if (distance < best) {
                    best = distance;
                    nearest = &line;
                }
            }
            v.mark_line(nearest);
        }
    }
    if (edit_labels) {
        for (const auto* line : v.marked_lines)
            if (v.line_shown(*line, feet))
                seg(zv.P(line->start.x, line->start.y), zv.P(line->end.x, line->end.y), color(kHighlight), w + 1.0f);
    }
    if (v.line_active) seg(zv.P(v.current_point.x, v.current_point.y), here, ink(v.current_color), w);
    if (v.layer_shown(markers.layer)) {
        for (const auto& overlay : markers.lines) {
            if (out_of_reach(overlay.start, overlay.end)) continue;
            if (r > 0.0f && overlay.mark_at && !inside(zv.P(overlay.mark_at->x, overlay.mark_at->y))) continue;
            if (!v.z_shown(overlay.start.z, overlay.end.z, feet)) continue;
            seg(zv.P(overlay.start.x, overlay.start.y), zv.P(overlay.end.x, overlay.end.y),
                faded(color(overlay.rgb, 255), v.z_fade(overlay.start.z, overlay.end.z, feet)), w);
        }
        for (const auto& circle : markers.circles) {
            const glm::vec3 lo = circle.center - glm::vec3(circle.radius, circle.radius, 0.0f);
            const glm::vec3 hi = circle.center + glm::vec3(circle.radius, circle.radius, 0.0f);
            if (out_of_reach(lo, hi)) continue;
            if (!v.z_shown(circle.center.z, circle.center.z, feet)) continue;
            const ImU32 col = faded(color(circle.rgb, 255), v.z_fade(circle.center.z, feet));
            for (int i = 0; i < kMapCircleSegments; ++i) {
                const float a = static_cast<float>(i) * kMapCircleStep * kMapDegreesToRadians;
                const float b = static_cast<float>(i + 1) * kMapCircleStep * kMapDegreesToRadians;
                seg(zv.P(circle.center.x + std::cos(a) * circle.radius, circle.center.y + std::sin(a) * circle.radius),
                    zv.P(circle.center.x + std::cos(b) * circle.radius, circle.center.y + std::sin(b) * circle.radius), col, w);
            }
        }
    }
    lap.mark("map filter geometry", "map view labels, path, compass");
    const float label_hit_radius = std::max(5.0f, 2.5f * w);
    std::optional<ImVec2> selected_at;
    if (zv.labels && normal_labels) {
        ImFont* f = ImGui::GetFont();
        const float fs = ui::floor_text_px(ImGui::GetFontSize(), ui::text_floor_px());
        float best_distance = FLT_MAX;
        for (auto& l : v.labels) {
            if (!v.label_shown(l, feet) || l.text.empty()) continue;
            glm::vec2 p = zv.P(l.pos.x, l.pos.y);
            ImVec2 q = at(p);
            std::string text = l.text;
            for (char& ch : text)
                if (ch == '_') ch = ' '; // the map files' spaces
            const float fade = v.z_fade(l.pos.z, feet);
            dl->AddCircleFilled(q, 2.0f * w, faded(ink(l.color), fade));
            ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0.0f, text.c_str());
            ImVec2 tp(q.x - ts.x / 2, q.y - ts.y - 2.0f * w);
            dl->AddText(f, fs, ImVec2(tp.x + 1, tp.y + 1), faded(IM_COL32(0, 0, 0, 200), fade), text.c_str());
            dl->AddText(f, fs, tp, faded(ink(l.color, 255), fade), text.c_str());
            if (select_label && (!center || l.layer == v.active_layer)) {
                // Test both the drawn text and its dot. The closest anchor wins when labels overlap.
                const glm::vec2 delta(q.x - pick_at.x, q.y - pick_at.y);
                const float distance = glm::dot(delta, delta);
                const bool hit_text = pick_at.x >= tp.x && pick_at.x < tp.x + ts.x &&
                                      pick_at.y >= tp.y && pick_at.y < tp.y + ts.y;
                if (distance < best_distance && (hit_text || distance <= label_hit_radius * label_hit_radius)) {
                    best_distance = distance;
                    v.marked_label = &l;
                    selected_at = q;
                }
            } else if (edit_labels && v.marked_label == &l) {
                selected_at = q;
            }
        }
    }
    if (v.current_zone && h.conn && !h.conn->find_path().empty()) {
        // The find path from the player to the destination (its points run the other way).
        const auto& pts = h.conn->find_path();
        glm::vec2 prev = here;
        for (std::size_t i = pts.size(); i-- > 0;) {
            glm::vec3 m = game::world_to_map(pts[i]);
            glm::vec2 p = zv.P(m.x, m.y);
            seg(prev, p, IM_COL32(255, 255, 64, 255), w * 2.0f);
            prev = p;
        }
    }
    if (v.current_zone && h.guide_line && h.guide_line->size() >= 2) {
        // The Find window's guide path (app/guide_path.h), the player first, gold.
        const auto& pts = *h.guide_line;
        glm::vec2 prev = here;
        for (std::size_t i = 1; i < pts.size(); ++i) {
            glm::vec3 m = game::world_to_map(pts[i]);
            glm::vec2 p = zv.P(m.x, m.y);
            seg(prev, p, IM_COL32(255, 204, 90, 255), w * 2.0f);
            prev = p;
        }
    }
    if (v.current_zone && h.conn)
        for (const auto& pt : h.conn->compass_points()) {
            glm::vec3 m = game::world_to_map(pt);
            glm::vec2 p = zv.P(m.x, m.y);
            if (!inside(p)) continue;
            float d = 5.0f * w;
            ImVec2 c = at(p);
            dl->AddQuadFilled(ImVec2(c.x, c.y - d), ImVec2(c.x + d, c.y), ImVec2(c.x, c.y + d), ImVec2(c.x - d, c.y),
                              IM_COL32(64, 255, 64, 255));
        }
    lap.mark("map view labels, path, compass", "map view filter marks");
    auto draw_filtered_mark = [&](const auto& mk) {
        if (!mark_shown(v, mk, feet)) return;
        const glm::vec2 p = zv.P(mk.at.x, mk.at.y);
        if (!inside(p)) return;
        const ImVec2 q = at(p);
        // A living NPC's mark (one the server's NPC map policy let through, or the target's) can be clicked.
        if constexpr (requires { mk.npc_allowed; })
            // Not one that is gone since the map last looked.
            if (pick && (mk.npc_allowed || (mk.target && mk.marker_filter == mq::MapFilter::Npc)) &&
                h.conn && h.conn->matches(mk.actor))
                pick->npcs.push_back({mk.actor.id, q.x, q.y});
        const float fade = v.z_fade(mk.at.z, feet);
        const ImU32 col = faded(color(mk.mark.rgb, 255), fade);
        dl->AddLine(ImVec2(q.x - 2.0f * w, q.y), ImVec2(q.x + 3.0f * w, q.y), col, w);
        dl->AddLine(ImVec2(q.x, q.y - 2.0f * w), ImVec2(q.x, q.y + 3.0f * w), col, w);
        if (!zv.labels || mk.mark.label.empty()) return;
        ImFont* f = ImGui::GetFont();
        const float fs = ui::floor_text_px(ImGui::GetFontSize(), ui::text_floor_px());
        ImVec2 tp(q.x + 4.0f * w, q.y - fs / 2);
        dl->AddText(f, fs, ImVec2(tp.x + 1, tp.y + 1), faded(IM_COL32(0, 0, 0, 200), fade), mk.mark.label.c_str());
        dl->AddText(f, fs, tp, col, mk.mark.label.c_str());
    };
    for (const auto& mk : markers.filtered) draw_filtered_mark(mk);
    for (const auto& mk : markers.ground) draw_filtered_mark(mk);
    lap.mark("map view filter marks", "map view spawn marks");

    // Not while a button is held: the canvas pans or drags then, and the tooltip would follow the pointer.
    const bool hover_markers = zv.hovered && !zv.labels && in_clip(mouse) && !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
                               !ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    const float hit_radius = std::max(5.0f, 2.5f * w);
    float best_distance = hit_radius * hit_radius;
    const SpawnMark* hovered_mark = nullptr;
    if (v.current_zone)
        for (const auto& mk : markers.custom) {
            if (!mark_shown(v, mk, feet)) continue;
            glm::vec2 p = zv.P(mk.at.x, mk.at.y);
            if (!inside(p)) continue;
            ImVec2 q = at(p);
            const float fade = v.z_fade(mk.at.z, feet);
            dl->AddCircleFilled(q, 2.5f * w, faded(color(mk.mark.rgb, 0xff), fade));
            dl->AddCircle(q, 2.5f * w, faded(IM_COL32(0, 0, 0, 160), fade), 0, w * 0.5f);
            if (mk.mark.label.empty()) continue;
            if (!zv.labels) {
                if (hover_markers && mk.mark.hover_label && in_clip(q)) {
                    const glm::vec2 delta(q.x - mouse.x, q.y - mouse.y);
                    const float distance = glm::dot(delta, delta);
                    if (distance < best_distance ||
                        (hovered_mark && distance == best_distance && mk.actor.id < hovered_mark->actor.id)) {
                        best_distance = distance;
                        hovered_mark = &mk;
                    }
                }
                continue;
            }
            ImFont* f = ImGui::GetFont();
            const float fs = ui::floor_text_px(ImGui::GetFontSize(), ui::text_floor_px());
            ImVec2 tp(q.x + 4.0f * w, q.y - fs / 2);
            dl->AddText(f, fs, ImVec2(tp.x + 1, tp.y + 1), faded(IM_COL32(0, 0, 0, 200), fade), mk.mark.label.c_str());
            dl->AddText(f, fs, tp, faded(color(mk.mark.rgb, 255), fade), mk.mark.label.c_str());
        }
    if (hovered_mark) ImGui::SetTooltip("%s", hovered_mark->mark.label.c_str());
    lap.mark("map view spawn marks");
    if (v.current_zone && v.show_group)
        for (const auto& sp : markers.group) {
            const glm::vec3& m = sp.at;
            glm::vec2 p = zv.P(m.x, m.y);
            if (!inside(p)) continue;
            dl->AddCircleFilled(at(p), 4.0f * w, color(v.group_color, 0xff));
            dl->AddCircle(at(p), 4.0f * w, IM_COL32(0, 0, 0, 200), 0, w);
        }
    // The player: an arrow along the heading, as the map window's with Sense Heading above 190, else a dot.
    if (!v.current_zone) return;
    const ImVec2 pc = at(here);
    const float ph = h.heading - zv.turn;
    auto dir = [&](float u, float len) {
        return ImVec2(pc.x - len * game::cmath_sin(u), pc.y - len * game::cmath_cos(u));
    };
    int sense = h.character ? h.character->sheet().skills[kSenseHeading] : 0;
    if (sense < 191) {
        dl->AddCircleFilled(pc, 3.5f * w, IM_COL32(255, 255, 255, 255));
        dl->AddCircle(pc, 3.5f * w, IM_COL32(0, 0, 0, 220), 0, w);
    } else {
        ImVec2 tip = dir(ph, 9.0f * w), left = dir(ph + 208, 7.0f * w), right = dir(ph + 304, 7.0f * w);
        ImVec2 back = dir(ph + 256, 3.0f * w);
        dl->AddTriangleFilled(tip, left, back, IM_COL32(255, 255, 255, 255));
        dl->AddTriangleFilled(tip, back, right, IM_COL32(255, 255, 255, 255));
        dl->AddPolyline(std::array<ImVec2, 4>{tip, left, back, right}.data(), 4, IM_COL32(0, 0, 0, 220),
                        w, ImDrawFlags_Closed);
    }
    if (selected_at) dl->AddCircle(*selected_at, label_hit_radius, color(kHighlight), 0, 2.0f);
}

// hs.DrawMinimap(cx, cy, radius, range [, rotate])   -- the map in a circle centred on the player, `range` world
// units from the centre to the edge, north up or, with rotate, the player's heading up; without the labels.
// Returns the screen direction of north (dx, dy) for the ring's N and, in the world, the player's map position and the
// screen pixels per map unit (for a pack's own marks: a point's offset from the player times that, turned so north is
// (dx, dy)).
int DrawMinimap(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    float a[4];
    if (!coords_arg(L, 1, 4, a)) return 0; // (not finite, or past any screen or map)
    const float cx = a[0], cy = a[1], r = a[2];
    const float range = std::max(1.0f, a[3]);
    const bool rotate = lua_toboolean(L, 5) != 0;
    const bool vanilla = h.map_filters && h.map_filters->vanilla_mode();
    // Map coordinates are screen-aligned (x right, y down, world_to_map); the heading turns counter-clockwise from
    // north, so turning the map by it puts the facing up.
    const float hd = rotate ? h.heading : 0.0f;
    const float sn = game::cmath_sin(hd), cs = game::cmath_cos(hd);
    lua_pushnumber(L, sn);
    lua_pushnumber(L, -cs);
    auto me = s.player_map(h);
    if (!h.in_game || !me || r <= 0.0f) return 2;
    const float k = r / range;
    ZoneView zv;
    zv.c = ImVec2(cx, cy);
    zv.circle = r;
    zv.width = std::max(1.5f, r / 90.0f);
    zv.turn = hd;
    zv.P = [&](float x, float y) {
        float dx = (x - me->x) * k, dy = (y - me->y) * k;
        return glm::vec2(dx * cs - dy * sn, dx * sn + dy * cs);
    };
    zv.reach = range; // the circle's radius r is `range` map units, however the map turns
    zv.reach_from = glm::vec2(me->x, me->y);
    zv.pick_view = kMinimapView;
    zv.mapping = {glm::vec2(cx, cy), glm::vec2(me->x, me->y), k, sn, cs};
    // The native map draws with packed colours. Apply the window's opacity to just those vertices,
    // preserving Auto Z and breadcrumb fades. Lua overlays already use the style alpha.
    auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
    const int first = vertices.Size;
    draw_zone_view(s, h, zv);
    const float opacity = std::clamp(ImGui::GetStyle().Alpha, 0.0f, 1.0f);
    if (opacity < 1.0f) {
        for (int i = first; i < vertices.Size; ++i) vertices[i].col = faded(vertices[i].col, opacity);
    }
    MapOverlayView overlay;
    overlay.minimap = true;
    overlay.x0 = cx - r; overlay.y0 = cy - r; overlay.x1 = cx + r; overlay.y1 = cy + r;
    overlay.cx = cx; overlay.cy = cy; overlay.radius = r;
    overlay.scale = k;
    overlay.turn = hd;
    overlay.center_x = me->x; overlay.center_y = me->y;
    // The minimap is centred on the player, but another zone's map (chosen in the atlas) draws no player marker;
    // the overlay is told the same, so it does not put one back.
    overlay.have_player = s.view.current_zone;
    if (overlay.have_player) { overlay.player_x = me->x; overlay.player_y = me->y; }
    overlay.zone = s.zone;
    overlay.current_zone = s.view.current_zone;
    if (!vanilla) dispatch_map_overlays(L, overlay);
    lua_pushnumber(L, me->x);
    lua_pushnumber(L, me->y);
    lua_pushnumber(L, k);
    return 5;
}

// scale, cx, cy = hs.DrawZoneMap(x0, y0, x1, y1, zoom [, cx, cy [, labels [, hovered [, selectLabel [, selectCentre]]]]])   -- the map in that
// rectangle, north up: zoom 1 fits the whole zone (its lines' extent), more zooms in around (cx, cy), a point in map
// units (default: the zone's middle). Hailstone: `hovered` (the pointer is on the canvas) shows, with labels off, the
// label of a plugin mark that asks for it. Returns the screen pixels per map unit and the zone's middle (for panning
// and centring), and with the player: its map position. With selectLabel true on a hovered left-button release in the
// current zone while the map toolbar is open, select the saved label under the pointer, or clear the selection if none is hit.
// selectCentre picks on the active layer at the centre instead, a label with labels on or a line with labels off.
int DrawZoneMap(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    float a[5];
    if (!coords_arg(L, 1, 5, a)) return 0; // (not finite, or past any screen)
    const float x0 = a[0], y0 = a[1], x1 = a[2], y1 = a[3];
    const float zoom = std::max(0.1f, a[4]);
    const auto& v = s.view;
    const bool vanilla = h.map_filters && h.map_filters->vanilla_mode();
    if (!h.in_game || x1 <= x0 || y1 <= y0) return 0;
    auto feet = s.feet_z(h);
    glm::vec2 lo(FLT_MAX), hi(-FLT_MAX);
    // Keep the same centre and scale as the player changes floors with Auto Z.
    for (const auto& l : v.lines) {
        if (!v.layer_shown(l.layer) || !v.passes_height_filter(l.start.z, l.end.z, feet)) continue;
        lo = glm::min(lo, glm::min(glm::vec2(l.start), glm::vec2(l.end)));
        hi = glm::max(hi, glm::max(glm::vec2(l.start), glm::vec2(l.end)));
    }
    auto me = s.player_map(h);
    if (lo.x > hi.x) { // no lines: a 1000-unit square around the player
        glm::vec2 m = me ? glm::vec2(*me) : glm::vec2(0.0f);
        lo = m - 500.0f;
        hi = m + 500.0f;
    }
    const glm::vec2 mid = (lo + hi) * 0.5f, size = glm::max(hi - lo, glm::vec2(1.0f));
    const float k = std::min((x1 - x0) / size.x, (y1 - y0) / size.y) * 0.94f * zoom;
    const std::optional<float> ocx = opt_coord_arg(L, 6, mid.x), ocy = opt_coord_arg(L, 7, mid.y);
    const float cx = ocx.value_or(mid.x), cy = ocy.value_or(mid.y); // (a centre past any map: the zone's middle)
    const bool labels = lua_isnoneornil(L, 8) || lua_toboolean(L, 8);
    const bool hovered = lua_toboolean(L, 9) != 0;
    // Read the optional arguments before pushing any results into their slots.
    const bool select_label = lua_toboolean(L, 10) != 0;
    const bool select_center = lua_toboolean(L, 11) != 0;
    lua_pushnumber(L, k);
    lua_pushnumber(L, mid.x);
    lua_pushnumber(L, mid.y);
    int out = 3;
    if (me && s.view.current_zone) { // (another zone's map: no player)
        lua_pushnumber(L, me->x);
        lua_pushnumber(L, me->y);
        out = 5;
    }
    if (!me) return out;
    ZoneView zv;
    zv.c = ImVec2((x0 + x1) / 2, (y0 + y1) / 2);
    zv.width = std::max(1.5f, (y1 - y0) / 400.0f);
    zv.labels = labels;
    zv.hovered = hovered;
    zv.select_label = hovered && select_label && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    zv.select_center = select_center;
    zv.P = [&](float x, float y) { return glm::vec2((x - cx) * k, (y - cy) * k); };
    zv.pick_view = kZoneMapView;
    zv.mapping = {glm::vec2(zv.c.x, zv.c.y), glm::vec2(cx, cy), k, 0.0f, 1.0f};
    ImGui::GetWindowDrawList()->PushClipRect(ImVec2(x0, y0), ImVec2(x1, y1), true);
    draw_zone_view(s, h, zv);
    MapOverlayView overlay;
    overlay.minimap = false;
    overlay.x0 = x0; overlay.y0 = y0; overlay.x1 = x1; overlay.y1 = y1;
    overlay.cx = (x0 + x1) / 2; overlay.cy = (y0 + y1) / 2; overlay.radius = 0.0f;
    overlay.scale = k;
    overlay.turn = 0.0f;
    overlay.center_x = cx; overlay.center_y = cy;
    overlay.have_player = s.view.current_zone;
    if (overlay.have_player) { overlay.player_x = me->x; overlay.player_y = me->y; }
    overlay.zone = s.zone;
    overlay.current_zone = s.view.current_zone;
    if (!vanilla) dispatch_map_overlays(L, overlay);
    ImGui::GetWindowDrawList()->PopClipRect();
    return out;
}

// hs.DrawAtlas(x0, y0, x1, y1, scale)   -- the atlas page (AtlasWnd) in that rectangle of the map window, scrolled
// when it is larger: the background tiled, the pictures, the labels on their dark boxes, the links' tooltips. A page
// link opens its page (AtlasWnd's WndNotification: +0x220, read on the next frame); a zone link shows that zone's
// map on the map page (CMapViewWnd::WndNotification: the player's zone loads again, another zone is loaded).
int DrawAtlas(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    float area[4];
    const bool sound = rect_arg(L, 1, area);
    const float k = scale_arg(L, 5);
    const float x0 = area[0], y0 = area[1], x1 = area[2], y1 = area[3];
    if (!sound || x1 <= x0 || y1 <= y0 || !h.textures) return 0;
    if (!s.atlas_loaded) s.load_atlas(h, "Default.xml");
    const game::AtlasPage& page = s.atlas;
    const float pw = static_cast<float>(page.width()) * k, ph = static_cast<float>(page.height()) * k;
    ImGui::SetCursorScreenPos(ImVec2(x0, y0));
    if (!ImGui::BeginChild("##atlaspage", ImVec2(x1 - x0, y1 - y0), ImGuiChildFlags_None,
                           ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoBackground)) {
        ImGui::EndChild();
        return 0;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const ImVec2 view = ImGui::GetContentRegionAvail();
    auto tex = [&](const std::string& file) { return h.textures->game_file("Atlas/" + s.atlas_skin + "/" + file); };
    auto P = [&](float x, float y) { return ImVec2(o.x + x * k, o.y + y * k); };
    // The background, tiled over the page and the view.
    if (page.background && page.background_cx > 0 && page.background_cy > 0)
        if (const auto* t = tex(*page.background)) {
            float w = std::max(pw, view.x), hh = std::max(ph, view.y);
            float tw = static_cast<float>(page.background_cx) * k, th = static_cast<float>(page.background_cy) * k;
            for (float y = 0; y < hh; y += th)
                for (float x = 0; x < w; x += tw) dl->AddImage(reinterpret_cast<ImTextureID>(t->id), ImVec2(o.x + x, o.y + y),
                                                              ImVec2(o.x + x + tw, o.y + y + th));
        }
    // A picture: the file's top left (CX x CY of it) in its rectangle.
    auto picture = [&](const game::AtlasImage& im) {
        const auto* t = tex(im.file);
        if (!t || t->width <= 0 || t->height <= 0) return;
        float cw = static_cast<float>(im.rect.right - im.rect.left), chh = static_cast<float>(im.rect.bottom - im.rect.top);
        dl->AddImage(reinterpret_cast<ImTextureID>(t->id), P(static_cast<float>(im.rect.left), static_cast<float>(im.rect.top)),
                     P(static_cast<float>(im.rect.right), static_cast<float>(im.rect.bottom)), ImVec2(0, 0),
                     ImVec2(std::min(1.0f, cw / static_cast<float>(t->width)), std::min(1.0f, chh / static_cast<float>(t->height))));
    };
    for (const auto& im : page.images) picture(im);
    for (const auto& l : page.links)
        if (l.image) picture(*l.image);
    // The labels: the text's extent in its font on a 0x64000000 box, white.
    for (const auto& l : page.labels) {
        MapFont f = map_font(l.font, k);
        float tw = text_width(f, l.text), th = f.height;
        ImVec2 a = P(static_cast<float>(l.x), static_cast<float>(l.y));
        dl->AddRectFilled(a, ImVec2(a.x + tw * k, a.y + th * k), IM_COL32(0, 0, 0, 0x64));
        const float fs = f.height * k;
        dl->AddText(f.font, fs, a, IM_COL32(255, 255, 255, 255), l.text.c_str());
    }
    ImGui::Dummy(ImVec2(std::max(pw, 1.0f), std::max(ph, 1.0f)));
    // The links: the last one under the mouse takes it.
    if (ImGui::IsWindowHovered()) {
        ImVec2 m = ui_mouse_pos();
        for (auto it = page.links.rbegin(); it != page.links.rend(); ++it) {
            ImVec2 a = P(static_cast<float>(it->rect.left), static_cast<float>(it->rect.top));
            ImVec2 b = P(static_cast<float>(it->rect.right), static_cast<float>(it->rect.bottom));
            if (m.x < a.x || m.y < a.y || m.x >= b.x || m.y >= b.y) continue;
            if (!it->tooltip.empty()) ImGui::SetTooltip("%s", it->tooltip.c_str());
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                if (it->action == 1) {
                    s.atlas_pending = it->target;
                } else if (it->action == 2) {
                    std::uint32_t id = game::zone_id_by_short_name(it->target);
                    if (id != 0) {
                        if (lower(it->target) == lower(h.zone_short_name)) s.reload_current(h); // CDisplay_LoadWorldExtents(1)
                        else s.load_zone(h, game::zone_short_name(id), false);
                        s.tab = 0; // SetPage(pageMap)
                    }
                }
            }
            break;
        }
    }
    ImGui::EndChild();
    return 0;
}

// hs.FindMapLocation(x, y)   -- the find path to a point of the zone's map (map units), as the stock map's right
// click (PlayerPath_FindMapLocation, at the player's height); for the modern and gamepad maps.
int FindMapLocation(lua_State* L) {
    UiHost& h = *host_of(L);
    float p[2];
    if (!coords_arg(L, 1, 2, p)) return 0; // (not finite, or past any map: nothing to find)
    const float x = p[0], y = p[1];
    if (!h.in_game || !h.conn || !h.feet_valid) return 0;
    auto me = h.conn->world().player();
    float z = me ? me->position.z : h.feet[2];
    glm::vec3 w = game::map_to_world(glm::vec3(x, y, z));
    h.conn->find_map_location(w);
    return 0;
}

// active = hs.FindPathShown()   -- a find path is shown;  hs.EndFind()   -- it ends (PlayerPath_Stop)
// (and the Find window's guide path, app/guide_path.h, likewise)
int FindPathShown(lua_State* L) {
    UiHost& h = *host_of(L);
    lua_pushboolean(L, (h.conn && h.conn->player_path().active()) || h.guide_line);
    return 1;
}
// on = hs.MapVanilla()   -- vanilla maps (/mapfilter vanilla, or the server's [map] vanilla): the maps draw only their
// lines; a pack or add-on leaves out what it would draw over them itself (markers, Find marks, exits), keeping its
// text, frames and controls.
int MapVanilla(lua_State* L) {
    UiHost& h = *host_of(L);
    lua_pushboolean(L, h.map_filters && h.map_filters->vanilla_mode());
    return 1;
}
// hs.EndFind() ends the current Find path.
int EndFind(lua_State* L) {
    UiHost& h = *host_of(L);
    if (h.conn && h.conn->player_path().active()) h.conn->stop_find_path();
    if (h.guide_line && h.end_guide) h.end_guide();
    return 0;
}

// name, short_name [, entry] = hs.ZoneName([with_entry])   -- the zone the player is in ("" outside the world).
// With a true argument, the third result changes on each zone entry and is nil outside the world.
int ZoneName(lua_State* L) {
    UiHost& h = *host_of(L);
    const bool with_entry = lua_isboolean(L, 1) && lua_toboolean(L, 1);
    lua_pushstring(L, h.in_game ? h.zone_long_name.c_str() : "");
    lua_pushstring(L, h.in_game ? h.zone_short_name.c_str() : "");
    if (!with_entry) return 2;
    if (h.in_game) lua_pushinteger(L, h.zone_entry);
    else lua_pushnil(L);
    return 3;
}

// hour, minute = hs.GameTime()   -- the game clock, 0..23 and 0..59 (EQ hour h is h - 1 o'clock); nil before the
// server sent the time, and in Luclin's zones and the Plane of Time, where it cannot be told
int GameTime(lua_State* L) {
    UiHost& h = *host_of(L);
    if (h.conn && game::no_game_time_string(h.conn->zone_id()) != 0) return 0;
    if (h.game_hour < 1.0f) return 0;
    float t = h.game_hour - 1.0f;
    int hour = static_cast<int>(t), minute = static_cast<int>((t - static_cast<float>(hour)) * 60.0f);
    // The next game minute, three real seconds apart (game/sky_clock.h): a cached HUD draws the clock again then.
    const float minutes = t * 60.0f;
    const float left = 1.0f - (minutes - std::floor(minutes));
    ui::lua::paint::note_redraw_in(std::chrono::milliseconds(static_cast<std::int64_t>(left * 3000.0f) + 1));
    lua_pushinteger(L, hour % 24);
    lua_pushinteger(L, std::min(minute, 59));
    return 2;
}

namespace {

// hs.MapPolicy's last answer: an unchanged policy is the same table again (its fields are read-only), as the map
// windows ask for it several times a frame. The table itself is in the registry under kMapPolicyTable.
struct MapPolicyLast {
    bool valid = false;
    game::MapPolicy policy;
    std::uint64_t context = 0, source = 0;
};
const char kMapPolicyTable = 0;

bool field_is(lua_State* L, const char* field, bool expected) {
    lua_getfield(L, -1, field); // (the table has no metatable: map_policy_intact checked)
    const bool ok = lua_type(L, -1) == LUA_TBOOLEAN && (lua_toboolean(L, -1) != 0) == expected;
    lua_pop(L, 1);
    return ok;
}

bool field_is(lua_State* L, const char* field, std::string_view expected) {
    lua_getfield(L, -1, field);
    std::size_t n = 0;
    const char* text = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &n) : nullptr;
    const bool ok = text && std::string_view(text, n) == expected;
    lua_pop(L, 1);
    return ok;
}

bool field_is(lua_State* L, const char* field, std::uint64_t expected) {
    std::array<char, 20> encoded{};
    const auto end = std::to_chars(encoded.data(), encoded.data() + encoded.size(), expected).ptr;
    return field_is(L, field, std::string_view(encoded.data(), static_cast<std::size_t>(end - encoded.data())));
}

// Whether the kept table on top still holds exactly what hs.MapPolicy put in it: a caller holds the same table as
// every other window and plugin, and one that wrote to it (npc_find = true) would change what they all see. Reads
// only, so nothing is allocated (the numbers are encoded on the stack, and a string is compared, not pushed).
bool map_policy_intact(lua_State* L, const game::MapPolicy& policy, std::uint64_t context, std::uint64_t source) {
    if (lua_getmetatable(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    int fields = 0;
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        lua_pop(L, 1);
        ++fields;
    }
    return fields == 9 && field_is(L, "custom_spawns", (policy.flags & game::MapPolicyCustomSpawns) != 0) &&
           field_is(L, "stock_npcs", !(policy.flags & game::MapPolicyHideStockNpcs)) &&
           field_is(L, "npc_find", policy.npc_find_enabled()) &&
           field_is(L, "npc_find_server_only", policy.npc_find_server_only()) &&
           field_is(L, "actor_guides", policy.actor_guides_enabled()) &&
           field_is(L, "name", std::string_view(policy.name)) && field_is(L, "revision", policy.revision) &&
           field_is(L, "context", context) && field_is(L, "source", source);
}

} // namespace

// policy = hs.MapPolicy() -- {custom_spawns,stock_npcs,npc_find,npc_find_server_only,actor_guides,name,revision,context,source}.
// Opaque equality-only strings: revision tracks provider/content, source only provider ownership/lifetime, and
// context the connection/player. Names are display text. Missing providers retain stock availability/preferences.
// While all of it stays the same, each call returns the same table (a new one if a caller has changed it).
int MapPolicy(lua_State* L) {
    const auto& host = *host_of(L);
    struct Value { game::MapPolicy policy; std::uint64_t context = 0, source = 0; };
    plugin::LuaScratch<Value> box(L); // (one box for every call: plugin/lua_keep.h)
    auto& value = *box;
    const int holder = box.kept() ? 0 : lua_gettop(L);
    plugin::cxx_guard(L, [&] {
        const auto* connection = host.conn;
        const auto before = connection ? connection->interaction_context() : 0;
        value.policy = connection ? connection->server_ext().map_policy(*connection) : game::MapPolicy{};
        value.context = host.conn ? host.conn->interaction_context() : 0;
        if (host.conn != connection || value.context != before) value.policy = {};
        // A provider can change the host's connection during either query. A transitioned snapshot gets stock
        // fields and the new context/source; never label the old policy with the replacement connection's owner.
        for (int attempt = 0; attempt < 2; ++attempt) {
            connection = host.conn;
            const auto context = value.context;
            value.source = connection ? connection->server_ext().lifecycle_revision(*connection) : 0;
            value.context = host.conn ? host.conn->interaction_context() : 0;
            if (host.conn == connection && value.context == context) break;
            value.policy = {};
            value.source = 0;
        }
    });
    const auto& policy = value.policy;
    auto& last = plugin::lua_state_value<MapPolicyLast>(L);
    const bool same = last.valid && last.policy.flags == policy.flags && last.policy.name == policy.name &&
                      last.policy.revision == policy.revision && last.context == value.context &&
                      last.source == value.source;
    if (same) {
        if (lua_rawgetp(L, LUA_REGISTRYINDEX, &kMapPolicyTable) == LUA_TTABLE &&
            map_policy_intact(L, policy, value.context, value.source)) {
            if (holder) lua_remove(L, holder);
            box.release();
            return 1;
        }
        lua_pop(L, 1);
    }
    last.valid = false; // (until the new table is made and kept)
    lua_createtable(L, 0, 9);
    lua_pushboolean(L, (policy.flags & game::MapPolicyCustomSpawns) != 0); lua_setfield(L, -2, "custom_spawns");
    lua_pushboolean(L, !(policy.flags & game::MapPolicyHideStockNpcs)); lua_setfield(L, -2, "stock_npcs");
    lua_pushboolean(L, policy.npc_find_enabled()); lua_setfield(L, -2, "npc_find");
    lua_pushboolean(L, policy.npc_find_server_only()); lua_setfield(L, -2, "npc_find_server_only");
    lua_pushboolean(L, policy.actor_guides_enabled()); lua_setfield(L, -2, "actor_guides");
    lua_pushlstring(L, policy.name.data(), policy.name.size()); lua_setfield(L, -2, "name");
    auto opaque = [L](std::uint64_t number, const char* name) {
        std::array<char, 20> encoded{};
        const auto end = std::to_chars(encoded.data(), encoded.data() + encoded.size(), number).ptr;
        lua_pushlstring(L, encoded.data(), static_cast<std::size_t>(end - encoded.data())); lua_setfield(L, -2, name);
    };
    opaque(policy.revision, "revision");
    opaque(value.context, "context");
    opaque(value.source, "source");
    lua_pushvalue(L, -1);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kMapPolicyTable);
    plugin::cxx_guard(L, [&] {
        last.policy = policy;
        last.context = value.context;
        last.source = value.source;
    });
    last.valid = true;
    if (holder) lua_remove(L, holder);
    box.release();
    return 1;
}

// on, above, below = hs.MapAutoZ([on [, above [, below]]])   -- Auto Z (MapView::auto_z, not the original's): with
// arguments sets it and stores the map's settings; `above` and `below` are how far above and below the feet things
// stay whole (world units, 1..1000), and `above` alone sets both. Returns the setting either way.
int MapAutoZ(lua_State* L) {
    MapState& s = *state_of(L);
    if (!lua_isnoneornil(L, 1)) {
        auto range = [L](int i) {
            return static_cast<int>(std::clamp<lua_Integer>(luaL_checkinteger(L, i), 1, game::MapView::kAutoZMaxRange));
        };
        s.view.auto_z = lua_toboolean(L, 1) != 0;
        if (!lua_isnoneornil(L, 2)) {
            s.view.auto_z_above = range(2);
            s.view.auto_z_below = lua_isnoneornil(L, 3) ? s.view.auto_z_above : range(3);
        }
        s.store_ini();
    }
    lua_pushboolean(L, s.view.auto_z);
    lua_pushinteger(L, s.view.auto_z_above);
    lua_pushinteger(L, s.view.auto_z_below);
    return 3;
}

// hide = hs.MapAutoZHide([hide])   -- true hides anything Auto Z would fade. The choice is kept while Auto Z is off.
int MapAutoZHide(lua_State* L) {
    MapState& s = *state_of(L);
    if (!lua_isnoneornil(L, 1)) {
        s.view.auto_z_hide = lua_toboolean(L, 1) != 0;
        s.store_ini();
    }
    lua_pushboolean(L, s.view.auto_z_hide);
    return 1;
}

// on = hs.MapBreadcrumbTrail([on])   -- show the last 30 seconds of travel on both maps (default off).
int MapBreadcrumbTrail(lua_State* L) {
    MapState& s = *state_of(L);
    const bool enabled = lua_toboolean(L, 1) != 0;
    if (!lua_isnoneornil(L, 1) && enabled != s.trail.enabled) {
        s.trail.enabled = enabled;
        if (!enabled) s.trail.clear();
        ui::lua::paint::note(ui::lua::paint::kEffect, "MapBreadcrumbTrail changed");
        s.store_ini();
    }
    lua_pushboolean(L, s.trail.enabled);
    return 1;
}

bool drawn_now(const MapState& s) { return s.drawn; }

// hs.MapZoom(steps)   -- the mouse wheel over the map (HandleWheelMove: x1.5 a step up, x2/3 down, not below 1)
int MapZoom(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    double steps = luaL_checknumber(L, 1);
    if (steps == 0 || !h.in_game) return 0;
    if (s.find_locked(h)) {
        s.say(h, s.str(h, kEqStrManualZoom));
        return 0;
    }
    s.view.wheel(steps > 0 ? 1 : -1);
    return 0;
}

// hs.MapMouseDown()   -- the left button went down on the map: editing, a
// hovered label becomes the marked one and a hovered line is marked (a click on nothing clears the marks);
// otherwise dragging pans. Ctrl while editing starts a lasso.
int MapMouseDown(lua_State* L) {
    MapState& s = *state_of(L);
    if (!drawn_now(s) || s.find_locked(*host_of(L))) return 0;
    ImVec2 mouse = ui_mouse_pos();
    float mx = (mouse.x - s.ox) / s.k, my = (mouse.y - s.oy) / s.k;
    bool edit = s.edit_mode();
    // (the hover is still one of the view's: forget_hover; checked here as well, since a pointer kept past its erase
    // would be written through as the marked label)
    if (s.hover_label && std::none_of(s.view.labels.begin(), s.view.labels.end(),
                                      [&](const game::MapLabel& l) { return &l == s.hover_label; }))
        s.hover_label = nullptr;
    if (s.hover_line && std::none_of(s.view.lines.begin(), s.view.lines.end(),
                                     [&](const game::MapLine& l) { return &l == s.hover_line; }))
        s.hover_line = nullptr;
    if (!ui_keys().ctrl) {
        if (edit) {
            if (s.hover_label) {
                s.view.marked_label = s.hover_label;
                return 0;
            }
            s.view.marked_label = nullptr;
            if (s.hover_line) {
                s.view.mark_line(s.hover_line);
                return 0;
            }
            s.view.mark_line(nullptr);
        }
        s.anchor_x = static_cast<float>(s.view.pan_x) - mx;
        s.anchor_y = static_cast<float>(s.view.pan_y) - my;
        s.panning = true;
    } else if (!s.lasso && edit) {
        s.anchor_x = mx;
        s.anchor_y = my;
        s.lasso = true;
    }
    return 0;
}

// hs.MapMouseUp()   -- the left button came up: a pan ends; a lasso marks the shown lines inside it
int MapMouseUp(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    if (s.panning) {
        s.panning = false;
        return 0;
    }
    // HandleLButtonUpAfterHeld: a click while the find holds the map says so.
    if (drawn_now(s) && s.find_locked(h)) s.say(h, s.str(h, kEqStrManualZoom));
    if (!s.lasso) return 0;
    s.lasso = false;
    if (!drawn_now(s) || !s.edit_mode()) return 0;
    ImVec2 mouse = ui_mouse_pos();
    float mx = (mouse.x - s.ox) / s.k, my = (mouse.y - s.oy) / s.k;
    float lx0 = std::min(s.anchor_x, mx), lx1 = std::max(s.anchor_x, mx);
    float ly0 = std::min(s.anchor_y, my), ly1 = std::max(s.anchor_y, my);
    auto in = [&](float x, float y) {
        glm::vec2 p = s.view.transform(x, y, s.area_w, s.area_h);
        float ix = std::trunc(p.x), iy = std::trunc(p.y);
        return ix >= lx0 && ix < lx1 && iy >= ly0 && iy < ly1;
    };
    auto feet = s.feet_z(h);
    for (auto& l : s.view.lines)
        if (s.view.line_shown(l, feet) && in(l.start.x, l.start.y) && in(l.end.x, l.end.y)) s.view.mark_line(&l);
    return 0;
}

// hs.MapPanReset()   -- back to the map's centre
int MapPanReset(lua_State* L) {
    MapState& s = *state_of(L);
    s.view.pan_x = s.view.pan_y = 0;
    return 0;
}

// hs.MapRightClick(x, y)   -- the map's right click: on the player's zone,
// the point under the mouse (GetWorldCoordinates, at the player's height) is found (PlayerPath_FindMapLocation).
int MapRightClick(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    float p[2];
    if (!coords_arg(L, 1, 2, p)) return 0; // (not finite, or past any screen)
    const float x = p[0], y = p[1];
    if (!drawn_now(s) || !h.conn || !h.feet_valid || !s.view.current_zone) return 0;
    if (s.area_w < 1.0f || s.area_h < 1.0f) return 0;
    // The point in the original's pixels, the integer mouse as the original's.
    float px = std::trunc((x - s.ox) / s.k), py = std::trunc((y - s.oy) / s.k);
    glm::vec2 yx = s.view.world_coordinates(px, py, s.area_w, s.area_h); // the original's (Y, X) = world (x, y)
    auto me = h.conn->world().player();
    float z = me ? me->position.z : h.feet[2];
    h.conn->find_map_location(glm::vec3(yx.x, yx.y, z));
    return 0;
}

// ---- the QoL tab's map clicks (app/map_pick.h; docs/dev-ui.md "QoL tab")

// The view a click asks about, as last drawn: only this frame's or the one before (a pack calls after its draw), and
// only the player's own zone's map. Null otherwise.
const MapState::PickView* recent_pick_view(const MapState& s, bool minimap) {
    const auto& v = s.pick_views[minimap ? 1 : 0];
    const int now = ImGui::GetFrameCount();
    if (v.frame < 0 || now - v.frame > 1 || !v.own_zone) return nullptr;
    return &v;
}

// A click's reach, in screen pixels: the optional argument (the pack's scale applied), else 8; 1 to 64.
float pick_radius(lua_State* L, int index) {
    const lua_Number r = luaL_optnumber(L, index, 8.0);
    return std::isfinite(r) ? std::clamp(static_cast<float>(r), 1.0f, 64.0f) : 8.0f;
}

std::optional<std::uint32_t> npc_under(lua_State* L, const MapState::PickView& v) {
    const float x = static_cast<float>(luaL_checknumber(L, 1)), y = static_cast<float>(luaL_checknumber(L, 2));
    return app::pick_map_mark(v.npcs, x, y, pick_radius(L, 4));
}

bool qol_switch_on(const UiHost& h, std::string_view option) { return h.get_option && h.get_option(option) > 0; }

int push_result(lua_State* L, bool ok, std::string_view why) {
    lua_pushboolean(L, ok);
    lua_pushlstring(L, why.data(), why.size());
    return 2;
}

// id = hs.MapNpcAt(x, y, minimap [, radius])   -- the living NPC whose mark the zone map (minimap: the minimap) drew
// nearest that screen point this frame, within `radius` pixels (default 8); nil when none, or on another zone's map.
int MapNpcAt(lua_State* L) {
    const MapState::PickView* v = recent_pick_view(*state_of(L), lua_toboolean(L, 3) != 0);
    const auto id = v ? npc_under(L, *v) : std::nullopt;
    if (id) lua_pushinteger(L, *id);
    else lua_pushnil(L);
    return 1;
}

// ok, why = hs.MapClickTarget(x, y, minimap [, radius])   -- the QoL tab's click to target: targets the NPC whose mark
// is under the point (as hs.MapNpcAt finds it). False and why when the switch is off or the server's [qol] turns it
// off, the server's [commands] rules deny /target (their notice goes to chat), or no NPC's mark is there.
int MapClickTarget(lua_State* L) {
    UiHost& h = *host_of(L);
    const MapState::PickView* v = recent_pick_view(*state_of(L), lua_toboolean(L, 3) != 0);
    if (!h.in_game || !h.conn || !v) return push_result(L, false, "not on your zone's map");
    if (!qol_switch_on(h, "qol_map_click_target")) return push_result(L, false, "click to target is off");
    const auto id = npc_under(L, *v);
    if (!id) return push_result(L, false, "no NPC there");
    bool targeted = false;
    plugin::cxx_guard(L, [&] {
        if (!h.conn->allow_server_command("/target")) return;
        if (!h.box_target || !h.box_target(*id)) h.conn->set_target(*id); // (a shown box's: the box targets)
        targeted = true;
    });
    return push_result(L, targeted, targeted ? "" : "this server blocks /target");
}

// ok, why = hs.MapWalkTo(x, y, minimap [, radius])   -- the QoL tab's Shift + click: walks to the NPC whose mark is
// under the point (as the Find window's Walk there), else to that place of the map (the navigator, as /nav; the map
// has no height, so the walk starts at the player's: docs/unknowns.md). False and why when the switch is off or the
// server's [qol] turns it off, the server's [commands] rules deny /nav (their notice goes to chat), or the navigator
// cannot go there.
int MapWalkTo(lua_State* L) {
    UiHost& h = *host_of(L);
    const MapState::PickView* v = recent_pick_view(*state_of(L), lua_toboolean(L, 3) != 0);
    if (!h.in_game || !h.conn || !v || !h.feet_valid) return push_result(L, false, "not on your zone's map");
    if (!qol_switch_on(h, "qol_map_shift_nav")) return push_result(L, false, "Shift-click to walk is off");
    const auto id = npc_under(L, *v);
    const float x = static_cast<float>(luaL_checknumber(L, 1)), y = static_cast<float>(luaL_checknumber(L, 2));
    const auto at = id ? std::nullopt : app::screen_to_map(v->mapping, glm::vec2(x, y));
    if (!id && !at) return push_result(L, false, "not on the map");
    lua_settop(L, 4);
    auto& why = plugin::lua_keep<std::string>(L);
    plugin::cxx_guard(L, [&] {
        if (!h.conn->allow_server_command("/nav")) {
            why = "this server blocks /nav";
        } else if (id) {
            why = h.walk_to ? h.walk_to(*id) : "walking is not available";
        } else {
            auto me = h.conn->world().player();
            const float z = me ? me->position.z : h.feet[2];
            why = h.walk_to_point ? h.walk_to_point(game::map_to_world(glm::vec3(at->x, at->y, z)))
                                  : "walking is not available";
        }
    });
    return push_result(L, why.empty(), why);
}

} // namespace

std::vector<std::uint32_t> map_command(StockWindow& w, UiHost& h, std::string_view args) {
    // Cmd_map @0x4e5960: with the map window open. "color r g b" (15057, its length; each clamped to 0..255) sets
    // the current colour (0x6c8b50: 15058, or 15059 with a value missing); "addpoint" / "startline" / "endline"
    // (15043..15045, whole words) add a point, start a line or end it at the player (0x6cab70 / 0x6c7f90 /
    // 0x6caa70: 15050 / 15048 / 15049); "automap" (15053) ends or starts the automap (15052 / 15051); anything
    // else 15046 and 15047. The player is where the toolbar's buttons put points (the feet, map coordinates).
    auto* map = dynamic_cast<MapViewWindow*>(&w);
    if (!map || !map->shown(h) || !h.conn) return {};
    MapState& s = map->state();
    if (!s.can_edit()) return {};
    const auto& strings = h.conn->strings();
    auto str = [&](std::uint32_t id) { return strings.format(id, {}); };
    auto same = [](std::string_view a, std::string_view b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
               });
    };
    std::string color = str(15057);
    auto me = s.player_map(h);
    if (args.size() >= color.size() && same(args.substr(0, color.size()), color)) {
        std::string words[4];
        std::string_view rest = args;
        for (auto& word : words) word = game::next_cmd_arg(rest);
        if (words[1].empty() || words[2].empty() || words[3].empty()) return {15059};
        auto clamp = [](const std::string& t) { return static_cast<std::uint32_t>(std::clamp(std::atoi(t.c_str()), 0, 255)); };
        s.view.current_color = 0xff000000u | clamp(words[1]) << 16 | clamp(words[2]) << 8 | clamp(words[3]);
        return {15058};
    }
    if (same(args, str(15043))) {
        if (me) s.view.add_point(*me);
        return {15050};
    }
    if (same(args, str(15044))) {
        if (me) s.view.start_line(*me);
        return {15048};
    }
    if (same(args, str(15045))) {
        if (me) s.view.end_line(*me);
        return {15049};
    }
    if (same(args, str(15053))) {
        if (s.automap) {
            s.stop_automap(h);
            return {15052};
        }
        s.start_automap(h);
        return {15051};
    }
    return {15046, 15047};
}

void add_map_windows(std::vector<std::unique_ptr<StockWindow>>& out) {
    auto s = std::make_shared<MapState>();
    out.push_back(std::make_unique<MapViewWindow>(s));
    out.push_back(std::make_unique<MapToolbarWindow>(s));
    out.push_back(std::make_unique<EditLabelWindow>(s));
}

// ---------------------------------------------------------------- the modern map's atlas and zone finder
// Hailstone's, not the original's (docs/navigation.md "Zone atlas"): the atlas pages as data for the pack to draw,
// the zone links (game/zone_routes.h) and routes over them, and the current zone's exits.

void set_field(lua_State* L, const char* key, lua_Number v) {
    lua_pushnumber(L, v);
    lua_setfield(L, -2, key);
}
void set_field(lua_State* L, const char* key, int v) {
    lua_pushinteger(L, v);
    lua_setfield(L, -2, key);
}
void set_field(lua_State* L, const char* key, std::uint32_t v) {
    lua_pushinteger(L, static_cast<lua_Integer>(v));
    lua_setfield(L, -2, key);
}
void set_field(lua_State* L, const char* key, std::string_view v) {
    lua_pushlstring(L, v.data(), v.size());
    lua_setfield(L, -2, key);
}
void set_rect(lua_State* L, const game::AtlasRect& r) {
    set_field(L, "x0", r.left);
    set_field(L, "y0", r.top);
    set_field(L, "x1", r.right);
    set_field(L, "y1", r.bottom);
}
// A zone's name for the finder: the zone table's long name, else the short name.
std::string zone_title(std::uint32_t id) {
    std::string n = game::zone_long_name(id);
    return n.empty() ? game::zone_short_name(id) : n;
}
// A name made for a field, out of the caller's frame before the push (plugin/lua_keep.h).
void set_made(lua_State* L, const char* key, std::string&& v) {
    plugin::push_made(L, std::move(v));
    lua_setfield(L, -2, key);
}
void push_zone(lua_State* L, std::uint32_t id) {
    lua_createtable(L, 0, 4);
    set_field(L, "id", id);
    set_made(L, "zone", game::zone_short_name(id));
    set_made(L, "name", zone_title(id));
    set_field(L, "expansion", game::zone_expansion(id));
}

// index = hs.AtlasIndex()   -- the atlas (Atlas\<skin>\, read once): index.pages = {{file, title, parent}, ...} in
// the order found from Default.xml (parent "" for it), index.zones = {{zone, name, page, x0, y0, x1, y1, id,
// expansion, allowed}, ...}: every zone link, page by page (a zone may be on several pages; id 0 for a zone the zone
// table does not know); allowed: the server has it (MapState::zone_allowed; true for an unknown zone). Call it again
// when hs.ZoneLinks() changes.
int AtlasIndex(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    const game::AtlasIndex& index = s.index_atlas(h);
    lua_createtable(L, 0, 2);
    lua_createtable(L, static_cast<int>(index.pages.size()), 0);
    for (std::size_t i = 0; i < index.pages.size(); ++i) {
        const auto& p = index.pages[i];
        lua_createtable(L, 0, 3);
        set_field(L, "file", p.file);
        set_field(L, "title", p.title);
        set_field(L, "parent", p.parent);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "pages");
    lua_createtable(L, static_cast<int>(index.zones.size()), 0);
    for (std::size_t i = 0; i < index.zones.size(); ++i) {
        const auto& z = index.zones[i];
        const std::uint32_t id = game::zone_id_by_short_name(z.zone);
        lua_createtable(L, 0, 9);
        set_made(L, "zone", id ? game::zone_short_name(id) : std::string(z.zone));
        set_field(L, "name", z.name);
        set_field(L, "page", z.page);
        set_rect(L, z.rect);
        set_field(L, "id", id);
        set_field(L, "expansion", game::zone_expansion(id));
        lua_pushboolean(L, id == 0 || s.zone_allowed(h, id));
        lua_setfield(L, -2, "allowed");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "zones");
    return 1;
}

// page = hs.AtlasPageData(file)   -- an atlas page (game::parse_atlas_page, read once): {width, height, background,
// bgw, bgh, images = {{file, x0, y0, x1, y1}, ...}, labels = {{text, x, y}, ...}, links = {{action, target,
// tip, x0, y0, x1, y1}, ...}, errors}; a link's own picture is among the images. nil when it cannot be read.
int AtlasPageData(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    const char* file_arg = luaL_checkstring(L, 1);
    // Found or read in this scope: the page is the state's (MapState::atlas_pages), and nothing of this frame's is
    // alive across the pushes after it (plugin/lua_keep.h).
    const game::AtlasPage* found = nullptr;
    plugin::cxx_guard(L, [&] {
        const std::string file = file_arg;
        auto it = s.atlas_pages.find(lower(file));
        if (it == s.atlas_pages.end()) {
            auto text = s.read_atlas(h, file);
            if (!text) return;
            it = s.atlas_pages.emplace(lower(file), game::parse_atlas_page(*text)).first;
        }
        found = &it->second;
    });
    if (!found) {
        lua_pushnil(L);
        return 1;
    }
    const game::AtlasPage& page = *found;
    lua_createtable(L, 0, 9);
    set_field(L, "width", page.width());
    set_field(L, "height", page.height());
    if (page.background) {
        set_field(L, "background", *page.background);
        set_field(L, "bgw", page.background_cx);
        set_field(L, "bgh", page.background_cy);
    }
    lua_createtable(L, static_cast<int>(page.images.size()), 0);
    int n = 0;
    auto image = [&](const game::AtlasImage& im) {
        lua_createtable(L, 0, 5);
        set_field(L, "file", im.file);
        set_rect(L, im.rect);
        lua_rawseti(L, -2, ++n);
    };
    for (const auto& im : page.images) image(im);
    for (const auto& l : page.links)
        if (l.image) image(*l.image);
    lua_setfield(L, -2, "images");
    lua_createtable(L, static_cast<int>(page.labels.size()), 0);
    for (std::size_t i = 0; i < page.labels.size(); ++i) {
        lua_createtable(L, 0, 3);
        set_field(L, "text", page.labels[i].text);
        set_field(L, "x", page.labels[i].x);
        set_field(L, "y", page.labels[i].y);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "labels");
    lua_createtable(L, static_cast<int>(page.links.size()), 0);
    for (std::size_t i = 0; i < page.links.size(); ++i) {
        const auto& l = page.links[i];
        lua_createtable(L, 0, 7);
        set_field(L, "action", l.action);
        const std::uint32_t id = l.action == 2 ? game::zone_id_by_short_name(l.target) : 0;
        set_made(L, "target", id ? game::zone_short_name(id) : std::string(l.target));
        set_field(L, "tip", l.tooltip);
        set_rect(L, l.rect);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "links");
    set_field(L, "errors", page.errors);
    return 1;
}

// tex, w, h = hs.AtlasTexture(file)   -- a picture of the atlas directory (nil when it cannot be read)
int AtlasTexture(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    const char* file = luaL_checkstring(L, 1); // (checked first: the path below is a std::string)
    const auto* t = h.textures ? h.textures->game_file("Atlas/" + s.atlas_skin + "/" + file) : nullptr;
    if (!t) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlightuserdata(L, t->id);
    lua_pushinteger(L, t->width);
    lua_pushinteger(L, t->height);
    return 3;
}

// server, zones, limit, expansion = hs.ZoneLinks()   -- what is known of how the zones connect on this server: server
// is true when its list came (Hailstone's server script), zones how many zones a link starts or ends at; limit what
// decides which zones it has: "server" (its list of zones, with expansion its current one, -1 all), "account" (the
// account's expansion bits leave some out) or nil (every zone). Asks the server for
// its list the first time it can in a session (GameConnection::request_zone_links), so call it while the zone
// finder is shown.
int ZoneLinks(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    if (h.in_game && h.conn) h.conn->request_zone_links();
    lua_pushboolean(L, s.routes.has_server());
    lua_pushinteger(L, static_cast<lua_Integer>(s.routes_zones));
    if (!s.routes.server_zones().empty()) {
        lua_pushstring(L, "server");
        lua_pushinteger(L, s.routes.server_expansion());
        return 4;
    }
    std::uint32_t mask = 0;
    if (h.conn) {
        const auto& p = h.conn->profile();
        mask = p && p->expansions ? p->expansions : h.conn->world_expansions();
    }
    // Bits for every expansion RoF2 knows (Kunark .. Rain of Fear, 19): nothing is left out.
    if (mask != 0 && (mask & 0x7ffffu) != 0x7ffffu) lua_pushstring(L, "account");
    else lua_pushnil(L);
    return 3;
}

// route = hs.ZoneRoute(to [, from])   -- the fewest zone changes from `from` (the player's zone) to `to` (short
// names): {zone, ...} from the start to the destination, each {id, zone, name, expansion}, with route.assumed
// when it uses a zone line seen only from the far side. It passes only through zones the server has
// (MapState::zone_allowed). nil when no way is known, the server lacks the destination or a name is unknown.
int ZoneRoute(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    const std::uint32_t to = game::zone_id_by_short_name(luaL_checkstring(L, 1));
    const std::uint32_t from = lua_isstring(L, 2) ? game::zone_id_by_short_name(lua_tostring(L, 2))
                               : h.conn                ? h.conn->zone_id()
                                                       : 0u;
    // (the route in a box the state owns across the pushes: plugin/lua_keep.h)
    auto& r = plugin::lua_keep<game::ZoneRoute>(L);
    plugin::cxx_guard(L, [&] { r = s.routes.route(from, to, [&](std::uint32_t z) { return s.zone_allowed(h, z); }); });
    if (r.zones.empty()) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, static_cast<int>(r.zones.size()), 1);
    for (std::size_t i = 0; i < r.zones.size(); ++i) {
        push_zone(L, r.zones[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_pushboolean(L, r.assumed);
    lua_setfield(L, -2, "assumed");
    return 1;
}

// The current zone's exits, once the app has worked them out for this zone (UiHost::zone_exits).
const std::vector<UiHost::ZoneExit>* current_exits(const UiHost& h) {
    if (!h.in_game || !h.conn || h.zone_exits_zone == 0 || h.zone_exits_zone != h.conn->zone_id()) return nullptr;
    return &h.zone_exits;
}

// exits = hs.ZoneExits()   -- where the current zone's zone lines lead: {{id, zone, name, expansion, x, y, x0, y0,
// x1, y1}, ...} in map units (the middle and the box round the lines to that zone); empty before the zone points
// come and in a zone without lines.
int ZoneExits(lua_State* L) {
    UiHost& h = *host_of(L);
    const auto* exits = current_exits(h);
    lua_createtable(L, exits ? static_cast<int>(exits->size()) : 0, 0);
    if (!exits) return 1;
    int n = 0;
    for (const auto& e : *exits) {
        push_zone(L, e.zone_id);
        glm::vec3 a = game::world_to_map(glm::vec3(e.lo[0], e.lo[1], e.lo[2]));
        glm::vec3 b = game::world_to_map(glm::vec3(e.hi[0], e.hi[1], e.hi[2]));
        set_field(L, "x0", std::min(a.x, b.x));
        set_field(L, "y0", std::min(a.y, b.y));
        set_field(L, "x1", std::max(a.x, b.x));
        set_field(L, "y1", std::max(a.y, b.y));
        set_field(L, "x", (a.x + b.x) / 2.0f);
        set_field(L, "y", (a.y + b.y) / 2.0f);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

// x, y = hs.ZoneExitWalk(zone)   -- walks to the current zone's nearest zone line to `zone` (short name) and
// through it: a /nav walk (docs/navigation.md; its goal inside the line, so the walk does not stop at it) to the
// point of the nearest line piece closest to the player, kept 2 units inside it. Returns where it goes in map
// units, or nil when no line leads there (or the player's place is not known yet).
int ZoneExitWalk(lua_State* L) {
    UiHost& h = *host_of(L);
    const std::uint32_t to = game::zone_id_by_short_name(luaL_checkstring(L, 1));
    const auto* exits = current_exits(h);
    if (!exits || to == 0 || !h.feet_valid || !h.submit_chat) {
        lua_pushnil(L);
        return 1;
    }
    const glm::vec3 me(h.feet[0], h.feet[1], h.feet[2]);
    std::optional<glm::vec3> best;
    float best_d = FLT_MAX;
    for (const auto& e : *exits) {
        if (e.zone_id != to) continue;
        for (const auto& c : e.cells) {
            glm::vec3 lo(c[0], c[1], c[2]), hi(c[3], c[4], c[5]);
            glm::vec3 p;
            for (int i = 0; i < 3; ++i) {
                // Inside by 2 where the piece is wide enough, else its middle.
                float a = lo[i] + 2.0f, b = hi[i] - 2.0f;
                p[i] = a <= b ? std::clamp(me[i], a, b) : (lo[i] + hi[i]) / 2.0f;
            }
            float d = glm::length(p - me);
            if (d < best_d) {
                best_d = d;
                best = p;
            }
        }
    }
    if (!best) {
        lua_pushnil(L);
        return 1;
    }
    const glm::vec3 server = game::world_to_server(*best); // /nav locxyz takes the server's x, y, z
    char line[128];
    std::snprintf(line, sizeof line, "/nav locxyz %.1f %.1f %.1f", static_cast<double>(server.x),
                  static_cast<double>(server.y), static_cast<double>(server.z));
    h.submit_chat(line);
    glm::vec3 m = game::world_to_map(*best);
    lua_pushnumber(L, m.x);
    lua_pushnumber(L, m.y);
    return 2;
}

// hs.ShowZoneMap([zone])   -- the map window shows another zone's map (short name), as an atlas zone link does;
// without one (or the player's own zone), the player's zone again.
// long, short, own = hs.MapZoneShown()   -- the zone whose map the map window shows; own: it is the player's.
int ShowZoneMap(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    if (!h.in_game) return 0;
    const std::uint32_t id = lua_isstring(L, 1) ? game::zone_id_by_short_name(lua_tostring(L, 1)) : 0;
    if (id == 0 || lower(game::zone_short_name(id)) == lower(h.zone_short_name)) s.reload_current(h);
    else s.load_zone(h, game::zone_short_name(id), false);
    return 0;
}
// title, shortName, own = hs.MapZoneShown() identifies the displayed zone and whether it is the current zone.
int MapZoneShown(lua_State* L) {
    MapState& s = *state_of(L);
    UiHost& h = *host_of(L);
    const bool own = s.zone.empty() || lower(s.zone) == lower(h.zone_short_name);
    if (own) {
        lua_pushstring(L, h.zone_long_name.c_str());
        lua_pushstring(L, h.zone_short_name.c_str());
    } else {
        lua_pushstring(L, zone_title(game::zone_id_by_short_name(s.zone)).c_str());
        lua_pushstring(L, s.zone.c_str());
    }
    lua_pushboolean(L, own);
    return 3;
}

void register_map_api(lua_State* L, UiHost& host, std::vector<std::unique_ptr<StockWindow>>& windows) {
    MapState* state = nullptr;
    for (auto& w : windows)
        if (auto* m = dynamic_cast<MapViewWindow*>(w.get())) state = &m->state();
    if (!state) return;
    static const luaL_Reg fns[] = {{"DrawMap", DrawMap},         {"MapZoom", MapZoom},         {"MapMouseDown", MapMouseDown},
                                   {"MapMouseUp", MapMouseUp},   {"MapPanReset", MapPanReset}, {"MapRightClick", MapRightClick},
                                   {"DrawMinimap", DrawMinimap}, {"DrawZoneMap", DrawZoneMap},
                                   {"FindMapLocation", FindMapLocation}, {"DrawAtlas", DrawAtlas}, {"FindPathShown", FindPathShown}, {"EndFind", EndFind}, {"ZoneName", ZoneName},
                                   {"MapAutoZ", MapAutoZ}, {"MapAutoZHide", MapAutoZHide}, {"MapBreadcrumbTrail", MapBreadcrumbTrail},
                                   {"MapPolicy", MapPolicy}, {"MapVanilla", MapVanilla}, {"GameTime", GameTime},
                                   {"AtlasIndex", AtlasIndex}, {"AtlasPageData", AtlasPageData}, {"AtlasTexture", AtlasTexture},
                                   {"ZoneLinks", ZoneLinks}, {"ZoneRoute", ZoneRoute}, {"ZoneExits", ZoneExits},
                                   {"ZoneExitWalk", ZoneExitWalk}, {"ShowZoneMap", ShowZoneMap}, {"MapZoneShown", MapZoneShown},
                                   {"MapNpcAt", MapNpcAt}, {"MapClickTarget", MapClickTarget}, {"MapWalkTo", MapWalkTo},
                                   {nullptr, nullptr}};
    lua_pushlightuserdata(L, state);
    lua_pushlightuserdata(L, &host);
    luaL_setfuncs(L, fns, 2);
}

} // namespace hailstone::app
