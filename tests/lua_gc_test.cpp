// The UI's Lua collector runs in Lua's generational mode, on its own, once the scripts have loaded, with the
// host's major collections spread over the frames' steps (src/ui/lua/lua_host.cpp collect_garbage).
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string_view>
#include <utility>

#include <imgui.h>
#include <lua.hpp>

#include "core/frame_sections.h"
#include "ui/lua/lua_gc_live.h"
#include "ui/lua/lua_host.h"
#include "scratch_dir.h"

namespace fs = std::filesystem;

TEST_CASE("Lua UI: the generational collector runs on its own and keeps the heap bounded") {
    hailstone::test::ScratchDir scratch("lua_gc_test");
    const fs::path dir = scratch.path() / "pack";
    fs::create_directories(dir);
    // A live table of about 2 MB, and a few hundred KB of garbage each frame, as the shipped windows make.
    std::ofstream(dir / "garbage.lua") << "keep = {}\n"
                                          "for i = 1, 20000 do keep[i] = { i, tostring(i) } end\n"
                                          "ui.window('Garbage', function()\n"
                                          "  local t = {}\n"
                                          "  for i = 1, 3000 do t[i] = { i, 'x' .. i } end\n"
                                          "end)\n";

    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{ImGui::CreateContext(),
                                                                        &ImGui::DestroyContext};
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        hailstone::ui::lua::LuaUi lua(dir, scratch.path() / "ui.txt");
        lua_State* L = lua.state();
        auto frame = [&] {
            ImGui::GetIO().DisplaySize = ImVec2(800, 600);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
        };
        frame(); // loads the script, then collects its loading's garbage and turns the collector generational
        const int live = lua_gc(L, LUA_GCCOUNT);
        CHECK(lua_gc(L, LUA_GCISRUNNING) == 1);
        CHECK(lua_gc(L, LUA_GCGEN) == LUA_GCGEN);
        // Lua's own majors put far past the host's (kGcLuaMajorMul; Lua keeps the percentage in a coded byte, so
        // close to 1000 rather than exactly), and the minor collections at Lua's default.
        CHECK(lua_gc(L, LUA_GCPARAM, LUA_GCPMINORMAJOR, -1) >= 900);
        CHECK(lua_gc(L, LUA_GCPARAM, LUA_GCPMINORMUL, -1) == 20);
        // The host's small step for the major collection (kGcStepBytes, a coded byte: close to 1024).
        CHECK(lua_gc(L, LUA_GCPARAM, LUA_GCPSTEPSIZE, -1) >= 900);
        int most = 0;
        for (int i = 0; i < 400; ++i) {
            frame();
            most = std::max(most, lua_gc(L, LUA_GCCOUNT));
            // A frame ends either outside a cycle (generational, the collector running) or in the middle of one
            // (incremental, stopped between its steps).
            if (lua_gc(L, LUA_GCISRUNNING) == 1) CHECK_FALSE(hailstone::ui::lua::gc_left_generational(L));
        }
        for (int i = 0; i < 400 && hailstone::ui::lua::gc_left_generational(L); ++i) frame();
        // LuaUi::frame begins a major collection at three times the live heap (kGcMajorTrigger) and finishes one at
        // once at five times (kGcCycleHeapMul): the heap stays under that, plus a frame's garbage.
        CHECK(most < live * 5 + 1024);
        CHECK(lua_gc(L, LUA_GCISRUNNING) == 1);
    }
}

