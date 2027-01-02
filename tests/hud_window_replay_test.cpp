// The cached HUD's kept Lua windows (ui/lua/paint_tracking.h, ui/lua/window_replay.h): what a window's draw reads
// is recorded, and a refresh with nothing it read changed keeps its ImGui windows as last drawn instead of running it.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "app/chat_tabs.h"
#include "app/lua_ui.h"
#include "app/lua_ui_values.h"
#include "core/ui_revision.h"
#include "game/hotbuttons.h"
#include "game/mechanics/character.h"
#include "game/mechanics/tables.h"
#include "plugin/ui_bridge.h"
#include "ui/dev_screens.h"
#include "ui/imgui_draw_texture.h"
#include "ui/imgui_vulkan_mapping.h"
#include "scratch_dir.h"
#include "ui/lua/lua_host.h"
#include "ui/lua/paint_tracking.h"
#include "ui/lua/window_replay.h"

using namespace hailstone;
namespace fs = std::filesystem;
namespace paint = ui::lua::paint;
using core::ui_revision::Source;

namespace {

int returns_one(lua_State* L) {
    lua_pushinteger(L, 1);
    return 1;
}

struct LuaState {
    lua_State* L = luaL_newstate();
    ~LuaState() { lua_close(L); }
};

// A Lua UI over a scratch folder of one script, under its own ImGui context; frame() is one HUD repaint.
struct ReplayRig {
    test::ScratchDir scratch{"hud_window_replay"};
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> context{ImGui::CreateContext(), ImGui::DestroyContext};
    std::unique_ptr<ui::lua::LuaUi> lua;

    explicit ReplayRig(const std::string& script, const std::vector<fs::path>& bases = {}) {
        fs::create_directories(scratch.path() / "ui");
        std::ofstream(scratch.path() / "ui" / "windows.lua") << script;
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        io.DisplaySize = ImVec2(1280, 800);
        lua = std::make_unique<ui::lua::LuaUi>(scratch.path() / "ui", scratch.path() / "settings.txt", bases);
        if (!bases.empty()) lua->set_entry_scripts({"windows.lua"});
    }

    void frame(bool replay, ImVec2 mouse = ImVec2(-FLT_MAX, -FLT_MAX)) {
        ImGuiIO& io = ImGui::GetIO();
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(mouse.x, mouse.y);
        ImGui::NewFrame();
        lua->set_paint_cache(true, replay);
        lua->frame(true);
        ImGui::Render();
        lua->after_render();
    }

    lua_Integer global(const char* name) {
        lua_State* L = lua->state();
        lua_getglobal(L, name);
        const lua_Integer value = lua_tointeger(L, -1);
        lua_pop(L, 1);
        return value;
    }

    static bool in_draw_data(const ImGuiWindow* w) {
        const ImDrawData* data = ImGui::GetDrawData();
        for (const ImDrawList* list : data->CmdLists)
            if (list == w->DrawList) return true;
        return false;
    }
};

constexpr const char* kTwoWindows = R"(
ui.window("Kept", function()
    kept_draws = (kept_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 150)
    ui.Begin("Kept")
    ui.Text("hello")
    ui.BeginChild("inner", 120, 40, true)
    ui.Text("a child")
    ui.EndChild()
    ui.End()
end)
ui.window("Clock", function()
    clock_draws = (clock_draws or 0) + 1
    ui.SetNextWindowPos(600, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Clock")
    ui.Text(string.format("%.3f", ui.GetTime()))
    ui.End()
end)
)";

} // namespace

TEST_CASE("Paint tracking: classified functions are wrapped once, record their class and keep their upvalues") {
    LuaState s;
    lua_State* L = s.L;
    lua_newtable(L);
    lua_pushinteger(L, 41);
    lua_pushcclosure(L, [](lua_State* S) -> int {
        lua_pushinteger(S, lua_tointeger(S, lua_upvalueindex(1)) + 1);
        return 1;
    }, 1);
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, "Read");
    lua_newtable(L); // UI.module.Read: the facade's alias of the same function
    lua_newtable(L);
    lua_pushvalue(L, -3);
    lua_setfield(L, -2, "Read");
    lua_setfield(L, -2, "module");
    lua_setfield(L, -3, "UI");
    lua_pop(L, 1);
    lua_pushcfunction(L, &returns_one);
    lua_setfield(L, -2, "Act");
    lua_pushcfunction(L, &returns_one);
    lua_setfield(L, -2, "Layout");
    lua_pushcfunction(L, &returns_one);
    lua_setfield(L, -2, "Unknown");
    paint::track_table(L, -1, [](std::string_view path) -> paint::Classes {
        if (path == "Read" || path == "UI.module.Read") return paint::kGame;
        if (path == "Act") return paint::kEffect;
        if (path == "Layout") return paint::kPure;
        return paint::kVolatile;
    });
    lua_setglobal(L, "t");

    lua_getglobal(L, "t");
    lua_getfield(L, -1, "Layout");
    CHECK_FALSE(paint::is_tracked(L, -1)); // pure: left as it was
    lua_pop(L, 1);
    lua_getfield(L, -1, "Read");
    REQUIRE(paint::is_tracked(L, -1));
    REQUIRE(luaL_dostring(L, "return t.UI.module.Read") == LUA_OK);
    CHECK(lua_rawequal(L, -1, -2)); // the alias has the same wrapper
    paint::push_unwrapped(L, -1);
    CHECK_FALSE(paint::is_tracked(L, -1));
    lua_settop(L, 0);

    {
        paint::Recording recording;
        REQUIRE(luaL_dostring(L, "return t.Read()") == LUA_OK);
        CHECK(lua_tointeger(L, -1) == 42); // the original's upvalue
        CHECK(paint::base_classes(recording.classes()) == paint::kGame);
        REQUIRE(luaL_dostring(L, "t.Layout()") == LUA_OK);
        CHECK(paint::base_classes(recording.classes()) == paint::kGame);
        const auto ui_before = core::ui_revision::get(Source::Ui);
        REQUIRE(luaL_dostring(L, "t.Act()") == LUA_OK);
        CHECK(core::ui_revision::get(Source::Ui) == ui_before + 1);
        CHECK(paint::base_classes(recording.classes()) == (paint::kGame | paint::kEffect));
        REQUIRE(luaL_dostring(L, "t.Unknown()") == LUA_OK);
        CHECK((recording.classes() & paint::kVolatile) != 0);
    }
    {
        paint::Recording recording; // a fresh one starts empty
        CHECK(recording.classes() == paint::kPure);
    }
}

TEST_CASE("Paint tracking: the ImGui bindings, os and math.random") {
    CHECK(paint::classify_ui_binding("Text") == paint::kPure);
    CHECK(paint::classify_ui_binding("BeginChild") == paint::kPure);
    CHECK(paint::classify_ui_binding("GetTime") == paint::kVolatile);
    CHECK(paint::classify_ui_binding("GetMousePos") == paint::kVolatile);
    CHECK(paint::classify_ui_binding("Foreground") == paint::kFrame); // (not kept: drawn outside the window)
    CHECK(paint::classify_ui_binding("IsMouseHoveringRect") == paint::kPure);
    CHECK(paint::classify_ui_binding("Seconds") == paint::kPure); // (it asks for the next second's redraw itself)
    CHECK(paint::classify_ui_binding("IsKeyPressed") == paint::kKeys); // (drawn on a key's repaint)
    CHECK(paint::classify_ui_binding("IsMouseDown") == paint::kPure);  // (a click repaints every window)
    CHECK(paint::classify_ui_binding("GetSetting") == (paint::kGame | paint::kAreaOther));
    CHECK(paint::classify_ui_binding("SetSetting") == (paint::kGame | paint::kAreaOther)); // (a changed value bumps the Ui revision itself)
    CHECK(paint::classify_ui_binding("GetFrameCount") == paint::kFrame);
    CHECK(paint::classify_ui_binding("DisableWindow") == paint::kEffect);
    CHECK(paint::classify_ui_binding("SomethingNew") == paint::kVolatile); // not classified: every refresh
}

TEST_CASE("Kept windows: bumps under a Mute change nothing, on its thread alone") {
    namespace rev = core::ui_revision;
    const auto before = rev::get(Source::Game);
    {
        rev::Mute outer;
        {
            rev::Mute inner;
            rev::bump_game();
        }
        rev::bump(Source::Game); // (still under the outer one)
        CHECK(rev::get(Source::Game) == before);
        std::thread other([] { rev::bump(Source::Game); }); // another thread is not muted
        other.join();
        CHECK(rev::get(Source::Game) == before + 1);
        rev::Mute off(false);
        rev::bump(Source::Game);
        CHECK(rev::get(Source::Game) == before + 1);
    }
    rev::bump(Source::Game);
    CHECK(rev::get(Source::Game) == before + 2);
}

