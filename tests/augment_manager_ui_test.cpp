#include <doctest/doctest.h>

#include <thread>

#include "app/lua_ui_augment_manager.h"
#include "core/frame_sections.h"
#include "mq_test_world.h"
#include "ui_pack_session.h"

TEST_CASE("UI packs: pin an augment, check the move list and discard the plan on inventory change") {
    for (const std::string pack : {"modern", "gamepad"}) {
        INFO(pack);
        test::ScratchDir scratch("augment_manager_ui");
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack, fs::copy_options::recursive);
        std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        Session s(dir, pack);
        s.lua.set_entry_scripts({"augmentmanager.lua"});
        using Access = net::GameConnectionTestAccess;
        Access::state(s.conn) = net::ConnectionState::InZone;
        Access::profile(s.conn).emplace().class_ = 1;
        auto& inventory = Access::inventory(s.conn);
        net::Item plate;
        plate.id = 101;
        plate.name = "Test Plate";
        plate.item_type = 10;
        plate.classes = plate.races = plate.equip_slots = 0xffff'ffffu;
        plate.aug_sockets[0] = {7, 1, 0};
        const auto chest = net::ItemSlot::possessions(net::kSlotChest);
        const auto pack1 = net::ItemSlot::possessions(net::kSlotGeneral1);
        REQUIRE(inventory.put(chest, plate));
        net::Item stone;
        stone.id = 102;
        stone.name = "Test Prism";
        stone.item_type = 54;
        stone.aug_type = 1u << 6;
        stone.classes = stone.races = stone.equip_slots = 0xffff'ffffu;
        stone.ac = 25;
        REQUIRE(inventory.put(pack1, stone));
        const auto before = inventory.revision();
        auto* L = s.lua.state();
        const auto run = [&](const char* code) {
            INFO(code);
            const int rc = luaL_dostring(L, code);
            REQUIRE_MESSAGE(rc == LUA_OK, (rc == LUA_OK ? "" : lua_tostring(L, -1)));
        };
        const auto measure = [&](std::string_view phase) {
            constexpr int draws = 32;
            constexpr std::string_view name = "Lua window Augment Manager";
            s.frames(8);
            core::frame_sections::take();
            core::frame_sections::take_bytes();
            s.frames(draws);
            std::size_t bytes = 0;
            float ms = 0;
            bool drawn = false;
            for (const auto& entry : core::frame_sections::take_bytes()) {
                if (entry.first == name) {
                    drawn = true;
                    bytes = entry.second;
                }
            }
            for (const auto& entry : core::frame_sections::take())
                if (entry.first == name) ms = entry.second;
            REQUIRE(drawn);
            MESSAGE(pack << " Augment Manager " << std::string(phase) << ": " << bytes / draws << " Lua bytes/draw, "
                         << ms / draws << " ms/draw");
            CHECK(bytes < draws * 1024);
        };
        // Session::frames syncs hs.UI to these instrumented bindings before each
        // frame. Keep the native planner and its asynchronous completion.
        run(R"lua(
            local button, draw = ui.InvisibleButton, ui.DrawText
            local items, matches, plan = hs.AugmentItems, hs.AugmentMatches, hs.AugmentPlan
            reads, searches, calls, text = 0, 0, 0, {}
            hs.AugmentItems = function(...) reads = reads + 1 return items(...) end
            hs.AugmentMatches = function(...) searches = searches + 1 return matches(...) end
            hs.AugmentPlan = function(rev, goal, bank, mode, pins)
                calls, pin = calls + 1, pins[1]
                answer = plan(rev, goal, bank, mode, pins)
                return answer
            end
            ui.InvisibleButton = function(id, ...)
                local pressed = button(id, ...)
                if id == click then
                    if skip then skip = nil else click = nil return true end
                end
                return pressed
            end
            ui.DrawText = function(x, y, r, g, b, a, label, ...)
                text[label] = x
                return draw(x, y, r, g, b, a, label, ...)
            end
        )lua");
        measure("closed");
        run("assert(reads == 0 and searches == 0 and calls == 0)");
        s.api.show("AugmentManagerWnd", true);
        measure("finder");
        run("assert(reads == 1 and searches == 1 and calls == 0 and text['Test Prism']); click = '##pin'");
        const auto await_plan = [&] {
            run("answer = nil");
            s.frames(2);
            for (int pass = 0; pass < 500; ++pass) {
                lua_getglobal(L, "answer");
                const bool ready = lua_istable(L, -1);
                lua_pop(L, 1);
                if (ready) return;
                std::this_thread::yield();
                s.frames(1);
            }
            FAIL("Augment plan did not complete");
        };
        await_plan();
        measure("plan");
        run(R"lua(
            assert(answer and answer.valid and pin == 1 and answer.proposed[1] == 1)
            assert(answer.after[1] - answer.before[1] == 25 and #answer.steps == 1)
            assert(text['Move checklist'])
            completed, text = calls, {}
        )lua");
        const auto toggle = pack == "modern" ? "click = '##movesToggle'" : "click = '##steps'";
        run(toggle);
        measure("checklist");
        run("assert(not click and text['Insert Test Prism'] and calls == completed and reads == 1)");
        // Skip the socket row and mark the first move complete.
        run("click, skip, text = '##row', true, {}");
        s.frames(2);
        run("assert(not click and text['1 / 1 done']); text = {}");
        CHECK(inventory.revision() == before);
        REQUIRE(inventory.take(pack1).has_value());
        measure("previous checklist");
        run(R"lua(
            assert(reads == 2 and calls == completed and text['Previous move checklist'])
            assert(text['Insert Test Prism'] and text['1 / 1 done'] and text['Recalculate plan'])
            click, skip, text = '##row', true, {}
        )lua");
        s.frames(2);
        run("assert(not click and text['0 / 1 done']); text = {}");
        run(toggle);
        await_plan();
        run("assert(calls > completed and pin == nil and #answer.steps == 0)");
        REQUIRE(inventory.put(pack1, stone));
        await_plan();
        run(toggle);
        s.frames(2);
        run("assert(not click and text['Insert Test Prism']); text = {}");
        REQUIRE(inventory.take(pack1).has_value());
        s.frames(2);
        run("assert(text['Previous move checklist']); text = {}");
        Access::character(s.conn) = "AnotherPlayer";
        s.frames(2);
        run("assert(not text['Previous move checklist'] and not text['Insert Test Prism'])");
        // The item display can also show a trade slot. It is not an owned target.
        const net::ItemSlot trade{net::kInvTrade, 0, -1, -1, 0, 0};
        REQUIRE(inventory.put(trade, plate));
        CHECK_FALSE(app::can_find_augments(s.host, *inventory.at(trade), 0));
        CHECK(app::can_find_augments(s.host, *inventory.at(chest), 0));

        // Two units from one bank stack need one withdrawal and two single-unit inserts.
        const net::ItemSlot bank{net::kInvBank, 0, -1, -1, 0, 0};
        auto stack = stone;
        stack.stack_count = 3;
        stack.max_stack = 20;
        auto helmet = plate;
        helmet.name = "Test Helmet";
        const auto head = net::ItemSlot::possessions(net::kSlotHead);
        REQUIRE(inventory.put(head, helmet));
        REQUIRE(inventory.put(bank, stack));
        Access::set_bank_live(s.conn, true);
        await_plan();
        run(R"lua(
            local snapshot = hs.AugmentItems()
            local matches, counts = hs.AugmentMatches(snapshot.revision, 1)
            assert(#matches == 1 and counts[1] == 3 and counts[2] == 3)
            assert(snapshot.augments[1].quantity == 3)
            assert(answer.valid and answer.withdrawals == 1 and #answer.steps == 3)
            assert(answer.steps[1].label == 'Withdraw 2 × Test Prism')
            assert(answer.steps[2].label == 'Insert one Test Prism')
            assert(answer.steps[3].label == 'Insert one Test Prism')
        )lua");
        CHECK(inventory.at(bank)->stack_count == 3);
        REQUIRE(inventory.take(bank).has_value());
        REQUIRE(inventory.take(head).has_value());
        if (pack == "gamepad") {
            // The second match must stay under the first, to the right of the socket list.
            REQUIRE(inventory.put(pack1, stone));
            stone.id = 103;
            stone.name = "Second Prism";
            stone.ac = 10;
            REQUIRE(inventory.put(net::ItemSlot::possessions(net::kSlotGeneral1 + 1), stone));
            run("click, text = 'Socket finder', {}");
            s.frames(2);
            run(R"lua(
                assert(not click and text['Test Prism'] > text['Test Plate'])
                assert(math.abs(text['Test Prism'] - text['Second Prism']) < 1)
            )lua");
        }
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}
