#include "app/lua_ui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string_view>

#include <imgui.h>
#include <lua.hpp>

#include "app/nameplate_canvas_painter.h"
#include "app/nameplate_manager_render.h"
#include "game/combat.h"
#include "game/server_ext.h"
#include "ui/imgui_layer.h"
#include "ui/lua/lua_host.h"

namespace hailstone::app {
namespace {

using namespace std::string_view_literals;

UiHost* host(lua_State* L) {
    auto* value = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    return value->trusted_ui && ui::lua::LuaUi::caller_tag().empty() ? value : nullptr;
}

std::string_view input(lua_State* L, int arg) {
    std::size_t size = 0;
    const auto* text = lua_tolstring(L, arg, &size);
    return text ? std::string_view(text, size) : std::string_view{};
}

void push(lua_State* L, std::string_view text) { lua_pushlstring(L, text.data(), text.size()); }

// NameplateManagerRevision() -> settings revision, or 0 outside the trusted pack.
int revision(lua_State* L) {
    const auto* h = host(L);
    lua_pushinteger(L, h ? static_cast<lua_Integer>(h->nameplate_settings.revision()) : 0);
    return 1;
}

// NameplateManagerServerIndicators() -> three booleans for detection, pacify and mez support.
// All false outside the trusted pack's open manager or without an active provider.
int server_indicators(lua_State* L) {
    const auto* h = host(L);
    const auto flags = h ? h->nameplate_indicators : 0u;
    lua_pushboolean(L, (flags & game::kNameplateDetectsInvis) != 0);
    lua_pushboolean(L, (flags & game::kNameplatePacified) != 0);
    lua_pushboolean(L, (flags & game::kNameplateMezzed) != 0);
    return 3;
}

// NameplateManagerRead() -> active profile text, or nil outside the trusted pack.
int read(lua_State* L) {
    if (const auto* h = host(L)) push(L, h->nameplate_settings.profile_text());
    else lua_pushnil(L);
    return 1;
}

// NameplateManagerApply(profileText) -> boolean indicating whether the trusted pack applied the profile.
int apply(lua_State* L) {
    auto* h = host(L);
    lua_pushboolean(L, h && h->nameplate_settings.apply(input(L, 1)));
    return 1;
}

// NameplateManagerProfiles() -> table of saved profile text keyed by name. Empty outside the trusted pack.
int profiles(lua_State* L) {
    const auto* h = host(L);
    lua_newtable(L);
    if (!h) return 1;
    for (const auto& [name, profile] : h->nameplate_settings.profiles()) {
        push(L, profile.export_text());
        lua_setfield(L, -2, name.c_str());
    }
    return 1;
}

// NameplateManagerSaveProfile(name, profileText) -> boolean indicating whether the profile was saved.
int save_profile(lua_State* L) {
    auto* h = host(L);
    lua_pushboolean(L, h && h->nameplate_settings.save_profile(input(L, 1), input(L, 2)));
    return 1;
}

// NameplateManagerDeleteProfile(name) -> boolean indicating whether the profile was deleted.
int delete_profile(lua_State* L) {
    auto* h = host(L);
    lua_pushboolean(L, h && h->nameplate_settings.delete_profile(input(L, 1)));
    return 1;
}

// NameplateManagerRenameProfile(name, replacement) -> boolean indicating whether the profile was renamed.
int rename_profile(lua_State* L) {
    auto* h = host(L);
    lua_pushboolean(L, h && h->nameplate_settings.rename_profile(input(L, 1), input(L, 2)));
    return 1;
}

struct Sample {
    std::string_view name, kind;
    double hp, mana, distance;
    std::uint32_t level, class_id;
    std::string_view cast = {};
    std::uint32_t mark = 0;
    bool target = false;
    std::string_view caption = {};
    std::uint32_t indicator = 0;
};

constexpr Sample samples[] = {
    {"Crypt Guardian", "npc", 68, -1, 18, 62, 1, "Stone Shards", 1, true, {}, game::kNameplateDetectsInvis},
    {"Hollow Runner", "npc", 100, -1, 33, 59, 1, {}, 0, false, {}, game::kNameplatePacified},
    {"Crypt Lookout", "npc", 90, -1, 46, 60, 1, {}, 0, false, {}, game::kNameplateMezzed},
    {"Mira", "group", 32, 47, 7, 65, 2},
    {"Kellan", "group", 100, -1, 12, 65, 1},
    {"Sera", "group", 57, 76, 15, 65, 12},
    {"Mira’s Warder", "pet", 78, -1, 10, 61, 1},
    {"Brynn", "player", 100, -1, 31, 64, 8},
    {"Averin", "mercenary", 82, -1, 23, 62, 2},
    {"Fallen Scout’s corpse", "corpse", -1, -1, 23, 0, 0},
    {"Alden", "self", 92, 80, 0, 65, 4},
    {"Ash Channeler", "npc", 84, -1, 25, 60, 12, "Cinder Wave"},
    {"Mira’s corpse", "corpse", -1, -1, 39, 0, 0},
    {"Training Dummy", "npc", 100, -1, 52, 1, 1},
    {"Hollow Adept", "npc", 72, -1, 29, 61, 14, {}, 2, false, {}, game::kNameplateMezzed},
    {"Ironbound Guard", "npc", 24, -1, 18, 68, 1, {}, 0, true},
    {"Obsidian Keeper", "npc", 68, -1, 18, 69, 12, "Cinder Wave", 0, true},
    {"Glass Sentinel", "npc", 44, -1, 24, 64, 11, "Stone Shards"},
    {"Aelwyn the Ember Warden", "npc", 68, -1, 18, 70, 1, {}, 0, true, "<Ember Watch>"},
    {"Mira", "group", 84, 47, 7, 65, 2, {}, 0, false, "<Dawn Watch>"},
    {"Brynn", "player", 100, -1, 31, 64, 8, {}, 0, false, "<Dawn Watch>"},
};

std::array<int, 6> scenario(std::string_view scene) {
    if (scene == "standard") return {18, 19, 20, -1, -1, -1};
    if (scene == "boss") return {0, 2, -1, -1, -1, -1};
    if (scene == "crowd") return {0, 1, 2, 3, 6, 8};
    if (scene == "wounded") return {3, 5, 4, 0, -1, -1};
    if (scene == "pet") return {6, 0, 3, -1, -1, -1};
    if (scene == "travel") return {2, 7, 6, -1, -1, -1};
    if (scene == "limited") return {0, 3, 6, -1, -1, -1};
    if (scene == "casters") return {0, 11, 2, -1, -1, -1};
    if (scene == "recovery" || scene == "aftermath") return {9, 12, 2, -1, -1, -1};
    if (scene == "control") return {0, 14, 1, -1, -1, -1};
    if (scene == "vanguard") return {15, 2, -1, -1, -1, -1};
    if (scene == "beacon") return {3, 5, 4, -1, -1, -1};
    if (scene == "blackglass") return {16, 17, -1, -1, -1, -1};
    return {0, 3, 4, 6, -1, -1};
}

game::NameplateCanvasCandidate candidate(std::size_t index, bool limited) {
    const auto& sample = samples[index];
    game::NameplateCanvasCandidate result;
    result.token = std::to_string(index + 1);
    result.spawn.id = static_cast<std::uint32_t>(index + 1);
    result.spawn.incarnation = result.spawn.id;
    result.spawn.name = sample.name;
    result.spawn.level = sample.level;
    result.spawn.class_id = sample.class_id;
    result.spawn.npc = sample.kind == "npc" || sample.kind == "pet";
    result.spawn.owner = sample.kind == "pet" ? 4u : 0u;
    result.spawn.corpse = sample.kind == "corpse";
    result.spawn.mercenary = sample.kind == "mercenary";
    result.depth = static_cast<float>(std::max(1.0, sample.distance));
    result.context.name = sample.name;
    result.context.secondary_caption = sample.caption;
    result.context.self = sample.kind == "self";
    result.context.in_group = sample.kind == "group";
    result.context.target = sample.target;
    result.standard_highlight = sample.target;
    if (sample.target) result.standard_color = game::con_rgb(game::standard_con(static_cast<int>(sample.level), 65));
    else if (result.spawn.corpse) result.standard_color = 0xaaaaaa;
    else if (result.spawn.mercenary) result.standard_color = 0xe1b511;
    else result.standard_color = result.spawn.npc ? 0xffdc78 : 0x8cbeff;
    result.context.distance = sample.distance;
    if (sample.hp >= 0) result.context.hp_percent = sample.hp;
    if (!limited && sample.mana >= 0) result.context.mana_percent = sample.mana;
    if (!limited) result.context.group_mark = sample.mark;
    if (!sample.cast.empty()) result.context.casting = game::CanvasCast{1, std::string(sample.cast), 3200, 5000};
    return result;
}

struct PreviewEntry {
    std::string profile, scene, type;
    std::uint32_t indicators = 0;
    ImFont* font = nullptr;
    std::uint32_t font_revision = 0;
    float font_size = 0, w = 0, h = 0;
    bool miniature = false;
    bool arranged = false;
    bool full_names = false;
    std::vector<game::NameplateCanvasModel> plates;
    std::vector<glm::vec2> anchors;
};

class PreviewCache {
public:
    const PreviewEntry* get(std::string_view profile, std::string_view scene, std::string_view type,
                            ImFont* font, std::uint32_t font_revision, float size, float w, float h,
                            bool miniature, bool arranged, bool full_names, std::uint32_t indicators) {
        for (const auto& entry : entries_)
            if (entry.font_revision == font_revision && entry.font == font &&
                entry.font_size == size && entry.w == w && entry.h == h &&
                entry.miniature == miniature && entry.arranged == arranged &&
                entry.full_names == full_names && entry.scene == scene && entry.indicators == indicators &&
                entry.type == type && entry.profile == profile)
                return &entry;

        auto parsed = nameplates::Settings::import(profile);
        if (!parsed) return nullptr;
        parsed->set("enabled", true);
        auto indexes = scenario(scene);
        if (type != "all" && type != "rules") {
            for (auto& index : indexes)
                if (index >= 0 && samples[static_cast<std::size_t>(index)].kind != type) index = -1;
            if (std::none_of(indexes.begin(), indexes.end(), [](auto i) { return i >= 0; }))
                for (std::size_t i = 0; i < std::size(samples); ++i)
                    if (samples[i].kind == type) { indexes[0] = static_cast<int>(i); break; }
        } else if (type == "rules") indexes.back() = 13;

        const NameplateCanvasPaintStyle style{font, {}, {}};
        registry_.set_measure([style](std::string_view text, float font_size, int glyph_font) {
            return measure_nameplate_canvas_text(text, font_size, glyph_font, style);
        });
        game::NameplateCanvasFrame frame;
        frame.font_size = size;
        // Non-Arrange cards are composed from measured plates below. Their measurement anchors need room for
        // detached casts and side badges even when the final thumbnail is short.
        frame.viewport = arranged ? game::CanvasBounds{0, 0, w, h} : game::CanvasBounds{0, 0, 1024, 1024};
        const bool combat = scene != "travel" && scene != "recovery";
        nameplates::PresentationEngine visibility;
        for (int index : indexes) {
            if (index < 0) continue;
            auto actor = candidate(static_cast<std::size_t>(index), scene == "limited");
            if (!visibility.visible(actor, *parsed, combat)) continue;
            actor.x = arranged ? w / 2 : 512;
            actor.y = arranged ? h / 2 : 512;
            if (scene != "control") actor.context.group_mark = 0;
            if (scene == "blackglass") actor.context.aggro_percent = actor.context.target ? 100 : 92;
            if (arranged) {
                const auto column = static_cast<float>(frame.candidates.size() % 3);
                actor.x += (column - 1) * 16;
                actor.y = h * 0.66f + column * 7;
            }
            actor.native_scale = miniature ? std::min(0.69f, (w - 12) / 220) : std::min(1.0f, (w - 16) / 228);
            frame.candidates.push_back(std::move(actor));
            if (miniature) break;
        }
        // Arrange keeps its sample anchors and runs the same overlap correction as the world.
        if (!arranged) parsed->set("stack", false);
        auto& entry = entries_[next_++ % entries_.size()];
        entry.profile = profile;
        entry.scene = scene;
        entry.type = type;
        entry.font = font;
        entry.font_revision = font_revision;
        entry.font_size = size;
        entry.w = w;
        entry.h = h;
        entry.miniature = miniature;
        entry.arranged = arranged;
        entry.full_names = full_names;
        entry.indicators = indicators;
        renderer_.reset();
        auto result = renderer_.draw(registry_, frame, *parsed, combat, [&](const auto& actor) {
            nameplates::PlateObservations observation;
            // Sample one state per NPC. Never query the world with a preview spawn ID.
            if (scene == "crowd" || scene == "control")
                observation.server_status = indicators & samples[actor.spawn.id - 1].indicator;
            if (scene == "vanguard") observation.con_color = game::con_rgb(game::standard_con(
                static_cast<int>(actor.spawn.level), 65));
            if (scene != "limited" && actor.context.target) {
                observation.auras[0] = {{}, "Slow", 0xc8aaf0, {}, true};
                observation.aura_count = 1;
            }
            return observation;
        }, full_names);
        registry_.set_measure({});
        entry.plates = result ? std::move(*result) : std::vector<game::NameplateCanvasModel>{};
        std::erase_if(entry.plates, [](const auto& plate) { return plate.hide; });
        entry.anchors.clear();
        if (arranged) {
            for (const auto& plate : entry.plates) {
                const auto it = std::ranges::find(frame.candidates, plate.token, &game::NameplateCanvasCandidate::token);
                entry.anchors.push_back(it == frame.candidates.end() ? glm::vec2(w / 2, h / 2) : glm::vec2(it->x, it->y));
            }
        }
        return &entry;
    }

private:
    std::array<PreviewEntry, 32> entries_{};
    std::size_t next_ = 0;
    game::NameplateCanvasRegistry registry_;
    nameplates::Renderer renderer_;
};

// NameplateManagerDrawPreview(profileText, scene, type, x, y, width, height [, miniature, arranged]) -> boolean.
// Draws into the current window. Width must be 30..4096 pixels and height 20..4096.
int preview(lua_State* L) {
    const std::string_view profile = input(L, 1), scene = input(L, 2), type = input(L, 3);
    const auto x = static_cast<float>(lua_tonumber(L, 4));
    const auto y = static_cast<float>(lua_tonumber(L, 5));
    const auto w = static_cast<float>(lua_tonumber(L, 6));
    const auto h = static_cast<float>(lua_tonumber(L, 7));
    const bool miniature = lua_toboolean(L, 8) != 0;
    const bool arranged = lua_toboolean(L, 9) != 0;
    const auto* ui_host = host(L);
    if (!ui_host || profile.size() > nameplates::max_profile_bytes || scene.size() > 20 || type.size() > 20 ||
        !ImGui::GetCurrentContext() || !std::isfinite(x) || !std::isfinite(y) || !(w >= 30 && w <= 4096 && h >= 20 && h <= 4096)) {
        lua_pushboolean(L, false);
        return 1;
    }
    auto& cache = *static_cast<PreviewCache*>(lua_touserdata(L, lua_upvalueindex(2)));
    auto* font = ImGui::GetFont();
    const bool full_names = ui_host->find_option && ui_host->find_option("plate_full_names").value_or(0) != 0;
    const auto* entry = cache.get(profile, scene, type, font, ui::ui_font_revision(),
                                  ImGui::GetFontSize(), w, h, miniature, arranged, full_names, ui_host->nameplate_indicators);
    if (!entry || entry->plates.empty()) {
        lua_pushboolean(L, false);
        return 1;
    }
    auto& draw = *ImGui::GetWindowDrawList();
    draw.PushClipRect({x, y}, {x + w, y + h}, true);
    const NameplateCanvasPaintStyle style{font, {}, {}};
    if (arranged) {
        draw.AddLine({x, y + h * 0.66f}, {x + w, y + h * 0.66f}, IM_COL32(100, 142, 175, 115));
        for (std::size_t i = 0; i < entry->plates.size(); ++i)
            paint_nameplate_canvas(draw, entry->plates[i], glm::vec2(x, y) + entry->anchors[i], style);
        draw.PopClipRect();
        lua_pushboolean(L, true);
        return 1;
    }
    const auto gap = miniature ? 0.0f : 9.0f;
    float total = -gap;
    for (const auto& plate : entry->plates) total += plate.bounds.h + gap;
    float top = y + std::max(0.0f, (h - total) / 2);
    for (const auto& plate : entry->plates) {
        const float center = plate.bounds.x + plate.bounds.w / 2;
        paint_nameplate_canvas(draw, plate, {x + w / 2 - center, top - plate.bounds.y}, style);
        top += plate.bounds.h + gap;
    }
    draw.PopClipRect();
    lua_pushboolean(L, true);
    return 1;
}

} // namespace

void register_nameplate_manager_api(lua_State* L, UiHost& h) {
    static const luaL_Reg functions[] = {
        {"NameplateManagerRevision", revision}, {"NameplateManagerRead", read}, {"NameplateManagerApply", apply},
        {"NameplateManagerProfiles", profiles}, {"NameplateManagerSaveProfile", save_profile},
        {"NameplateManagerDeleteProfile", delete_profile}, {"NameplateManagerRenameProfile", rename_profile},
        {"NameplateManagerServerIndicators", server_indicators},
        {nullptr, nullptr}
    };
    lua_pushlightuserdata(L, &h);
    luaL_setfuncs(L, functions, 1);
    lua_pushlightuserdata(L, &h);
    auto* cache = static_cast<PreviewCache*>(lua_newuserdatauv(L, sizeof(PreviewCache), 0));
    std::construct_at(cache);
    if (luaL_newmetatable(L, "HailstoneNameplatePreview")) {
        lua_pushcfunction(L, [](lua_State* state) {
            std::destroy_at(static_cast<PreviewCache*>(lua_touserdata(state, 1)));
            return 0;
        });
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    lua_pushcclosure(L, preview, 2);
    lua_setfield(L, -2, "NameplateManagerDrawPreview");
}

} // namespace hailstone::app