TEST_CASE("Kept windows: what a window's inputs say") {
    using namespace std::chrono_literals;
    ui::lua::PaintRecord r;
    const auto t0 = ui::lua::PaintClock::time_point{} + 10s;
    const ui::lua::PaintRevisions base{{5, 5, 5, 5, 5}, 7, 9, 0};
    CHECK(ui::lua::paint_inputs_changed(r, base, t0)); // never recorded
    r.recorded = true;
    r.classes = paint::kPure;
    r.revisions = base;
    r.drawn = t0;
    CHECK(ui::lua::paint_inputs_changed(r, base, t0));                                       // nothing captured
    CHECK_FALSE(ui::lua::paint_inputs_changed(r, base, t0, ui::lua::PaintScope::WholeHud)); // (all skipped: fine)
    r.captured = true;
    r.classes = paint::kPure;
    r.revisions = base;
    r.drawn = t0;
    CHECK_FALSE(ui::lua::paint_inputs_changed(r, base, t0 + 500ms));
    CHECK(ui::lua::paint_inputs_changed(r, base, t0 + ui::lua::kMaxReplayAge)); // the safety redraw (3 to 5 s)
    auto with = [&](auto change, paint::Classes classes) {
        ui::lua::PaintRecord c = r;
        c.classes = classes;
        ui::lua::PaintRevisions now = base;
        change(now);
        return ui::lua::paint_inputs_changed(c, now, t0);
    };
    CHECK(with([](auto& n) { n.ui++; }, paint::kPure));      // every window: a script's action
    CHECK(with([](auto& n) { n.script++; }, paint::kPure));  // its folder's callbacks ran
    CHECK_FALSE(with([](auto& n) { n.game[0]++; }, paint::kPure));
    CHECK(with([](auto& n) { n.game[0]++; }, paint::kGame));
    // The game's areas (core/ui_revision.h kGameAreas: other, chat, animation, vitals, spawn hit points). A read
    // naming none reads the default ones: not the chat, and no read shows a spawn's animation.
    CHECK_FALSE(with([](auto& n) { n.game[1]++; }, paint::kGame));
    CHECK_FALSE(with([](auto& n) { n.game[2]++; }, paint::kGame));
    CHECK(with([](auto& n) { n.game[3]++; }, paint::kGame));
    CHECK(with([](auto& n) { n.game[4]++; }, paint::kGame));
    CHECK(with([](auto& n) { n.game[1]++; }, paint::kGame | paint::kAreaChat));
    CHECK_FALSE(with([](auto& n) { n.game[0]++; }, paint::kGame | paint::kAreaChat));
    CHECK_FALSE(with([](auto& n) { n.game[3]++; }, paint::kGame | paint::kAreaOther)); // the player's points
    CHECK_FALSE(with([](auto& n) { n.game[2]++; }, paint::kGame | paint::kAreaMask));  // (a swing: nothing)
    CHECK_FALSE(with([](auto& n) { n.motion++; }, paint::kGame));
    CHECK(with([](auto& n) { n.motion++; }, paint::kGame | paint::kMotion));
    // Another spawn's step: only the readers of every spawn's place (the minimap, a list's distances).
    CHECK_FALSE(with([](auto& n) { n.spawn_motion++; }, paint::kGame | paint::kMotion));
    CHECK(with([](auto& n) { n.spawn_motion++; }, paint::kGame | paint::kMotion | paint::kSpawnMotion));
    CHECK(with([](auto&) {}, paint::kVolatile));
    CHECK(with([](auto&) {}, paint::kEffect));
    CHECK(with([](auto&) {}, paint::kFrame)); // frame-stamped: not kept while others draw
    {
        ui::lua::PaintRecord c = r;
        c.classes = paint::kFrame | paint::kGame;
        CHECK_FALSE(ui::lua::paint_inputs_changed(c, base, t0, ui::lua::PaintScope::WholeHud));
        CHECK(ui::lua::paint_inputs_changed(c, ui::lua::PaintRevisions{{6, 5, 5, 5, 5}, 7, 9, 0}, t0, ui::lua::PaintScope::WholeHud));
    }
}

TEST_CASE("Kept windows: a line the client writes into the chat view draws the chat windows again") {
    ui::ChatView view;
    const auto chat = core::ui_revision::get(Source::Chat);
    view.add(ui::ChatChannel::System, "a client line"); // (not through the connection's chat)
    CHECK(core::ui_revision::get(Source::Chat) > chat);
    const auto before_group = core::ui_revision::get(Source::Chat);
    view.add_chat_group("Group", {"one", "two"});
    CHECK(core::ui_revision::get(Source::Chat) > before_group);
    const auto before_toggle = core::ui_revision::get(Source::Chat);
    view.toggle_chat_group(view.lines.back());
    CHECK(core::ui_revision::get(Source::Chat) > before_toggle);
}

TEST_CASE("Kept windows: each window's safety redraw has its own limit, spread by its name") {
    using namespace std::chrono_literals;
    std::map<long long, int> limits;
    for (const char* name : {"Player", "Target", "Group", "Buffs", "Songs", "Chat 1", "Hotbuttons", "Hotbuttons 2",
                             "Inventory", "Map", "Minimap", "Pet"}) {
        const auto age = ui::lua::replay_age_for(name);
        CHECK(age >= ui::lua::kMaxReplayAge);
        CHECK(age <= ui::lua::kMaxReplayAge + ui::lua::kReplayAgeSpread);
        CHECK(age == ui::lua::replay_age_for(name)); // the same every time
        ++limits[age.count()];
    }
    CHECK(limits.size() >= 10); // (spread: not all on one refresh)
    ui::lua::PaintRecord r;
    r.recorded = r.captured = true;
    r.classes = paint::kPure;
    r.drawn = ui::lua::PaintClock::time_point{} + 10s;
    r.max_age = 1300ms;
    CHECK_FALSE(ui::lua::paint_inputs_changed(r, r.revisions, r.drawn + 1200ms));
    CHECK(ui::lua::paint_inputs_changed(r, r.revisions, r.drawn + 1300ms));
    // The whole HUD's skip leaves the age to its own once-a-second repaint: with 200 windows' ages spread, one is due
    // on nearly every refresh.
    CHECK_FALSE(ui::lua::paint_inputs_changed(r, r.revisions, r.drawn + 1300ms, ui::lua::PaintScope::WholeHud));
    // (and the reason /debug_hudstats prints)
    CHECK(ui::lua::paint_change(r, r.revisions, r.drawn + 1300ms) == ui::lua::PaintChange::Age);
    CHECK(std::string_view(ui::lua::paint_change_name(ui::lua::PaintChange::Age)) == "its age");
    {
        ui::lua::PaintRecord m = r;
        m.classes = paint::kGame | paint::kMotion | paint::kAreaOther;
        ui::lua::PaintRevisions moved = r.revisions;
        ++moved.motion;
        CHECK(ui::lua::paint_change(m, moved, r.drawn) == ui::lua::PaintChange::Motion);
        ++moved.game[3]; // vitals: not read
        CHECK(ui::lua::paint_change(m, moved, r.drawn) == ui::lua::PaintChange::Motion);
        ++moved.game[0];
        CHECK(ui::lua::paint_change(m, moved, r.drawn) == ui::lua::PaintChange::Other);
    }
    r.redraw_at = r.drawn + 400ms; // a read asked to draw again then (paint::note_redraw_in)
    CHECK_FALSE(ui::lua::paint_inputs_changed(r, r.revisions, r.drawn + 399ms));
    CHECK(ui::lua::paint_inputs_changed(r, r.revisions, r.drawn + 400ms));
}

TEST_CASE("Kept windows: a window that read nothing changing keeps its ImGui windows and children as drawn") {
    ReplayRig rig(kTwoWindows);
    rig.frame(false);
    rig.frame(false); // (a new window may be hidden for its first frame while ImGui measures it)
    REQUIRE(rig.global("kept_draws") == 2);
    ImGuiWindow* kept = ImGui::FindWindowByName("Kept");
    REQUIRE(kept != nullptr);
    REQUIRE(kept->DC.ChildWindows.Size == 1);
    ImGuiWindow* child = kept->DC.ChildWindows[0];
    const ImVector<ImDrawVert> drawn = kept->DrawList->VtxBuffer;
    const ImVector<ImDrawVert> child_drawn = child->DrawList->VtxBuffer;
    REQUIRE(!drawn.empty());

    rig.frame(true);
    CHECK(rig.global("kept_draws") == 2);  // not run
    CHECK(rig.global("clock_draws") == 3); // ui.GetTime: every refresh
    CHECK(rig.lua->paint_stats().kept == 1);
    CHECK(rig.lua->paint_stats().live == 1);
    // ImGui keeps it up, in the draw data, with what it drew.
    CHECK(kept->Active);
    CHECK(child->Active);
    CHECK(ReplayRig::in_draw_data(kept));
    CHECK(ReplayRig::in_draw_data(child));
    REQUIRE(kept->DrawList->VtxBuffer.Size == drawn.Size);
    CHECK(std::memcmp(kept->DrawList->VtxBuffer.Data, drawn.Data, sizeof(ImDrawVert) * drawn.Size) == 0);
    REQUIRE(child->DrawList->VtxBuffer.Size == child_drawn.Size);
    CHECK(std::memcmp(child->DrawList->VtxBuffer.Data, child_drawn.Data, sizeof(ImDrawVert) * child_drawn.Size) == 0);

    rig.frame(true);
    CHECK(rig.global("kept_draws") == 2);
    core::ui_revision::bump(Source::Game); // it read no game state
    rig.frame(true);
    CHECK(rig.global("kept_draws") == 2);
    core::ui_revision::bump(Source::Ui); // a script acted: every window draws again
    rig.frame(true);
    CHECK(rig.global("kept_draws") == 3);
    rig.frame(true);
    CHECK(rig.global("kept_draws") == 3);

    // Hovered, it draws live (its widgets answer the mouse); left, it is kept again.
    rig.frame(true, ImVec2(50, 50));
    CHECK(rig.global("kept_draws") == 4);
    rig.frame(true, ImVec2(60, 50)); // (a quiet input's repaint: still hovered)
    CHECK(rig.global("kept_draws") == 5);
    rig.frame(true, ImVec2(1000, 700)); // the mouse left: drawn once more, its hover gone
    CHECK(rig.global("kept_draws") == 6);
    rig.frame(true, ImVec2(1000, 700));
    const auto after_leaving = rig.global("kept_draws");
    CHECK(after_leaving == 6);
    rig.frame(true, ImVec2(1000, 700));
    CHECK(rig.global("kept_draws") == after_leaving);

    // Without replay (an input's repaint) every window draws.
    rig.frame(false);
    CHECK(rig.global("kept_draws") == after_leaving + 1);
}

TEST_CASE("Kept windows: atlas repacking during a draw forces a redraw before replay") {
    ReplayRig rig(R"(
ui.window("Atlas", function()
    atlas_draws = (atlas_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 120)
    ui.Begin("Atlas")
    ui.Text("before")
    if repack_atlas then
        repack_atlas()
        repack_atlas = nil
    end
    ui.Text("after")
    ui.End()
end)
)");
    rig.frame(false);
    rig.frame(false);
    auto* atlas = ImGui::GetIO().Fonts;
    const auto* old_texture = atlas->TexData;
    lua_State* state = rig.lua->state();
    lua_pushcfunction(state, [](lua_State*) -> int {
        auto* fonts = ImGui::GetIO().Fonts;
        ImFontAtlasTextureRepack(fonts, fonts->TexData->Width * 2, fonts->TexData->Height * 2);
        return 0;
    });
    lua_setglobal(state, "repack_atlas");
    rig.frame(false);
    REQUIRE(atlas->TexData != old_texture);
    const auto* window = ImGui::FindWindowByName("Atlas");
    REQUIRE(window);
    REQUIRE(std::ranges::any_of(window->DrawList->CmdBuffer, [&](const ImDrawCmd& cmd) {
        return cmd.ElemCount && cmd.TexRef._TexData == old_texture;
    }));

    rig.frame(true);
    CHECK(rig.global("atlas_draws") == 4);
    rig.frame(true);
    CHECK(rig.global("atlas_draws") == 4);
}