TEST_CASE("Lua UI: the host runs its major collections spread over the frames") {
    // Tables kept for 40 frames outlive the minor collections, so only a major one frees them: the old generation
    // grows until LuaUi::frame begins a cycle at three times the live heap, which then runs a LUA_GCSTEP at a time
    // over the frames, the collector stopped between them. Lua's own majors (at eleven times) must never come first;
    // the cycle ends with the switch back to generational mode, and a collector that has left generational mode is
    // put back by the next frame at once. The live table of 40000 entries keeps millions of bytes alive, so that a
    // cycle of the 1 ms a frame steps takes several frames on any machine, not one or two.
    hailstone::test::ScratchDir scratch("lua_gc_major_test");
    const fs::path dir = scratch.path() / "pack";
    fs::create_directories(dir);
    std::ofstream(dir / "old.lua") << "local ring, n = {}, 0\n"
                                      "live = {}\n"
                                      "for i = 1, 40000 do live[i] = { i, tostring(i) } end\n"
                                      "ui.window('Old', function()\n"
                                      "  n = n + 1\n"
                                      "  local t = {}\n"
                                      "  for i = 1, 2000 do t[i] = { i } end\n"
                                      "  ring[n % 40] = t\n"
                                      "end)\n";

    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{ImGui::CreateContext(),
                                                                        &ImGui::DestroyContext};
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        hailstone::ui::lua::LuaUi lua(dir, scratch.path() / "ui.txt");
        lua_State* L = lua.state();
        namespace sections = hailstone::core::frame_sections;
        // Whether this frame ran or ended a cycle (its sections: "Lua GC step", "Lua GC major").
        auto frame = [&] {
            sections::take();
            ImGui::GetIO().DisplaySize = ImVec2(800, 600);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
            bool major = false, step = false;
            for (const auto& [name, ms] : sections::take()) {
                major |= std::string_view(name) == "Lua GC major";
                step |= std::string_view(name) == "Lua GC step";
            }
            return std::pair{major, step};
        };
        frame(); // loads the script and turns the collector generational
        int majors = 0, cycle_frames = 0, longest_cycle = 0, spread_cycles = 0;
        int most = 0, live_kb = 0;
        for (int i = 0; i < 1200; ++i) {
            const auto [major, step] = frame();
            const int kb = lua_gc(L, LUA_GCCOUNT);
            most = std::max(most, kb);
            if (step) ++cycle_frames;
            if (major) {
                ++majors;
                longest_cycle = std::max(longest_cycle, cycle_frames);
                if (cycle_frames > 1) ++spread_cycles;
                cycle_frames = 0;
            }
            // Outside a cycle the collector is generational and running, and gc_live_bytes is the live heap; inside
            // one it is incremental (as LUA_GCINC left it) and stopped between its steps.
            const bool incremental = hailstone::ui::lua::gc_left_generational(L);
            CHECK(lua_gc(L, LUA_GCISRUNNING) == (incremental ? 0 : 1));
            if (!incremental) live_kb = std::max(live_kb, static_cast<int>(hailstone::ui::lua::gc_live_bytes(L) >> 10));
            // At the frame's end the heap is under the safety limit (kGcCycleHeapMul times live), plus a frame's
            // garbage (which the next frame's first step sees).
            CHECK(kb <= 5 * std::max(1, live_kb) + 1024);
        }
        CHECK(majors >= 2);
        CHECK(majors < 200); // (not every frame)
        CHECK(spread_cycles >= 1); // a cycle took more than one frame
        CHECK(longest_cycle > 1);
        // Finish any cycle under way: back in generational mode, running, the live table intact.
        for (int i = 0; i < 400 && hailstone::ui::lua::gc_left_generational(L); ++i) frame();
        REQUIRE_FALSE(hailstone::ui::lua::gc_left_generational(L));
        CHECK(lua_gc(L, LUA_GCISRUNNING) == 1);
        CHECK(lua_gc(L, LUA_GCGEN) == LUA_GCGEN);
        CHECK(lua.run_for_test("", "return #live .. ':' .. live[1][2] .. ':' .. live[40000][1]") ==
              "40000:1:40000");

        // Lua in incremental mode (as after a bad collection of its own): the next frame collects, timed, and puts it
        // back.
        lua_gc(L, LUA_GCINC);
        REQUIRE(hailstone::ui::lua::gc_left_generational(L));
        CHECK(frame().first);
        CHECK_FALSE(hailstone::ui::lua::gc_left_generational(L));

        // Lua shifted to major mode of its own (minormajor reached, lgc.c checkminormajor): put low here so the
        // window's old tables reach it within a frame. The next frame collects, timed, and puts it back in minor mode.
        const int minormajor = lua_gc(L, LUA_GCPARAM, LUA_GCPMINORMAJOR, 1);
        for (int i = 0; i < 400 && !hailstone::ui::lua::gc_left_generational(L); ++i) {
            REQUIRE(luaL_dostring(L, "__hs_gc_keep = __hs_gc_keep or {} "
                                     "for i = 1, 200 do __hs_gc_keep[#__hs_gc_keep + 1] = { i } end") == LUA_OK);
            lua_gc(L, LUA_GCSTEP, std::size_t{0}); // (a minor collection, which makes the kept tables old)
        }
        REQUIRE(hailstone::ui::lua::gc_left_generational(L));
        lua_gc(L, LUA_GCPARAM, LUA_GCPMINORMAJOR, minormajor);
        REQUIRE(luaL_dostring(L, "__hs_gc_keep = nil") == LUA_OK);
        CHECK(frame().first);
        CHECK_FALSE(hailstone::ui::lua::gc_left_generational(L));
    }
}

