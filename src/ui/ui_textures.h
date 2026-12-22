#pragma once

// The stock UI's art as ImGui textures, for the Lua windows (src/app/lua_ui.h): any file of uifiles/default
// (window pieces, gauges, buttons; the layouts name them through EQUI_Animations.xml), plus the icon grids the
// game's widgets draw from:
//   item icons   A_DragItem   dragitem1.dds.. : 40 x 40 cells, 6 x 6 per sheet, down each column first; icon n >= 500
//   spell icons  A_SpellIcons spells01.tga..  : 40 x 40 cells, 6 x 6 per sheet, across each row first
//   gem icons    A_SpellGems  gemicons01.tga..: 24 x 24 cells, 10 x 10 per sheet, across each row first (the spell's
//                                              SpellIcon, EQ_Spell +0x168: CSpellGemWnd::Init / SetSpellIconIndex)
// Files load on first use and stay loaded, up to kMaxFiles: past that the one asked for least recently goes (a
// script may ask hs.UiTexture for any file), its texture once the frames that may draw it are done.

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "assets/texture.h"

namespace hailstone { class GameDir; }
namespace hailstone::render { class Renderer; class VkContext; }

namespace hailstone::ui {

class TextureNames;
// The renderer keeps a stable name across device resets. Present it to ImGui and the Lua live-ID registry
// exactly as the Vulkan backend presents its descriptor set, and return it to the renderer on destruction.
class PortableUiTexture {
public:
    PortableUiTexture() = default;
    ~PortableUiTexture();
    PortableUiTexture(const PortableUiTexture&) = delete;
    PortableUiTexture& operator=(const PortableUiTexture&) = delete;

    void upload(render::Renderer& renderer, std::uint32_t width, std::uint32_t height, std::span<const std::byte> rgba);
    void* id() const { return reinterpret_cast<void*>(static_cast<std::uintptr_t>(id_)); }

private:
    void reset();
    render::Renderer* renderer_ = nullptr;
    std::uint64_t id_ = 0;
};

class UiTextures {
public:
    struct Texture {
        void* id = nullptr; // ImTextureID
        int width = 0, height = 0;
    };
    struct Cell {
        void* id = nullptr;
        float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    };
    struct AnimationFrame {
        std::string file;
        int x = 0, y = 0, w = 0, h = 0;
        bool valid_metadata = true; // malformed/overflowed XML integers never become a zero-origin crop
    };
    struct AnimationImage {
        Cell cell;
        int width = 0, height = 0; // original XML frame pixels, not atlas size
    };

    // The files (and game_file pictures) held at most, loaded or not found: well past the stock UI's art and icon
    // sheets, so a UI does not load the same file again and again.
    static constexpr std::size_t kMaxFiles = 1024;
    // A UI archive's whole unpacked limit also bounds each packaged raster.
    static constexpr std::uintmax_t kMaxInterfaceImageBytes = 64ull * 1024 * 1024;

    UiTextures(render::VkContext& vk, const GameDir& game);
    // A headless box's (ui/texture_names.h): nothing is uploaded; each picture is decoded for its size alone and its
    // id names it (TextureNames::id), for the display to load (resolve). The cells and UVs come out as the display's.
    UiTextures(const GameDir& game, TextureNames& names);
    UiTextures(render::Renderer& renderer, const GameDir& game);
    ~UiTextures();
    // Before starting the next portable UI frame. An evicted texture may be in this frame's draw list.
    void collect();
    UiTextures(const UiTextures&) = delete;
    UiTextures& operator=(const UiTextures&) = delete;

    // Whether every uifiles/default file is used, or only the icon sheets (is_icon_file): a UI whose ui.ini has
    // game_art = icons draws its windows itself (ui/ui_packs.h). All by default.
    void set_all_art(bool all) { all_art_ = all; }
    bool all_art() const { return all_art_; }
    // A file of uifiles/default (any case); null when it is missing, cannot be decoded or is not used (set_all_art).
    const Texture* file(std::string_view name);
    // Any image of the game folder by its relative path (any case; the atlas pages' pictures), whatever
    // set_all_art says; null when it is missing or cannot be decoded.
    const Texture* game_file(std::string_view relative);
    // A picture file of the disk (PNG, JPEG, BMP, TGA, DDS: the pre-game screens' pictures, app/screen_pictures.h);
    // null when it cannot be read or decoded. A few stay loaded; older ones are let go (VkContext::retire).
    const Texture* picture(const std::filesystem::path& file);
    // A caller-approved UI package raster, sharing the bounded art LRU. The
    // resolver owns scope checks; changed size/mtime refreshes a replaced file.
    const Texture* interface_file(const std::filesystem::path& file);
    // Only callers which verified their own approved file may reuse its resident texture.
    const Texture* cached_interface_content(std::uint64_t scope, std::string_view relative);
    const Texture* load_interface_content(std::uint64_t scope, std::string_view relative, const std::filesystem::path& approved);
    std::optional<Cell> item_icon(std::uint32_t icon);
    std::optional<Cell> spell_icon(std::int32_t icon);
    std::optional<Cell> gem_icon(std::int32_t icon);
    // The first frame of a stock animation (<Ui2DAnimation item="name"> in any uifiles/default XML file, as
    // CSidlManagerBase::FindAnimation finds it).
    std::optional<Cell> animation(std::string_view name);
    // An explicit request for named XML art, independent of game_art=icons.
    // Only a relative atlas filename and a positive, wholly contained frame
    // are admitted. Missing/invalid art leaves the caller its text fallback.
    std::optional<AnimationImage> animation_image(std::string_view name);
    // A grid animation (<Grid>true</Grid>: A_DragItem, A_SpellGems, A_MenuIcons ...): its cell count (0x87a820:
    // the first frame's columns x rows x the frames; nullopt: no such grid animation) and cell `index` (frame by
    // frame; down each column first when <Vertical>, else across each row), as IconCache::GetIcon draws it.
    std::optional<int> grid_cells(std::string_view name);
    std::optional<Cell> grid_cell(std::string_view name, int index);
    // A top-level screen's stock <Location> and <Size> (x, y, w, h) from its EQUI_*.xml file.
    struct Rect {
        int x = 0, y = 0, w = 0, h = 0;
    };
    std::optional<Rect> screen_rect(std::string_view screen);
    // The display's side of a box's named texture: the picture `name` (TextureNames' name: what the box's
    // UiTextures loaded, "f:" a UI file, "g:" a game file, "u:" a UI package file, "p:" a picture of the disk)
    // loaded here; null when it cannot be (a plugin's scoped content, "c:", is not resolved).
    const Texture* resolve(std::string_view name);

private:
    struct Entry;
    std::optional<Cell> grid(const char* pattern, int sheet, int cell_size, int x, int y);
    const Texture* load(const std::string& key, const std::string& path);
    void make_room();
    // Decodes and uploads; null (with a warning naming `what`) when it cannot.
    // `name`: what a box names it by (TextureNames; resolve's forms).
    std::unique_ptr<Entry> make(std::span<const std::byte> data, const std::string& name, const std::string& what);
    std::unique_ptr<Entry> upload(assets::Image rgba, const std::string& name, const std::string& what);
    // A file's name for a box, from its key in files_ (load's, interface_file's, content_key's).
    static std::string file_name(std::string_view key);
    // Lets the entry's texture go once no frame may draw it (VkContext::retire); the Lua bindings stop drawing its
    // ID at once.
    void retire(std::unique_ptr<Entry> e);