TEST_CASE("ImGui Vulkan draws resolve only live texture descriptors") {
    constexpr ImTextureID invalid_descriptor = 0xf;
    constexpr ImTextureID atlas_descriptor = 0x1000;
    constexpr ImTextureID image_descriptor = 0x2000;
    ImTextureData atlas;
    atlas.SetTexID(atlas_descriptor);
    atlas.SetStatus(ImTextureStatus_OK);
    ImVector<ImTextureData*> textures;
    textures.push_back(&atlas);
    const auto resolve = [&](const ImTextureRef& ref) {
        return ui::imgui_draw_texture(ref, &textures, [](const ImTextureData&) { return atlas_descriptor; });
    };

    CHECK(resolve({}) == ImTextureID_Invalid);
    CHECK(resolve(ImTextureRef(invalid_descriptor)) == ImTextureID_Invalid);
    const auto* image = reinterpret_cast<const void*>(image_descriptor);
    ui::texture_id_added(image);
    CHECK(resolve(ImTextureRef(image_descriptor)) == image_descriptor);
    ui::texture_id_removed(image);
    CHECK(resolve(ImTextureRef(image_descriptor)) == ImTextureID_Invalid);

    auto atlas_ref = atlas.GetTexRef();
    CHECK(resolve(atlas_ref) == atlas_descriptor);
    atlas.SetTexID(invalid_descriptor);
    CHECK(resolve(atlas_ref) == ImTextureID_Invalid);
    atlas.SetTexID(atlas_descriptor);
    atlas.SetStatus(ImTextureStatus_WantDestroy);
    CHECK(resolve(atlas_ref) == ImTextureID_Invalid);
    // Through a volatile, so GCC doesn't flag the dereference on the path the ownership check rules out.
    volatile std::uintptr_t unowned = static_cast<std::uintptr_t>(invalid_descriptor);
    atlas_ref._TexData = reinterpret_cast<ImTextureData*>(static_cast<std::uintptr_t>(unowned));
    CHECK(resolve(atlas_ref) == ImTextureID_Invalid); // unowned pointers are never dereferenced
}

namespace {
struct ImGuiMapProbe {
    std::array<VkResult, 2> results{VK_SUCCESS, VK_SUCCESS};
    std::array<int, 2> mapped_bytes{};
    unsigned maps = 0;
    unsigned unmaps = 0;
    static inline ImGuiMapProbe* active = nullptr;

    ImGuiMapProbe() { active = this; }
    ~ImGuiMapProbe() { active = nullptr; }

    static VKAPI_ATTR VkResult VKAPI_CALL map(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags,
                                             void** data) {
        const auto index = active->maps++;
        const VkResult result = active->results.at(index);
        if (result == VK_SUCCESS) *data = &active->mapped_bytes[index];
        return result;
    }

    static VKAPI_ATTR void VKAPI_CALL unmap(VkDevice, VkDeviceMemory) { ++active->unmaps; }
};
} // namespace

TEST_CASE("ImGui Vulkan upload mappings unmap only successfully mapped memory") {
    ImGuiMapProbe probe;
    SUBCASE("vertex buffer mapping fails") {
        probe.results[0] = VK_ERROR_MEMORY_MAP_FAILED;
        {
            const ui::ImGuiVulkanMapping vertices(VK_NULL_HANDLE, VK_NULL_HANDLE, 20,
                                                 ImGuiMapProbe::map, ImGuiMapProbe::unmap);
            CHECK(vertices.result() == VK_ERROR_MEMORY_MAP_FAILED);
            CHECK(vertices.data() == nullptr);
        }
        CHECK(probe.maps == 1);
        CHECK(probe.unmaps == 0);
    }
    SUBCASE("index buffer mapping fails after the vertex buffer maps") {
        probe.results[1] = VK_ERROR_MEMORY_MAP_FAILED;
        {
            const ui::ImGuiVulkanMapping vertices(VK_NULL_HANDLE, VK_NULL_HANDLE, 20,
                                                 ImGuiMapProbe::map, ImGuiMapProbe::unmap);
            REQUIRE(vertices.result() == VK_SUCCESS);
            CHECK(vertices.data() == &probe.mapped_bytes[0]);
            const ui::ImGuiVulkanMapping indices(VK_NULL_HANDLE, VK_NULL_HANDLE, 2,
                                                ImGuiMapProbe::map, ImGuiMapProbe::unmap);
            CHECK(indices.result() == VK_ERROR_MEMORY_MAP_FAILED);
            CHECK(indices.data() == nullptr);
            CHECK(probe.unmaps == 0);
        }
        CHECK(probe.maps == 2);
        CHECK(probe.unmaps == 1);
    }
    SUBCASE("both buffers map") {
        {
            const ui::ImGuiVulkanMapping vertices(VK_NULL_HANDLE, VK_NULL_HANDLE, 20,
                                                 ImGuiMapProbe::map, ImGuiMapProbe::unmap);
            const ui::ImGuiVulkanMapping indices(VK_NULL_HANDLE, VK_NULL_HANDLE, 2,
                                                ImGuiMapProbe::map, ImGuiMapProbe::unmap);
            CHECK(vertices.result() == VK_SUCCESS);
            CHECK(indices.result() == VK_SUCCESS);
            CHECK(vertices.data() == &probe.mapped_bytes[0]);
            CHECK(indices.data() == &probe.mapped_bytes[1]);
        }
        CHECK(probe.maps == 2);
        CHECK(probe.unmaps == 2);
    }
}