TEST_CASE("Lua UI: each window's allocations go to its frame section") {
    hailstone::test::ScratchDir scratch("lua_gc_bytes_test");
    const fs::path dir = scratch.path() / "pack";
    fs::create_directories(dir);
    // 'Garbage' makes 3000 small tables a frame (well over 100 KB); 'Quiet' only adds to a number.
    std::ofstream(dir / "garbage.lua") << "ui.window('Garbage', function()\n"
                                          "  local t = {}\n"
                                          "  for i = 1, 3000 do t[i] = { i } end\n"
                                          "end)\n"
                                          "local n = 0\n"
                                          "ui.window('Quiet', function() n = n + 1 end)\n";

    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{ImGui::CreateContext(),
                                                                        &ImGui::DestroyContext};
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        hailstone::ui::lua::LuaUi lua(dir, scratch.path() / "ui.txt");
        auto frame = [&] {
            ImGui::GetIO().DisplaySize = ImVec2(800, 600);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
        };
        frame(); // loads the script
        namespace sections = hailstone::core::frame_sections;
        sections::take();
        sections::take_bytes();
        const std::size_t before = lua.allocated_bytes();
        frame();
        const std::size_t total = lua.allocated_bytes() - before;
        std::size_t garbage = 0, quiet = 0;
        bool saw_quiet = false;
        for (const auto& [name, bytes] : sections::take_bytes()) {
            if (std::string_view(name) == "Lua window Garbage") garbage = bytes;
            if (std::string_view(name) == "Lua window Quiet") {
                quiet = bytes;
                saw_quiet = true;
            }
        }
        sections::take();
        CHECK(garbage > 100 * 1024);
        CHECK(saw_quiet); // listed with 0, not left out
        // Next to nothing: 'Quiet' makes no tables, but what the host does around a window (its draw list, the
        // collector's state when a slice falls in it) is not fixed, so 0 would hold only by luck of order and timing.
        CHECK(quiet < 1024);
        CHECK(total >= garbage);
    }
}

TEST_CASE("Lua UI: the live heap is what the cycle found reachable, not the garbage made while it ran") {
    std::unique_ptr<lua_State, decltype(&lua_close)> state{luaL_newstate(), &lua_close};
    lua_State* L = state.get();
    // Incremental (a new state's mode), in small steps, so a cycle spreads over many (gc_live_bytes in any mode).
    REQUIRE(lua_gc(L, LUA_GCINC) == LUA_GCINC);
    lua_gc(L, LUA_GCPARAM, LUA_GCPSTEPSIZE, 1024);
    lua_gc(L, LUA_GCSTOP);
    // About 2 MB kept.
    REQUIRE(luaL_dostring(L, "keep = {} for i = 1, 20000 do keep[i] = { i, i } end") == LUA_OK);
    lua_gc(L, LUA_GCCOLLECT);
    const std::size_t live = static_cast<std::size_t>(lua_gc(L, LUA_GCCOUNT)) * 1024;
    // A cycle in steps with garbage made between them, as frames make it between slices.
    int cycles = 0;
    for (int i = 0; i < 100000 && cycles == 0; ++i) {
        luaL_dostring(L, "local t = {} for i = 1, 1000 do t[i] = { i } end");
        if (lua_gc(L, LUA_GCSTEP, std::size_t{0})) ++cycles;
    }
    REQUIRE(cycles == 1);
    const std::size_t count = static_cast<std::size_t>(lua_gc(L, LUA_GCCOUNT)) * 1024;
    const std::size_t found = hailstone::ui::lua::gc_live_bytes(L);
    CHECK(count > live + live / 2); // the sweep's garbage is still there
    CHECK(found < live + live / 4);  // and is not counted
    CHECK(found > live / 2);
}