    render::VkContext* vk_ = nullptr;     // the Vulkan renderer's
    render::Renderer* renderer_ = nullptr; // another renderer's (PortableUiTexture)
    TextureNames* names_ = nullptr;        // a box's: none of them, names only
    const GameDir& game_;
    void* sampler_ = nullptr; // VkSampler
    struct File {
        std::unique_ptr<Entry> entry; // null: missing or not decoded
        std::uint64_t used = 0;       // lookups_ when last asked for
        struct DiskVersion {
            std::uintmax_t size = 0;
            std::filesystem::file_time_type written{};
            bool operator==(const DiskVersion&) const = default;
        };
        std::optional<DiskVersion> disk_version;
        std::array<std::uint64_t, 4> image_scopes{}; // a bounded list of owners which verified these bytes
    };
    std::vector<std::unique_ptr<Entry>> retired_;
    std::map<std::string, File, std::less<>> files_;
    std::uint64_t lookups_ = 0;
    std::map<std::string, std::unique_ptr<Entry>> pictures_; // by path
    std::vector<std::string> picture_order_;                 // the oldest first
    using Frame = AnimationFrame;
    std::map<std::string, Frame> animations_; // by item name
    struct Grid {
        int cell_w = 0, cell_h = 0;
        bool vertical = false;
        std::vector<Frame> frames;
    };
    std::map<std::string, Grid> grids_; // the grid animations, by item name
    bool animations_loaded_ = false;
    bool all_art_ = true;
    std::map<std::string, Rect> screens_;
    void load_skin(); // animations_ and screens_, once
};

// Pure metadata/crop helpers shared by explicit animation drawing and tests.
// No asset bytes or GPU handles are owned by the returned descriptors.
std::optional<UiTextures::AnimationFrame> find_ui_animation_frame(const std::string& xml, std::string_view name);
std::optional<UiTextures::AnimationImage> ui_animation_crop(const UiTextures::Texture& texture,
                                                          const UiTextures::AnimationFrame& frame);

// A raster asset's relative GameDir path, normalized for its index. Absolute paths, ambiguous components,
// traversal, control characters and non-image extensions are refused. This grants no arbitrary disk access.
std::optional<std::string> ui_image_path(std::string_view relative);

// Grid arithmetic (tested): the sheet (1-based) and the top-left pixel of an icon's cell.
struct GridCell {
    int sheet = 0;
    int x = 0, y = 0;
};
std::optional<GridCell> gem_icon_cell(std::int32_t icon);
// Cell `index` of a grid of frames, each frame_w x frame_h cut into cell_w x cell_h cells (frame = sheet - 1).
std::optional<GridCell> grid_index_cell(int index, int frames, int frame_w, int frame_h, int cell_w, int cell_h,
                                        bool vertical);
// The icon sheets of uifiles/default (item icons dragitem*, spell icons spells*, gem icons gemicons*), by file name.
bool is_icon_file(std::string_view name);

// Verify SHA-256 of little-endian pixel width, height and tightly packed RGBA rows.
std::optional<assets::Image> read_interface_content(std::string_view relative, const std::filesystem::path& file);

// The cache's rule (tested): the entry of `map` whose `used(value)` is lowest, the one asked for least recently; end()
// for an empty map.
template <class Map, class Used> typename Map::iterator least_recently_used(Map& map, Used&& used) {
    auto oldest = map.end();
    for (auto it = map.begin(); it != map.end(); ++it)
        if (oldest == map.end() || used(it->second) < used(oldest->second)) oldest = it;
    return oldest;
}

} // namespace hailstone::ui