TEST_CASE("Kept windows: a key's repaint draws the windows that read the keys, and keeps the others") {
    ReplayRig rig(R"(
ui.window("Keys", function()
    key_draws = (key_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Keys")
    ui.Text(ui.IsKeyPressed(ui.Key.Escape) and "escape" or "-")
    ui.End()
end)
ui.window("Plain", function()
    plain_draws = (plain_draws or 0) + 1
    ui.SetNextWindowPos(400, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Plain")
    ui.Text("hello")
    ui.End()
end)
)");
    rig.frame(false);
    rig.frame(false);
    rig.frame(true);
    REQUIRE(rig.global("key_draws") == 2); // kept on a routine refresh: no key since
    REQUIRE(rig.global("plain_draws") == 2);
    auto key_paint = [&] {
        ImGui::NewFrame();
        rig.lua->set_paint_cache(true, true, paint::kKeys);
        rig.lua->frame(true);
        ImGui::Render();
        rig.lua->after_render();
    };
    key_paint();
    CHECK(rig.global("key_draws") == 3);
    CHECK(rig.global("plain_draws") == 2);
    rig.frame(true);
    CHECK(rig.global("key_draws") == 3);
}

TEST_CASE("Kept windows: a window that asks for a timed redraw is kept until then (ui.Clock, ui.RedrawIn)") {
    ReplayRig rig(R"(
ui.window("Timed", function()
    timed_draws = (timed_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Timed")
    ui.Text(string.format("%d", math.floor(ui.Clock())))
    ui.RedrawIn(0.3)
    ui.End()
end)
)");
    rig.frame(false);
    rig.frame(false);
    rig.frame(true);
    const auto now = std::chrono::steady_clock::now();
    CHECK(rig.global("timed_draws") == 2); // ui.Clock does not draw it on every refresh
    CHECK_FALSE(rig.lua->paint_needed(now));
    CHECK(rig.lua->paint_needed(now + std::chrono::milliseconds(301))); // drawn again when it asked
    CHECK(rig.lua->volatile_windows().empty());
}

TEST_CASE("Kept windows: whether a routine refresh would draw anything new") {
    ReplayRig rig(R"(
ui.window("Static", function()
    static_draws = (static_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 150)
    ui.Begin("Static")
    ui.Text("unchanging")
    ui.End()
end)
)");
    rig.frame(false);
    rig.frame(false);
    rig.frame(true);
    const auto now = std::chrono::steady_clock::now();
    CHECK_FALSE(rig.lua->paint_needed(now));
    // Not for its age alone (kMaxReplayAge plus its share of the spread): the HUD's once-a-second repaint
    // (kMaxHudIdle) draws it then.
    CHECK_FALSE(rig.lua->paint_needed(now + ui::lua::kMaxReplayAge + ui::lua::kReplayAgeSpread + std::chrono::milliseconds(1)));
    core::ui_revision::bump(Source::Ui);
    CHECK(rig.lua->paint_needed(now));
    rig.frame(true);
    CHECK(rig.global("static_draws") == 3);
    CHECK_FALSE(rig.lua->paint_needed(std::chrono::steady_clock::now()));

    // Anything else drawn on the HUD (a C++ window) is drawn on every refresh.
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rig.lua->set_paint_cache(true, true);
    rig.lua->frame(true);
    ImGui::Begin("Native");
    ImGui::Text("C++");
    ImGui::End();
    ImGui::Render();
    rig.lua->after_render();
    CHECK(rig.lua->paint_needed(std::chrono::steady_clock::now()));
    CHECK(rig.lua->paint_need(std::chrono::steady_clock::now()) == ui::lua::LuaUi::PaintNeed::OtherWindows);
    REQUIRE(rig.lua->other_windows().size() == 1);
    CHECK(rig.lua->other_windows()[0].id == ImGui::FindWindowByName("Native")->ID);
    CHECK_FALSE(rig.lua->other_windows()[0].kept);
    // The same window kept as drawn (a plugin's, ImGui's skip-refresh): listed, kept, and nothing new. (Drawn once
    // more first: ImGui hides a new window for its first frame, and keeps only one that was up.)
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rig.lua->set_paint_cache(true, true);
    rig.lua->frame(true);
    ImGui::Begin("Native");
    ImGui::Text("C++");
    ImGui::End();
    ImGui::Render();
    rig.lua->after_render();
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rig.lua->set_paint_cache(true, true);
    rig.lua->frame(true);
    ImGui::SetNextWindowRefreshPolicy(ImGuiWindowRefreshFlags_TryToAvoidRefresh);
    ImGui::Begin("Native");
    ImGui::End();
    ImGui::Render();
    rig.lua->after_render();
    REQUIRE(rig.lua->other_windows().size() == 1);
    CHECK(rig.lua->other_windows()[0].kept);
    CHECK(rig.lua->paint_need(std::chrono::steady_clock::now()) == ui::lua::LuaUi::PaintNeed::None);

    // Off (an uncached HUD) every window draws, and the recordings go.
    rig.lua->set_paint_cache(false, false);
    CHECK(rig.lua->paint_needed(std::chrono::steady_clock::now()));
}

TEST_CASE("Kept windows: ui.WindowUp holds while a window is kept; ui.Invalidate draws every window again") {
    ReplayRig rig(R"(
ui.window("Kept", function()
    kept_draws = (kept_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Kept")
    kept_id = ui.GetWindowId()
    ui.Text("kept")
    ui.End()
end)
ui.window("Watcher", function()
    ui.GetTime() -- drawn on every refresh
    kept_up = ui.WindowUp("Kept")
    kept_up_by_id = kept_id ~= nil and ui.WindowUp(kept_id)
    nothing_up = ui.WindowUp("Nothing by this name")
    if invalidate then
        invalidate = false
        ui.Invalidate()
    end
end)
)");
    lua_State* L = rig.lua->state();
    auto truth = [&](const char* name) {
        lua_getglobal(L, name);
        const bool value = lua_toboolean(L, -1);
        lua_pop(L, 1);
        return value;
    };
    rig.frame(false);
    rig.frame(false);
    rig.frame(true);
    rig.frame(true);
    CHECK(rig.global("kept_draws") == 2);
    CHECK(truth("kept_up")); // kept, not drawn: still up
    CHECK(truth("kept_up_by_id"));
    CHECK_FALSE(truth("nothing_up"));
    const auto revision = core::ui_revision::get(Source::Ui);
    REQUIRE(luaL_dostring(L, "invalidate = true") == LUA_OK);
    rig.frame(true); // the watcher draws after the kept window: it draws again on the next refresh
    CHECK(core::ui_revision::get(Source::Ui) > revision);
    rig.frame(true);
    CHECK(rig.global("kept_draws") == 3);
    REQUIRE(luaL_dostring(L, "return ui.StateRevision()") == LUA_OK);
    CHECK(static_cast<std::uint64_t>(lua_tointeger(L, -1)) == core::ui_revision::get(Source::Ui));
    lua_settop(L, 0);
}

TEST_CASE("Modern HUD: dragging an add-on dialog keeps each owner's scale") {
    ReplayRig rig(R"(
hs.UI = { settings = { UiIni = function() end }, menus = { TakeWindow = function() end },
          windows = { Shown = function() return true, 100, 100 end },
          session = { InGame = function() return true end } }
local hud = dofile("lib/hud.lua")
ui.SetSetting("hud.scale", "1.32")
ui.window("Pack", function()
    hud.Window(nil, "PlayerWindow", {size = function() return 100, 30 end},
        function(_, y, w) packY, packWidth = y, w end)
end)
ui.window("Covered", function()
    coveredScale = hud.Scale()
end)
)", {fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern"});
    const auto root = rig.scratch.path();
    fs::create_directories(root / "dialog");
    fs::create_directories(root / "script");
    std::ofstream(root / "dialog" / "dialog.lua") << R"(
local hud = dofile("lib/hud.lua")
ui.SetSetting("hud.scale.Dialog", "0.875")
ui.window("Dialog", function()
    hud.Dialog("Dialog", "Dialog", {keepTitle = true, size = function() return 300, 200 end,
        resizable = {100, 100}}, function(_, _, _, _, s) dialogScale = s end)
end)
)";
    std::ofstream(root / "script" / "frame.lua") << R"(
local hud = dofile("lib/hud.lua")
ui.SetSetting("hud.scale", "1.74")
ui.window("Extra", function()
    hud.Window(nil, "HotButtonWnd", {size = function() return 100, 30 end},
        function(_, _, w) scriptWidth = w end)
end)
ui.window("Covered", function() ui.base_window() end)
)";
    auto& lua = *rig.lua;
    lua.set_folders({{"plugin:Example", root / "dialog"}, {"script:Example", root / "script"}});
    const ImVec2 title(170, 107);
    rig.frame(false, title);
    const auto initial_y = rig.global("packY");
    rig.frame(true, title);
    CHECK(rig.global("packY") < initial_y); // make room for the newly shown bar, even on a cached repaint
    const auto check = [&] {
        REQUIRE(lua.load_status().errors.empty());
        CHECK(rig.global("packWidth") == 132);
        CHECK(lua.run_for_test("plugin:Example", "return dialogScale") == "0.875");
        CHECK(lua.run_for_test("script:Example", "return scriptWidth") == "174");
        CHECK(lua.run_for_test("", "return coveredScale") == "1.74");
    };
    check(); // the pack reads first
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    rig.frame(false, title);
    rig.frame(false, {210, 107}); // saving the position between the pack and script draws advances the UI revision
    REQUIRE(lua.run_for_test("plugin:Example", "return ui.GetSetting('hud.pos.Dialog')") == "140,100");
    rig.frame(true, {230, 107});
    check(); // the script read first at the new revision
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    rig.frame(false);
    const auto settled = core::ui_revision::get(Source::Ui);
    rig.frame(false);
    CHECK(core::ui_revision::get(Source::Ui) == settled);
    check();

    // The dialog owner's missing scale inherits the pack value, even after the script has populated its cache.
    CHECK(lua.run_for_test("plugin:Example", "return dofile('lib/hud.lua').Scale()") == "1.32");
    CHECK(lua.run_for_test("", "return dofile('lib/theme.lua').Setting('hud.scale.Dialog')") == "nil");
    CHECK(lua.run_for_test("script:Example",
                           "ui.SetSetting('hud.scale', '1.5'); return dofile('lib/hud.lua').Scale()") == "1.5");
    CHECK(lua.run_for_test("", "return dofile('lib/hud.lua').Scale()") == "1.32");
}

TEST_CASE("Kept windows: a window appended to by another is drawn every time, and so is the other") {
    ReplayRig rig(R"(
ui.window("Owner", function()
    owner_draws = (owner_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 150)
    ui.Begin("Owner")
    ui.Text("mine")
    ui.End()
end)
ui.window("Appender", function()
    appender_draws = (appender_draws or 0) + 1
    ui.Begin("Owner")
    ui.Text("theirs")
    ui.End()
end)
)");
    rig.frame(false);
    rig.frame(false);
    rig.frame(true);
    rig.frame(true);
    CHECK(rig.global("owner_draws") == 4);    // two Begins on one ImGui window: never kept
    CHECK(rig.global("appender_draws") == 4); // it began a window another began first
    CHECK(rig.lua->paint_stats().kept == 0);
}

TEST_CASE("Kept windows: the hs reads, the facade's aliases and hs.CanReuseItemRecord") {
    test::ScratchDir scratch("hud_window_replay_hs");
    fs::create_directories(scratch.path() / "ui");
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    app::UiHost host;
    app::UiApi api(host);
    ui::lua::LuaUi lua(scratch.path() / "ui", scratch.path() / "settings.txt");
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    lua_State* L = lua.state();
    auto truth = [&](const char* code) {
        const int rc = luaL_dostring(L, code);
        REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        const bool value = lua_toboolean(L, -1);
        lua_settop(L, 0);
        return value;
    };
    CHECK(truth("return hs.CanReuseItemRecord(hs.Item)"));
    CHECK(truth("return hs.CanReuseItemRecord(hs.UI.inventory.Item)"));
    CHECK(truth("return hs.UI.inventory.Item == hs.Item"));
    CHECK_FALSE(truth("return hs.CanReuseItemRecord(hs.Money)"));
    auto classes_of = [&](const char* code) {
        paint::Recording recording;
        const int rc = luaL_dostring(L, code);
        CHECK_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        lua_settop(L, 0);
        return recording.classes();
    };
    // (pcall: the class is recorded as the call starts, whatever it makes of its arguments)
    CHECK(classes_of("pcall(hs.Item, 0)") == (paint::kGame | paint::kAreaOther)); // no hit points or chat
    CHECK(classes_of("pcall(hs.UI.character.Money)") == (paint::kGame | paint::kAreaOther));
    CHECK(classes_of("pcall(hs.Label, 1)") == (paint::kGame | paint::kMotion | paint::kAreaDefault));
    CHECK(classes_of("pcall(hs.Gauge, 1)") == (paint::kGame | paint::kAreaDefault)); // the player's HP
    // the cast bar with no cast: Volatile only while one runs
    CHECK(classes_of("pcall(hs.Gauge, 7)") == (paint::kGame | paint::kAreaDefault));
    // an empty slot (a countdown under a minute: Volatile)
    CHECK(classes_of("pcall(hs.UI.buffs.Slot, 0)") == (paint::kGame | paint::kAreaDefault));
    CHECK(classes_of("pcall(hs.ChatText, 1)") == (paint::kGame | paint::kAreaChat)); // the chat alone
    CHECK(classes_of("pcall(hs.ChatInfo, 1)") == (paint::kGame | paint::kAreaChat)); // a window's font, channel
    CHECK(classes_of("pcall(hs.ChatFontFace, 1)") == (paint::kGame | paint::kAreaChat)); // and the chat settings
    // A key's request to a chat window bumps Chat as it is made (chat_page_key, request_chat_focus).
    CHECK(classes_of("pcall(hs.ChatPage, 1)") == (paint::kGame | paint::kAreaChat));
    CHECK(classes_of("pcall(hs.ChatTakeFocus, 1)") == (paint::kGame | paint::kAreaChat));
    // The players to reply to: a tell's line (Chat) or another packet (the zone's reset of the social state).
    CHECK(classes_of("pcall(hs.ChatReplyNames)") == (paint::kGame | paint::kAreaChat | paint::kAreaOther));
    CHECK(classes_of("pcall(hs.MapPolicy)") == (paint::kGame | paint::kAreaOther)); // a server plugin's state
    CHECK(classes_of("hs.UI.map.BreadcrumbTrail()") == (paint::kGame | paint::kAreaOther));
    CHECK((classes_of("hs.MapBreadcrumbTrail(true)") & paint::kEffect) != 0);
    CHECK(classes_of("hs.UI.map.BreadcrumbTrail(true)") == (paint::kGame | paint::kAreaOther));
    CHECK(classes_of("pcall(hs.ServerManagementView, 0, 0)") == (paint::kGame | paint::kAreaOther));
    CHECK(classes_of("pcall(hs.ZoneName, true)") == (paint::kGame | paint::kAreaOther)); // zoning
    CHECK(classes_of("pcall(hs.MapZoneShown)") == (paint::kGame | paint::kAreaOther));
    CHECK(classes_of("pcall(hs.FindOpen)") == (paint::kGame | paint::kAreaOther)); // (a change: an Effect)
    CHECK(classes_of("pcall(hs.DrawMinimap, 0, 0, 10, 100)") ==
          (paint::kGame | paint::kMotion | paint::kSpawnMotion | paint::kAreaDefault)); // every spawn's place
    CHECK(classes_of("pcall(hs.ListRow, 'TrackingWnd', 'TRW_TrackingList', 0)") ==
          (paint::kGame | paint::kMotion | paint::kSpawnMotion | paint::kAreaDefault)); // (the Tracking list's distances)
    CHECK(classes_of("pcall(hs.GameTime)") == (paint::kGame | paint::kAreaOther));
    // Mixed reads keep each one's areas.
    CHECK(classes_of("pcall(hs.ChatText, 1); pcall(hs.Item, 0)") == (paint::kGame | paint::kAreaChat | paint::kAreaOther));
    const auto ui_before = core::ui_revision::get(Source::Ui);
    CHECK((classes_of("hs.ShowWindow('InventoryWindow', true)") & paint::kEffect) != 0);
    CHECK(core::ui_revision::get(Source::Ui) > ui_before);
}