TEST_CASE("Lua UI: a plugin's collectgarbage('step') in mid cycle leaves the cycle whole") {
    // A plugin may ask for a step while the host's spread-out cycle is under way (plugin_collectgarbage); the host
    // reads the collector's state between its steps, so the cycle still ends where it should, back in generational
    // mode with the live data intact.
    hailstone::test::ScratchDir scratch("lua_gc_plugin_step_test");
    const fs::path dir = scratch.path() / "pack";
    fs::create_directories(dir);
    // The window keeps 40 frames of tables before dropping them, so old garbage survives the minor collections and
    // the heap reaches the host's trigger; a live table of about 9 MB makes the cycle take several frames whatever
    // the machine's speed.
    std::ofstream(dir / "garbage.lua") << "keep = {}\n"
                                          "for i = 1, 80000 do keep[i] = { i, tostring(i) } end\n"
                                          "local ring, n = {}, 0\n"
                                          "ui.window('Garbage', function()\n"
                                          "  n = n + 1\n"
                                          "  local t = {}\n"
                                          "  for i = 1, 3000 do t[i] = { i } end\n"
                                          "  ring[n % 40] = t\n"
                                          "end)\n";

    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{ImGui::CreateContext(),
                                                                        &ImGui::DestroyContext};
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        hailstone::ui::lua::LuaUi lua(dir, scratch.path() / "ui.txt");
        lua_State* L = lua.state();
        namespace sections = hailstone::core::frame_sections;
        auto frame = [&] {
            sections::take();
            ImGui::GetIO().DisplaySize = ImVec2(800, 600);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
            bool major = false;
            for (const auto& [name, ms] : sections::take()) major |= std::string_view(name) == "Lua GC major";
            return major;
        };
        frame(); // loads the script and turns the collector generational
        // Frames until a cycle is under way: incremental (LUA_GCINC) and stopped between its steps.
        bool in_cycle = false;
        for (int i = 0; i < 400 && !in_cycle; ++i) {
            frame();
            in_cycle = hailstone::ui::lua::gc_left_generational(L) && lua_gc(L, LUA_GCISRUNNING) == 0;
        }
        REQUIRE(in_cycle);
        // The plugin's step (its own collectgarbage, in its own environment): a boolean, no error.
        const std::string step = lua.run_for_test("plug", "return collectgarbage('step')");
        CHECK((step == "true" || step == "false"));
        CHECK(hailstone::ui::lua::gc_left_generational(L)); // still in its cycle
        // The cycle ends as usual: "Lua GC major" at its end, generational and running again.
        bool ended = false;
        for (int i = 0; i < 400 && !ended; ++i) ended = frame();
        CHECK(ended);
        CHECK_FALSE(hailstone::ui::lua::gc_left_generational(L));
        CHECK(lua_gc(L, LUA_GCISRUNNING) == 1);
        CHECK(lua_gc(L, LUA_GCGEN) == LUA_GCGEN);
        CHECK(lua.run_for_test("", "return #keep .. ':' .. keep[80000][2]") == "80000:80000");
    }
}