#include "mock_server/harness.h"

TEST_CASE("Kept windows: the Chat Window Manager keeps its stable view and allocates only when it changes") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    test::ScratchDir scratch("chat_window_manager_replay");
    const auto scripts = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ui::ChatView chat;
    app::UiHost host;
    host.game = &rig.game;
    host.conn = &rig.conn;
    host.chat = &chat;
    host.in_game = host.ui_ready = true;
    app::UiApi api(host);
    ui::lua::LuaUi lua(scripts, scratch.path() / "ui.txt");
    lua.set_entry_scripts({"chat_window_manager.lua"});
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    lua.set_paint_listener([&](std::string_view window, bool kept) { api.window_painted(window, kept); });
    api.load_layout(scratch.path() / "defaults.ini", scratch.path() / "UI_Test_Server.ini", {});
    const auto frame = [&](bool replay) {
        ImGui::GetIO().DisplaySize = ImVec2(1600, 900);
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        api.begin_frame();
        ImGui::NewFrame();
        lua.set_paint_cache(true, replay);
        lua.frame();
        ImGui::Render();
        lua.after_render();
    };
    for (int i = 0; i < 5; ++i) frame(false);
    auto before = lua.allocated_bytes();
    for (int i = 0; i < 32; ++i) frame(false);
    const auto closed_bytes = lua.allocated_bytes() - before;
    CHECK(closed_bytes < 32 * 128);
    api.show("ChatWindowManagerWindow", true);
    for (int i = 0; i < 5; ++i) frame(false);
    const auto* manager = ImGui::FindWindowByName("Chat Window Manager###chat-window-manager");
    REQUIRE(manager);
    REQUIRE(manager->Active);
    REQUIRE(lua.load_status().errors.empty());
    before = lua.allocated_bytes();
    for (int i = 0; i < 32; ++i) frame(false);
    const auto open_bytes = lua.allocated_bytes() - before;
    MESSAGE("Chat Window Manager, Lua bytes/draw (closed " << closed_bytes / 32 << ", open " << open_bytes / 32 << ")");
    CHECK(open_bytes < 32 * 512);
    frame(true);
    CHECK(lua.volatile_windows().empty());
    CHECK(lua.paint_stats().kept == 1);
    CHECK(manager->SkipRefresh);

    api.show("ChatWindowManagerWindow", false);
    frame(false);
    REQUIRE(lua.set_setting("test.page.ChatWindowManagerWindow", "Windows"));
    REQUIRE(app::chat_tabs::new_tab(1, "Social") != 0);
    api.show("ChatWindowManagerWindow", true);
    for (int i = 0; i < 5; ++i) frame(false);
    REQUIRE(manager->Active);
    REQUIRE(lua.load_status().errors.empty());
    before = lua.allocated_bytes();
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 128; ++i) frame(false);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    const auto window_bytes = lua.allocated_bytes() - before;
    MESSAGE("Chat window settings with two tabs: " << window_bytes / 128 << " Lua bytes/draw, "
            << std::chrono::duration<double, std::micro>(elapsed).count() / 128 << " us/frame");
    CHECK(window_bytes < 128 * 512);
    frame(true);
    CHECK(lua.volatile_windows().empty());
    CHECK(lua.paint_stats().kept == 1);
    CHECK(manager->SkipRefresh);
}