TEST_CASE("Lua UI: the anchor keeps the atomic step from freeing the dead head of allgc in one step") {
    // While the cycle waits between its steps, the frames' draws put new (dead by the atomic step) objects at the
    // head of allgc. The atomic step's entersweep sweeps from the head until the first live object (lgc.c
    // sweeptolive): without an anchor at the head that is all the garbage in one step, with one the atomic step
    // frees nothing and the sweep after it frees the garbage in small steps.
    auto heap = [](lua_State* L) {
        return static_cast<std::size_t>(lua_gc(L, LUA_GCCOUNT)) * 1024 +
               static_cast<std::size_t>(lua_gc(L, LUA_GCCOUNTB));
    };
    struct Cycle {
        std::size_t atomic_freed = 0; // what the atomic step freed
        std::size_t sweep_most = 0;   // the most any one sweep step freed
        std::size_t sweep_total = 0;  // what the sweep steps freed together
    };
    auto run = [&](bool anchor) {
        Cycle out;
        std::unique_ptr<lua_State, decltype(&lua_close)> state{luaL_newstate(), &lua_close};
        lua_State* L = state.get();
        REQUIRE(lua_gc(L, LUA_GCINC) == LUA_GCINC);
        lua_gc(L, LUA_GCPARAM, LUA_GCPSTEPSIZE, 1024);
        lua_gc(L, LUA_GCSTOP); // no collector work while the heap is built
        REQUIRE(luaL_dostring(L, "keep = {} for i = 1, 20000 do keep[i] = { i, i } end") == LUA_OK);
        lua_gc(L, LUA_GCCOLLECT);
        // About 1 MB of dead tables, dropped: at the head of allgc, above keep. A chain of small tables (no table
        // with a big array part, whose freeing would release its array with it, in one step of its own).
        REQUIRE(luaL_dostring(L, "local t = nil for i = 1, 20000 do t = { i, t } end") == LUA_OK);
        for (int i = 0; i < 100000; ++i) {
            const auto before_place = hailstone::ui::lua::gc_place(L);
            if (anchor && before_place != hailstone::ui::lua::GcPlace::kSweep) hailstone::ui::lua::gc_anchor(L);
            const std::size_t before = heap(L);
            lua_gc(L, LUA_GCSTEP, std::size_t{0});
            const std::size_t after = heap(L);
            const std::size_t freed = before > after ? before - after : 0;
            const auto place = hailstone::ui::lua::gc_place(L);
            if (before_place == hailstone::ui::lua::GcPlace::kMark && place == hailstone::ui::lua::GcPlace::kSweep) {
                out.atomic_freed = freed;
            } else if (place == hailstone::ui::lua::GcPlace::kSweep) { // (a sweep step)
                out.sweep_most = std::max(out.sweep_most, freed);
                out.sweep_total += freed;
            }
            if (place == hailstone::ui::lua::GcPlace::kPause) break;
        }
        return out;
    };
    const Cycle plain = run(false);
    const Cycle anchored = run(true);
    CHECK(plain.atomic_freed > 512 * 1024);       // the whole dead head in one step
    CHECK(anchored.atomic_freed < 4 * 1024);      // the anchor stopped it at once
    CHECK(anchored.sweep_most < 64 * 1024);       // freed in many small steps after it
    CHECK(anchored.sweep_total > 512 * 1024);     // and all of it freed
}

TEST_CASE("Lua UI: each LUA_GCSTEP of the spread cycle moves the collector on") {
    // lapi.c only takes LUA_GCSTEP's size off the collector's debt, and lgc.c setpause leaves that at 2.5 times the
    // bytes made old at the sweep-all's GCSpause (tens of MB at the host's trigger); a nonzero size would then be
    // idle calls for thousands. The host's call is size zero (one basic step of kGcStepBytes), so the calls to the
    // end of a cycle are bounded by the heap's objects, not by the machine's speed.
    std::unique_ptr<lua_State, decltype(&lua_close)> state{luaL_newstate(), &lua_close};
    lua_State* L = state.get();
    lua_gc(L, LUA_GCGEN); // generational, as the host runs
    lua_gc(L, LUA_GCPARAM, LUA_GCPSTEPSIZE, 1024);
    lua_gc(L, LUA_GCPARAM, LUA_GCPMINORMAJOR, 0); // (no shift to Lua's own majors)
    REQUIRE(luaL_dostring(L, "keep = {} for i = 1, 5000 do keep[i] = { i, i } end") == LUA_OK);
    lua_gc(L, LUA_GCSTEP, std::size_t{0}); // its loading's garbage goes
    // Old garbage made old by minor collections and dropped: the host's old generation at the trigger.
    for (int r = 0; r < 20; ++r) {
        REQUIRE(luaL_dostring(L, "tmp = {} for i = 1, 4000 do tmp[i] = { i } end") == LUA_OK);
        lua_gc(L, LUA_GCSTEP, std::size_t{0});
        lua_gc(L, LUA_GCSTEP, std::size_t{0});
        REQUIRE(luaL_dostring(L, "tmp = nil") == LUA_OK);
    }
    lua_gc(L, LUA_GCINC); // as begin_gc_cycle: the sweep-all, then the mark and sweep
    lua_gc(L, LUA_GCSTOP);
    int pauses = 0, calls = 0;
    for (; calls < 100000 && pauses < 2; ++calls) {
        const bool was = hailstone::ui::lua::gc_place(L) == hailstone::ui::lua::GcPlace::kPause;
        lua_gc(L, LUA_GCSTEP, std::size_t{0}); // the host's call
        if (!was && hailstone::ui::lua::gc_place(L) == hailstone::ui::lua::GcPlace::kPause) ++pauses;
    }
    CHECK(calls < 2000);
    CHECK(pauses == 2);
}