TEST_CASE("Kept windows: passive Gauge observers preserve replay and explicitly publish Lua state") {
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    ReplayRig view(R"(
        local register = hs.UI.hooks.Register
        local method = "character.Gauge"
        observations, published = 0, 0
        assert(register(method, "before", function(...)
            assert(select("#", ...) == 1)
            observations = observations + 1
            if pending then
                pending, published = false, 1
                ui.Invalidate()
            end
        end, {passive=true}))
        assert(register(method, "after", function(...)
            assert(select("#", ...) == 2)
            observations = observations + 1
        end, {passive=true}))
        ui.window("Gauge", function() hs.UI.character.Gauge(1) end)
        ui.window("Sibling", function()
            siblings = (siblings or 0) + 1
            observed = published
        end)
    )");
    app::UiApi api(host);
    view.lua->add_ui_api([&](lua_State* L) { api.register_functions(L); });
    view.frame(false);
    REQUIRE(view.lua->load_status().errors.empty());
    REQUIRE(view.global("observations") == 2);
    for (int i = 0; i < 20; ++i) view.frame(true);
    CHECK(view.global("observations") == 2);
    CHECK(view.global("siblings") == 1);
    core::ui_revision::bump(Source::Vitals);
    view.frame(true);
    CHECK(view.global("observations") == 4);
    CHECK(view.global("siblings") == 1);
    REQUIRE(luaL_dostring(view.lua->state(), "pending = true") == LUA_OK);
    core::ui_revision::bump(Source::Vitals);
    view.frame(true);
    CHECK(view.global("observed") == 1);
    CHECK(view.global("siblings") == 2);
    const auto before = view.lua->allocated_bytes();
    REQUIRE(luaL_dostring(view.lua->state(), "for i=1,100 do hs.Gauge(1) end") == LUA_OK);
    const auto bytes = view.lua->allocated_bytes() - before;
    MESSAGE("Gauge with matched passive before and after hooks, Lua bytes per call " << bytes / 100);
    CHECK(bytes < 100 * 5000);
    CHECK(view.global("observations") == 206);
    // The default callback can publish shared state without an explicit invalidation.
    REQUIRE(view.lua->run_for_test("", R"(
        return hs.UI.hooks.Register("character.Gauge", "before", function() published = 2 end) ~= nil
    )") == "true");
    view.frame(true);
    CHECK(view.global("observed") == 2);
    const auto draws = view.global("siblings");
    view.frame(true);
    CHECK(view.global("siblings") > draws);
}

TEST_CASE("Kept windows: a second draw function cannot replay its predecessor") {
    ReplayRig rig(R"(
        ui.window("Switch", function() previous = (previous or 0) + 1 end)
    )");
    rig.frame(false);
    rig.frame(true);
    REQUIRE(rig.global("previous") == 1);
    REQUIRE(luaL_dostring(rig.lua->state(), R"(
        ui.window("Switch", function() replacement = (replacement or 0) + 1 end)
    )") == LUA_OK);
    rig.frame(true);
    CHECK(rig.global("replacement") == 1);
    rig.frame(true);
    CHECK(rig.global("replacement") == 1);
}

TEST_CASE("Kept windows: air and item marks wake hidden readers without input") {
    // The Keep and Sell marks are saved; a scratch folder keeps one run's marks out of the next.
    test::ScratchDir files("hud_window_replay_marks");
    auto options = test::quick_options();
    options.servers_dir = files.path() / "servers";
    test::Rig rig(test::MockConfig::standard(), std::move(options));
    REQUIRE(rig.to_zone());
    app::UiHost host;
    host.conn = &rig.conn;
    host.in_game = host.ui_ready = true;
    host.air = host.max_air = 100;
    ReplayRig view(R"(
        local items = hs.UI.inventory
        ui.window("Sell", function()
            sell = items.ItemSellMarked(1234) and 1 or 0
            count = #items.SellMarkedItems()
            keep = items.ItemKept(1234) and 1 or 0
            _, _, revision = items.ItemsRevision()
        end)
        ui.window("Air", function()
            air = hs.UI.windows.Shown("BreathWindow") and 1 or 0
        end)
    )");
    app::UiApi api(host);
    view.lua->add_ui_api([&](lua_State* L) { api.register_functions(L); });
    auto frame = [&](bool replay = true) {
        api.begin_frame();
        view.frame(replay);
        REQUIRE(view.lua->load_status().errors.empty());
    };
    frame(false);
    frame();
    REQUIRE(view.lua->paint_stats().kept == 2);
    REQUIRE(view.global("sell") == 0);
    REQUIRE(view.global("air") == 0);
    const auto initial = view.global("revision");
    lua_State* L = view.lua->state();
    REQUIRE(luaL_dostring(L, "hs.SetItemSellMarked(1234,'Test',true)") == LUA_OK);
    frame();
    CHECK(view.global("sell") == 1);
    CHECK(view.global("count") == 1);
    CHECK(view.global("revision") > initial);
    REQUIRE(luaL_dostring(L, "hs.UI.inventory.SetItemsSellMarked({{id=1234,name='Test'}},true)") == LUA_OK);
    frame();
    CHECK(view.lua->paint_stats().kept == 2); // unchanged marks
    REQUIRE(luaL_dostring(L, "hs.UI.inventory.SetItemsKept({{id=1234,name='Test'}},true)") == LUA_OK);
    frame();
    CHECK(view.global("keep") == 1);
    CHECK(view.global("sell") == 0);
    CHECK(view.global("count") == 0);
    host.air = 99;
    frame();
    CHECK(view.global("air") == 1);
    host.air = 98;
    frame();
    CHECK(view.lua->paint_stats().kept == 2); // no visibility edge
    host.air = 100;
    frame();
    CHECK(view.global("air") == 0);
}

TEST_CASE("Kept windows: the shipped packs' kept windows match a live draw of the same state") {
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        test::Rig rig;
        REQUIRE(rig.to_zone());
        test::ScratchDir scratch("hud_window_replay_pack");
        const auto scripts = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> context(ImGui::CreateContext(), ImGui::DestroyContext);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        app::UiHost host;
        host.game = &rig.game;
        host.conn = &rig.conn;
        host.in_game = host.ui_ready = true;
        game::HotButtonStore hot_buttons; // (the hot bars draw their buttons: empty ones)
        host.hot_buttons = &hot_buttons;
        app::UiApi api(host);
        ui::lua::LuaUi lua(scripts, scratch.path() / "ui.txt");
        lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
        lua.set_paint_listener([&](std::string_view window, bool kept) { api.window_painted(window, kept); });
        api.load_layout(scratch.path() / "defaults.ini", scratch.path() / "UI_Test_Server.ini", {});
        api.show("InventoryWindow", true);
        api.show("HotButtonWnd", true); // (the first hot bar: kept while no button on it has a cool-down running)
        const auto frame = [&](bool replay) {
            ImGui::GetIO().DisplaySize = ImVec2(1600, 900);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            api.begin_frame();
            ImGui::NewFrame();
            lua.set_paint_cache(true, replay);
            lua.frame();
            ImGui::Render();
            lua.after_render();
        };
        for (int i = 0; i < 4; ++i) frame(false); // warmed: layouts settled, every window measured
        frame(true);
        const bool needed = lua.paint_needed(std::chrono::steady_clock::now());
        // The ImGui windows kept on this refresh, as ImGui drew them.
        struct Kept {
            std::string name;
            ImVector<ImDrawVert> vertices;
            ImVector<ImDrawIdx> indices;
        };
        std::vector<Kept> kept;
        for (ImGuiWindow* w : GImGui->Windows)
            if (w->SkipRefresh && w->Active) kept.push_back({w->Name, w->DrawList->VtxBuffer, w->DrawList->IdxBuffer});
        const auto stats = lua.paint_stats();
        std::map<std::string, int> reasons;
        for (const auto& [window, call] : lua.volatile_windows()) {
            ++reasons[window + ": " + call];
            CHECK_MESSAGE(!window.starts_with("Hotbuttons"), window << " drawn every time for " << call);
        }
        for (const auto& [window, call] : lua.volatile_windows(true)) {
            ++reasons["(frame) " + window + ": " + call];
            if (std::string_view(pack) == "gamepad" && (window == "Training" || window == "Barter Buyer" ||
                window == "HUD Compass" || window == "Hot Bar 1"))
                CHECK_MESSAGE(call != "GetFrameCount", window << " must not redraw just to refresh shared settings");
        }
        std::string why;
        for (const auto& [call, count] : reasons) why += " " + call + " x" + std::to_string(count);
        MESSAGE(std::string(pack) << ": " << stats.kept << " Lua windows kept, " << stats.live << " drawn; "
                                  << kept.size() << " ImGui windows kept; a routine refresh "
                                  << (needed ? "is" : "is not") << " needed; drawn every time for:" << why);
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        const bool gamepad = std::string_view(pack) == "gamepad";
        const char* expected = gamepad ? "HUD Player" : "###modern.HotButtonWnd";
        const auto* visible = ImGui::FindWindowByName(expected);
        REQUIRE_MESSAGE(visible, expected);
        CHECK_MESSAGE((visible->Active && visible->SkipRefresh), expected << " must be kept at idle: " << why);
        REQUIRE_FALSE(kept.empty());
        // The same state drawn live gives the same vertices.
        frame(false);
        for (const Kept& k : kept) {
            INFO(k.name);
            const ImGuiWindow* w = ImGui::FindWindowByName(k.name.c_str());
            REQUIRE(w != nullptr);
            CHECK(w->DrawList->VtxBuffer.Size == k.vertices.Size);
            CHECK(w->DrawList->IdxBuffer.Size == k.indices.Size);
            if (w->DrawList->IdxBuffer.Size == k.indices.Size && k.indices.Size > 0)
                CHECK(std::memcmp(w->DrawList->IdxBuffer.Data, k.indices.Data,
                                  sizeof(ImDrawIdx) * static_cast<std::size_t>(k.indices.Size)) == 0);
            // Not with no vertices: both buffers are then null, and memcmp on null is undefined even for 0 bytes.
            if (w->DrawList->VtxBuffer.Size == k.vertices.Size && k.vertices.Size > 0)
                CHECK(std::memcmp(w->DrawList->VtxBuffer.Data, k.vertices.Data,
                                  sizeof(ImDrawVert) * static_cast<std::size_t>(k.vertices.Size)) == 0);
        }
        // What a key, or the right or left button over the world, draws again (the windows that read it).
        auto names = [](const std::vector<std::string>& v) {
            std::string s;
            for (const auto& n : v) s += " " + n;
            return s;
        };
        MESSAGE(std::string(pack) << ": windows reading vitals:" << names(lua.windows_reading(paint::kAreaVitals)));
        const auto keys = lua.windows_reading(paint::kKeys), right = lua.windows_reading(paint::kMouseRight),
                   left = lua.windows_reading(paint::kMouseLeft);
        MESSAGE(std::string(pack) << ": read the keys:" << names(keys) << "; the right button:" << names(right)
                                  << "; the left button:" << names(left));
        CHECK(right.size() < 10); // (turning the camera with the right button draws these, not the HUD)
        if (std::string_view(pack) == "modern") {
            // Every chat slot reads the chat windows, not only the one whose draw filled the list the others are given
            // (ui.FrameShared): a tell that opens a new group draws its slot on the next refresh.
            const auto chat = lua.windows_reading(paint::kAreaChat);
            for (int slot = 1; slot <= 32; ++slot) {
                const std::string name = "Chat " + std::to_string(slot);
                CHECK_MESSAGE(std::find(chat.begin(), chat.end(), name) != chat.end(), name << " does not read the chat");
            }
        }
        // What each game area draws again (core/ui_revision.h): a refresh after its bump against one after none.
        frame(true);
        std::string woken;
        for (const auto& [source, name] : {std::pair{Source::Animation, "animation"}, std::pair{Source::Chat, "chat"},
                                           std::pair{Source::Vitals, "vitals"}, std::pair{Source::SpawnHp, "spawn hp"},
                                           std::pair{Source::Game, "other"}}) {
            frame(true);
            const std::size_t idle = lua.paint_stats().live;
            core::ui_revision::bump(source);
            frame(true);
            const std::size_t live = lua.paint_stats().live;
            if (gamepad && source == Source::Vitals) CHECK_FALSE(visible->SkipRefresh);
            woken += std::string(" ") + name + " +" + std::to_string(live > idle ? live - idle : 0);
            if (source == Source::Animation) CHECK(live == idle); // no window reads a spawn's animation
            // A chat line, or a fight's hit point and mana updates, draw again a few windows, not the HUD (206 in
            // modern; about 16 read the points when this was written).
            if (source != Source::Game) CHECK(live - std::min(live, idle) < 40);
        }
        MESSAGE(std::string(pack) << ": windows drawn again by one bump of each game area:" << woken);
    }
}

#include "mq_test_world.h"

TEST_CASE("UI target identity follows the selection, actor incarnation and zone, independent of display names") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& world = rig.conn.world_for_test();
    for (std::uint32_t id : {55u, 77u}) {
        auto& spawn = world.spawns[id];
        spawn.id = id;
        spawn.incarnation = id;
        spawn.name = id == 55 ? "a_rat01" : "a_rat02";
        spawn.is_npc = true;
    }
    app::UiHost host;
    host.conn = &rig.conn;
    host.in_game = host.ui_ready = true;
    ReplayRig view("");
    app::UiApi api(host);
    view.lua->add_ui_api([&](lua_State* L) { api.register_functions(L); });
    lua_State* L = view.lua->state();
    auto check = [&](const char* script) {
        const int status = luaL_dostring(L, script);
        REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
    };
    rig.conn.set_target(55);
    rig.conn.receive_zone_packet_for_test(net::encode(net::AggroTargetInfo{55, 55}));
    check("assert(select(2, hs.TargetIdentity()) == false)");
    net::AggroUpdate update;
    update.entries = {{net::kAggroPlayer, 0}}; // an explicit zero is a valid reading
    rig.conn.receive_zone_packet_for_test(net::encode(update));
    game::mechanics::CharacterSheet sheet;
    game::mechanics::GameTables tables;
    game::mechanics::Character character(sheet, tables, [&](std::uint32_t id) { return rig.conn.spell_table().get(id); });
    host.character = &character;
    sheet.expansions = 0;
    check("assert(select(2, hs.TargetIdentity()) == false)");
    sheet.expansions = 0x40000;
    check(R"(
        first, match, context, incarnation = hs.UI.session.TargetIdentity()
        assert(type(first)=='string' and type(context)=='string' and type(incarnation)=='string' and match)
        assert(hs.TargetIdentity()==first)
        display = hs.Label(28)
    )");
    rig.conn.set_target(77);
    rig.conn.receive_zone_packet_for_test(net::encode(net::AggroTargetInfo{55, 77}));
    check(R"(
        second, match, zone, other = hs.TargetIdentity()
        assert(display==hs.Label(28) and first~=second and not match and zone==context and other~=incarnation)
    )");
    // The server only sends changed percentages. Retargeting under a stable lock needs no new update.
    rig.conn.set_target(55);
    rig.conn.receive_zone_packet_for_test(net::encode(net::AggroTargetInfo{55, 55}));
    check("assert(select(2, hs.TargetIdentity()))");
    rig.conn.set_target(77);
    rig.conn.receive_zone_packet_for_test(net::encode(net::AggroTargetInfo{55, 77}));
    rig.conn.receive_zone_packet_for_test(net::encode(net::AggroTargetInfo{0, 77}));
    check("assert(select(2, hs.TargetIdentity()) == false)");
    rig.conn.receive_zone_packet_for_test(net::encode(update));
    check("assert(select(2, hs.TargetIdentity()))");
    rig.conn.set_target(55);
    rig.conn.set_target(77);
    check("again = hs.TargetIdentity(); assert(again~=second)");
    ++world.spawns[77].incarnation;
    check("replacement, _, _, current = hs.TargetIdentity(); assert(replacement~=again and current~=other)");
    REQUIRE(world.player());
    ++world.spawns.at(world.player_id).incarnation;
    check("local new, _, here = hs.TargetIdentity(); assert(new~=replacement and here~=context)");
    rig.conn.set_target(0);
    check("assert(hs.TargetIdentity()==nil)");
    host.in_game = false;
    rig.conn.set_target(55);
    check("assert(hs.TargetIdentity()==nil)");
}

// A stock window a Lua window draws in its place stays replaced while that window is kept: the client's own C++
// window (group_ui.cpp's, when ui::lua::replaces is false) never shows beside the kept one.
TEST_CASE("Kept windows: a kept window's stock window stays replaced (no C++ fallback beside it)") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& group = net::GameConnectionTestAccess::group(rig.conn);
    group.active = true;
    group.slots[0].name = "Leader";
    group.slots[1].name = "Member";
    test::ScratchDir scratch("hud_window_replay_group");
    const auto scripts = fs::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    app::UiHost host;
    host.game = &rig.game;
    host.conn = &rig.conn;
    host.in_game = host.ui_ready = true;
    app::UiApi api(host);
    ui::lua::LuaUi lua(scripts, scratch.path() / "ui.txt");
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    lua.set_paint_listener([&](std::string_view window, bool kept) { api.window_painted(window, kept); });
    api.load_layout(scratch.path() / "defaults.ini", scratch.path() / "UI_Test_Server.ini", {});
    api.show("GroupWindow", true);
    const auto frame = [&](bool replay) {
        ImGui::GetIO().DisplaySize = ImVec2(1600, 900);
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        api.begin_frame();
        ImGui::NewFrame();
        lua.set_paint_cache(true, replay);
        lua.frame();
        ImGui::Render();
        lua.after_render();
    };
    for (int i = 0; i < 4; ++i) frame(false);
    REQUIRE(api.replaces("GroupWindow"));
    std::size_t kept = 0;
    for (int i = 0; i < 12; ++i) {
        frame(true);
        kept += lua.paint_stats().kept;
        INFO("refresh " << i);
        CHECK(api.replaces("GroupWindow"));
    }
    CHECK(kept > 0);
    const ImGuiWindow* group_window = nullptr;
    for (ImGuiWindow* w : GImGui->Windows)
        if (std::string_view(w->Name).find("GroupWindow") != std::string_view::npos && w->Active) group_window = w;
    MESSAGE("group window " << (group_window ? group_window->Name : "(none)") << ", kept "
                            << (group_window && group_window->SkipRefresh ? "yes" : "no"));
}

// Another window asking for the same screen (the EQ menu asks for the windows it toggles) does not take the screen
// from the kept window that draws it: when the asker stops asking, the screen stays replaced while the drawer is kept.
TEST_CASE("Kept windows: a screen stays replaced by its kept drawer when another window stops asking for it") {
    test::ScratchDir scratch("hud_window_replay_askers");
    fs::create_directories(scratch.path() / "ui");
    std::ofstream(scratch.path() / "ui" / "windows.lua") << R"(
ui.window("Drawer", function()
    drawer_draws = (drawer_draws or 0) + 1
    if not hs.WindowShown("GroupWindow") then end
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Drawer")
    ui.Text("group")
    ui.End()
end)
ui.window("Asker", function()
    ui.GetTime() -- drawn on every refresh
    if asking then hs.WindowShown("GroupWindow") end
end)
)";
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = ImVec2(1280, 800);
    app::UiHost host;
    host.ui_ready = true;
    app::UiApi api(host);
    ui::lua::LuaUi lua(scratch.path() / "ui", scratch.path() / "settings.txt");
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    lua.set_paint_listener([&](std::string_view window, bool kept) { api.window_painted(window, kept); });
    lua_State* L = lua.state();
    const auto frame = [&](bool replay) {
        io.DeltaTime = 1.0f / 60.0f;
        api.begin_frame();
        ImGui::NewFrame();
        lua.set_paint_cache(true, replay);
        lua.frame(true);
        ImGui::Render();
        lua.after_render();
    };
    REQUIRE(luaL_dostring(L, "asking = true") == LUA_OK);
    frame(false);
    frame(false);
    frame(true); // the drawer kept; the asker asked last
    REQUIRE(luaL_dostring(L, "asking = false") == LUA_OK);
    for (int i = 0; i < 6; ++i) {
        frame(true);
        INFO("refresh " << i);
        CHECK(api.replaces("GroupWindow"));
    }
    lua_getglobal(L, "drawer_draws");
    CHECK(lua_tointeger(L, -1) == 2); // kept all along
    lua_pop(L, 1);
}

// A live draw replaces its window's claims, an empty set included: a window that stops replacing a stock window, or
// stops publishing a managed frame's rect, does not have the old claim renewed while it is kept afterwards.
TEST_CASE("Kept windows: a live draw that stops claiming a screen or a managed rect drops it while kept") {
    test::ScratchDir scratch("hud_window_replay_claims");
    fs::create_directories(scratch.path() / "ui");
    std::ofstream(scratch.path() / "ui" / "windows.lua") << R"(
ui.window("Claimer", function()
    claimer_draws = (claimer_draws or 0) + 1
    if claiming then
        hs.WindowShown("GroupWindow")
        ui.managed_frame_publish_rect('Player', 10, 10, 200, 100)
    end
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Claimer")
    ui.Text("claims")
    ui.End()
end)
ui.window("Reader", function()
    ui.GetTime() -- drawn on every refresh
    rect_seen = ui.managed_frame_rect('Player') ~= nil
end)
)";
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = ImVec2(1280, 800);
    app::UiHost host;
    host.ui_ready = true;
    app::UiApi api(host);
    ui::lua::LuaUi lua(scratch.path() / "ui", scratch.path() / "settings.txt");
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    lua.set_paint_listener([&](std::string_view window, bool kept) { api.window_painted(window, kept); });
    lua_State* L = lua.state();
    const auto frame = [&](bool replay) {
        io.DeltaTime = 1.0f / 60.0f;
        api.begin_frame();
        ImGui::NewFrame();
        lua.set_paint_cache(true, replay);
        lua.frame(true);
        ImGui::Render();
        lua.after_render();
    };
    const auto global = [&](const char* name) {
        lua_getglobal(L, name);
        const lua_Integer value = lua_isboolean(L, -1) ? lua_toboolean(L, -1) : lua_tointeger(L, -1);
        lua_pop(L, 1);
        return value;
    };
    REQUIRE(luaL_dostring(L, "claiming = true") == LUA_OK);
    frame(false);
    frame(false);
    for (int i = 0; i < 4; ++i) frame(true); // kept: the claims renewed
    CHECK(api.replaces("GroupWindow"));
    CHECK(global("rect_seen") == 1);
    REQUIRE(luaL_dostring(L, "claiming = false") == LUA_OK);
    const lua_Integer draws = global("claimer_draws");
    frame(false); // a live draw that claims nothing
    REQUIRE(global("claimer_draws") == draws + 1);
    for (int i = 0; i < 6; ++i) frame(true);
    CHECK(global("claimer_draws") == draws + 1); // kept all along
    CHECK_FALSE(api.replaces("GroupWindow"));
    CHECK(global("rect_seen") == 0);
}

TEST_CASE("Kept windows: frame sharing expires scalar and object keys even when there are no more readers") {
    ReplayRig view(R"(
        weak = setmetatable({}, {__mode="v"})
        builds = 0
        local function build() builds = builds + 1; return {} end
        ui.window("Share", function()
            if builds > 0 then return end
            assert(not pcall(ui.FrameShared, "failed", function() error("bad build") end))
            weak[1] = ui.FrameShared("failed", build)
            for i = 1, 100 do
                local key = {}
                weak[4*i] = key
                weak[4*i+1] = ui.FrameShared(key, build)
                weak[4*i+2] = ui.FrameShared(i, build)
                weak[4*i+3] = ui.FrameShared("key"..i, build)
                assert(weak[4*i+1] == ui.FrameShared(key, build))
            end
        end)
    )");
    view.frame(false);
    REQUIRE(view.global("builds") == 301);
    auto* L = view.lua->state();
    lua_gc(L, LUA_GCCOLLECT);
    REQUIRE(luaL_dostring(L, "assert(weak[1] and weak[4] and weak[5] and weak[6] and weak[7])") == LUA_OK);
    view.frame(true);
    view.frame(true);
    lua_gc(L, LUA_GCCOLLECT);
    CHECK(luaL_dostring(L, "assert(next(weak)==nil)") == LUA_OK);
}

// A value one window builds and others are given (ui.FrameShared) carries what the build read: a window given it is
// kept only while that is unchanged, as the window that built it is, and a timed redraw the build asked for reaches it.
TEST_CASE("Kept windows: a value shared in a frame carries its reads to every window given it") {
    test::ScratchDir scratch("hud_window_replay_shared");
    fs::create_directories(scratch.path() / "ui");
    std::ofstream(scratch.path() / "ui" / "windows.lua") << R"(
local KEY, TIMED = {}, {}
local function read() builds = (builds or 0) + 1 return hs.WindowShown("GroupWindow") end
local function timed() ui.RedrawIn(0) return 1 end
local function draw(name)
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin(name)
    ui.Text(tostring(ui.FrameShared(KEY, read)))
    if blinking then ui.Text(tostring(ui.FrameShared(TIMED, timed))) end
    ui.End()
end
ui.window("First", function() first_draws = (first_draws or 0) + 1 draw("First") end)
ui.window("Second", function() second_draws = (second_draws or 0) + 1 draw("Second") end)
)";
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = ImVec2(1280, 800);
    app::UiHost host;
    host.ui_ready = true;
    app::UiApi api(host);
    ui::lua::LuaUi lua(scratch.path() / "ui", scratch.path() / "settings.txt");
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    lua_State* L = lua.state();
    const auto frame = [&](bool replay) {
        io.DeltaTime = 1.0f / 60.0f;
        api.begin_frame();
        ImGui::NewFrame();
        lua.set_paint_cache(true, replay);
        lua.frame(true);
        ImGui::Render();
        lua.after_render();
    };
    const auto global = [&](const char* name) {
        lua_getglobal(L, name);
        const lua_Integer value = lua_tointeger(L, -1);
        lua_pop(L, 1);
        return value;
    };
    frame(false);
    frame(false);
    CHECK(global("builds") == 2); // once a frame, for both windows
    for (int i = 0; i < 3; ++i) frame(true);
    const lua_Integer first = global("first_draws"), second = global("second_draws");
    CHECK(first == 2); // both kept
    CHECK(second == 2);
    CHECK(lua.windows_reading(paint::kAreaOther).size() == 2); // the second window too, given the first's value
    core::ui_revision::bump(core::ui_revision::Source::Game);
    frame(true);
    CHECK(global("first_draws") == first + 1);
    CHECK(global("second_draws") == second + 1); // what it was given changed: drawn
    CHECK(global("builds") == 3);
    // A timed redraw asked by the build (ui.RedrawIn) is the second window's too.
    REQUIRE(luaL_dostring(L, "blinking = true") == LUA_OK);
    frame(false);
    for (int i = 0; i < 3; ++i) {
        const lua_Integer before = global("second_draws");
        frame(true);
        INFO("refresh " << i);
        CHECK(global("second_draws") == before + 1);
    }
}

// A request to a chat window made from a key or a menu bumps the chat area as it is made, so a chat window a cached HUD
// keeps draws and takes it on the next refresh (hs.ChatPage and hs.ChatTakeFocus are chat reads).
TEST_CASE("Kept windows: a chat key's request draws the chat windows") {
    const auto before = core::ui_revision::get(Source::Chat);
    app::chat_page_key(1);
    CHECK(core::ui_revision::get(Source::Chat) > before);
    const auto paged = core::ui_revision::get(Source::Chat);
    app::request_chat_focus("");
    CHECK(core::ui_revision::get(Source::Chat) > paged);
    app::forget_chat_requests(); // (no chat window here takes them: not for the next test's)
}

// Buff countdowns are drawn again on the clock's whole seconds (quarter seconds under a minute), not each buff's own:
// a tray of buffs wakes a cached HUD once a second, not once per buff.
TEST_CASE("Kept windows: buff countdowns share the clock's seconds") {
    using namespace std::chrono_literals;
    const auto at = std::chrono::steady_clock::time_point{} + 100s + 300ms;
    CHECK(app::buff_redraw_in(125'400, at) == 700ms); // two buffs with other seconds: the same next redraw
    CHECK(app::buff_redraw_in(3'600'999, at) == 700ms);
    CHECK(app::buff_redraw_in(59'999, at) == 200ms); // under a minute: the next quarter second
    CHECK(app::buff_redraw_in(0, at + 200ms) == 250ms); // (on a quarter second: the next one)
}

// The packets narrowed to the spawn they are about (GameConnection::handle_zone): another spawn's step, gear or
// appearance wakes only the readers of every spawn's place (the minimap, a list); the player's, its target's, its
// pet's or a group member's also the windows that show them.
TEST_CASE("Kept windows: another spawn's step, gear or appearance wakes only the maps and lists") {
    using Access = net::GameConnectionTestAccess;
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& world = Access::world(rig.conn);
    const std::uint32_t me = world.player_id;
    REQUIRE(me != 0);
    constexpr std::uint16_t kOther = 900, kTarget = 901;
    for (std::uint16_t id : {kOther, kTarget}) {
        game::Spawn s;
        s.id = id;
        s.name = id == kOther ? "a_rat00" : "a_bat00";
        world.spawns[id] = s;
    }
    world.target_id = kTarget;
    auto revisions = [] {
        return std::array<std::uint64_t, 3>{core::ui_revision::get(Source::Game), core::ui_revision::get(Source::Motion),
                                            core::ui_revision::get(Source::SpawnMotion)};
    };
    auto step = [&](std::uint16_t id) {
        net::SpawnPositionUpdate u;
        u.spawn_id = id;
        Access::handle_zone(rig.conn, net::encode(u));
    };
    auto before = revisions();
    step(kOther);
    auto after = revisions();
    CHECK(after[0] == before[0]);
    CHECK(after[1] == before[1]); // another spawn's step: not the windows' distances
    CHECK(after[2] > before[2]);  // the minimap's
    before = after;
    step(kTarget);
    after = revisions();
    CHECK(after[1] > before[1]); // the target's: its distance, a spell's range
    before = after;
    net::WearChange wear;
    wear.spawn_id = kOther;
    Access::handle_zone(rig.conn, net::encode(wear));
    CHECK(revisions() == before); // another's gear: no HUD window shows it
    net::SpawnAppearance sit{kOther, 14, 110};
    Access::handle_zone(rig.conn, net::encode(sit));
    after = revisions();
    CHECK(after[0] == before[0]); // another's stand state: the maps and lists only
    CHECK(after[2] > before[2]);
    before = after;
    sit.spawn_id = kTarget;
    Access::handle_zone(rig.conn, net::encode(sit));
    CHECK(revisions()[0] > before[0]); // the target's: every area
    before = revisions();
    // A charm: the appearance that makes another spawn the player's pet wakes the windows that show the pet, though
    // the spawn was nobody's the HUD shows when the packet came.
    net::SpawnAppearance charm{kOther, net::kAppearancePet, me};
    Access::handle_zone(rig.conn, net::encode(charm));
    CHECK(revisions()[0] > before[0]);
}

// The client's own ticks (GameConnection::passage_of_time) change what the HUD shows with no packet: a stun timing
// out wakes the windows, not only the safety redraw.
TEST_CASE("Kept windows: a stun ending on the client's tick wakes the HUD") {
    using Access = net::GameConnectionTestAccess;
    test::Rig rig;
    REQUIRE(rig.to_zone());
    ByteWriter w;
    w.le<std::uint32_t>(1);
    Access::handle_zone(rig.conn, net::AppPacket(net::to_wire(net::Op::Stun), w.take()));
    REQUIRE(rig.conn.stunned());
    const auto before = core::ui_revision::get(Source::Game);
    Access::update_spells_at(rig.conn, net::GameConnection::now_ms() + 5000);
    CHECK_FALSE(rig.conn.stunned());
    CHECK(core::ui_revision::get(Source::Game) > before);
}

// ui.Seconds keeps the window and draws it again at the next whole second: a count in seconds is not left to the
// safety redraw (kMaxReplayAge, 3 to 5 s).
TEST_CASE("Kept windows: a window reading ui.Seconds draws again at the next second") {
    ReplayRig rig(R"(
ui.window("Seconds", function()
    seconds_draws = (seconds_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 150)
    ui.Begin("Seconds")
    ui.Text(tostring(ui.Seconds()))
    ui.End()
end)
)");
    rig.frame(false);
    rig.frame(false);
    rig.frame(true);
    const auto now = std::chrono::steady_clock::now();
    CHECK_FALSE(rig.lua->paint_needed(now)); // kept until then
    CHECK(rig.lua->paint_needed(now + std::chrono::milliseconds(1001)));
}

// A label that counts down with the clock (the task request timer, the combat timer, the tribute times) changes with
// no revision: it asks to be drawn again on the clock's next second, not after the safety redraw.
TEST_CASE("Kept windows: a countdown label asks for its next second") {
    using Access = net::GameConnectionTestAccess;
    test::Rig rig;
    REQUIRE(rig.to_zone());
    app::UiHost host;
    host.conn = &rig.conn;
    host.in_game = true;
    Access::tasks(rig.conn).request_timer_until_ms = net::GameConnection::now_ms() + 90'500;
    const auto before = std::chrono::steady_clock::now();
    {
        paint::Recording rec;
        CHECK(app::ui_label(host, 132).text == "01:31");
        CHECK(rec.redraw_at() <= before + std::chrono::milliseconds(1001));
    }
    Access::tasks(rig.conn).request_timer_until_ms = 0;
    {
        paint::Recording rec;
        CHECK(app::ui_label(host, 132).text == "00:00");
        CHECK(rec.redraw_at() == std::chrono::steady_clock::time_point::max()); // nothing left to count
    }
}

// A window calling a plugin's function (hs.Plugin(...).state()) registered with opts.keep: its answer is kept for that
// long, then asked again, and a mouse over the window draws it live.
TEST_CASE("Kept windows: a plugin's answer with opts.keep is kept for that long, then asked again") {
    int calls = 0;
    plugin::UiBridge bridge;
    bridge.add_function("probe", "state", [&calls](const std::vector<plugin::UiValue>&) {
        return plugin::UiValue::integer(++calls);
    }, plugin::UiBridge::Kind::Script, 0.25);
    app::UiHost host;
    host.plugin_ui = &bridge;
    app::UiApi api(host); // the tracked hs table (register_functions), as the client's
    ReplayRig rig(R"(
ui.window("Kept", function()
    kept_draws = (kept_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Kept")
    ui.Text(tostring(hs.Plugin("probe").state()))
    ui.End()
end)
)");
    rig.lua->add_ui_api([&](lua_State* L) { api.register_functions(L); });
    const auto t0 = std::chrono::steady_clock::now();
    rig.frame(false);
    const auto t1 = std::chrono::steady_clock::now();
    rig.frame(true);
    CHECK(calls == 1);
    CHECK(rig.global("kept_draws") == 1);
    CHECK(rig.lua->volatile_windows().empty());
    CHECK_FALSE(rig.lua->paint_needed(t0 + std::chrono::milliseconds(200))); // kept until its keep
    CHECK(rig.lua->paint_needed(t1 + std::chrono::milliseconds(250)));       // asked again then
    rig.frame(true, ImVec2(50, 50)); // the mouse is over it: drawn live, not kept
    CHECK(calls == 2);
    CHECK(rig.global("kept_draws") == 2);
}

// Without opts.keep a plugin's answer is noted Volatile: the window draws on every refresh, as before.
TEST_CASE("Kept windows: a plugin's answer without opts.keep is drawn on every refresh") {
    int calls = 0;
    plugin::UiBridge bridge;
    bridge.add_function("probe", "state", [&calls](const std::vector<plugin::UiValue>&) {
        return plugin::UiValue::integer(++calls);
    }, plugin::UiBridge::Kind::Script);
    app::UiHost host;
    host.plugin_ui = &bridge;
    app::UiApi api(host);
    ReplayRig rig(R"(
ui.window("Plain", function()
    plain_draws = (plain_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Plain")
    ui.Text(tostring(hs.Plugin("probe").state()))
    ui.End()
end)
)");
    rig.lua->add_ui_api([&](lua_State* L) { api.register_functions(L); });
    rig.frame(false);
    rig.frame(true);
    rig.frame(true);
    CHECK(calls == 3);
    CHECK(rig.global("plain_draws") == 3);
    const auto volatile_windows = rig.lua->volatile_windows();
    REQUIRE(volatile_windows.size() == 1);
    CHECK(volatile_windows[0].first == "Plain");
}

// hs.Plugin(...) is nil for a plugin that is not there: a window asking for it draws on every refresh until one is.
TEST_CASE("Kept windows: a window asking for a plugin that is not there draws on every refresh") {
    plugin::UiBridge bridge;
    app::UiHost host;
    host.plugin_ui = &bridge;
    app::UiApi api(host);
    ReplayRig rig(R"(
ui.window("Missing", function()
    missing_draws = (missing_draws or 0) + 1
    ui.SetNextWindowPos(10, 10)
    ui.SetNextWindowSize(200, 100)
    ui.Begin("Missing")
    ui.Text(tostring(hs.Plugin("nobody") ~= nil))
    ui.End()
end)
)");
    rig.lua->add_ui_api([&](lua_State* L) { api.register_functions(L); });
    rig.frame(false);
    rig.frame(true);
    rig.frame(true);
    CHECK(rig.global("missing_draws") == 3);
    const auto volatile_windows = rig.lua->volatile_windows();
    REQUIRE(volatile_windows.size() == 1);
    CHECK(volatile_windows[0].first == "Missing");
}
