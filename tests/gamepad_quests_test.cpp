// The gamepad pack's quest pieces: the HUD's quest tracker and the journal's Track toggle, the journal's Shared page
// buttons, the compass marks, and the target's distance (hs.UI.session.TargetDistance) the target panel shows.
#include <doctest/doctest.h>

#include "ui_pack_session.h"

namespace {

// A gamepad pack session in a scratch folder, with `run` for Lua and helpers the cases share.
struct PadPack {
    test::ScratchDir scratch{"gamepad_quests_test"};
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context{nullptr, ImGui::DestroyContext};
    std::unique_ptr<Session> s;

    PadPack() {
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
                 fs::copy_options::recursive);
        context.reset(ImGui::CreateContext());
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        s = std::make_unique<Session>(dir, "gamepad");
        s->display_size = ImVec2(1920.0f, 1080.0f);
    }
    std::string run(const char* code) {
        lua_State* L = s->lua.state();
        const int rc = luaL_dostring(L, code);
        INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
        const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
        lua_settop(L, 0);
        return result;
    }
    void frames(int n) { s->frames(n); }
};

// forced[id]: that button reports a click once; drawn[text]: the texts drawn since `drawn` was last emptied.
constexpr const char* kForcedAndDrawn = R"lua(
forced, drawn = {}, {}
local button, text = ui.InvisibleButton, ui.DrawText
ui.InvisibleButton = function(id, ...)
  local hit = button(id, ...)
  if forced[id] then forced[id] = nil return true end
  return hit
end
ui.DrawText = function(x, y, r, g, b, a, s, ...)
  if type(s) == "string" then drawn[s] = true end
  return text(x, y, r, g, b, a, s, ...)
end
)lua";

// Two active tasks, the second timed, as hs.UI.tasks.List gives them.
constexpr const char* kTasks = R"lua(
taskRevision, selectedTask = 3, 0
tasksRead = 0
taskList = {
  { id = 7, type = 0, title = "Rats in the Cellar", duration = 0, left = 0, done = 1, total = 3, objectives = {
      { text = "Kill a giant rat", count = 2, goal = 5, done = false },
      { separator = true },
      { text = "Hidden step", hidden = true },
      { text = "Talk to the cook", count = 0, goal = 1, done = false },
      { text = "Done step", count = 1, goal = 1, done = true } } },
  { id = 9, type = 0, title = "Speedy Courier", duration = 600, left = 125, done = 0, total = 1, objectives = {
      { text = "Bring the letter", count = 0, goal = 1, done = false } } },
}
hs.TasksRevision = function() return taskRevision, selectedTask end
hs.Tasks = function()
  tasksRead = tasksRead + 1
  local out = { revision = taskRevision, selectedId = selectedTask }
  for i, t in ipairs(taskList) do out[i] = t end
  return out
end
)lua";

} // namespace

TEST_CASE("Gamepad quests: hs.UI.session.TargetDistance is the range checks' distance, nil without a target") {
    PadPack p;
    auto& world = p.s->conn.world_for_test();
    CHECK(p.run("return tostring(hs.UI.Supports('session', 'TargetDistance'))") == "true");
    CHECK(p.run("return tostring(hs.UI.session.TargetDistance())") == "nil"); // no player, no target
    world.player_id = 1;
    world.spawns[1].id = 1;
    world.spawns[1].position = {10.0f, 20.0f, 5.0f};
    CHECK(p.run("return tostring(hs.UI.session.TargetDistance())") == "nil"); // no target
    world.spawns[2].id = 2;
    world.spawns[2].position = {13.0f, 24.0f, 17.0f}; // 3, 4, 12 away: 13
    world.target_id = 2;
    CHECK(p.run("return string.format('%.3f', hs.UI.session.TargetDistance())") == "13.000");
    CHECK(p.run("return string.format('%.3f', hs.TargetDistance())") == "13.000"); // the flat binding
    world.target_id = 99; // a target id with no spawn
    CHECK(p.run("return tostring(hs.UI.session.TargetDistance())") == "nil");
    world.target_id = 2;
    p.s->host.in_game = false;
    CHECK(p.run("return tostring(hs.UI.session.TargetDistance())") == "nil");
}

TEST_CASE("Gamepad quests: the target panel shows the target's distance") {
    PadPack p;
    p.run(kForcedAndDrawn);
    auto& world = p.s->conn.world_for_test();
    world.player_id = 1;
    world.spawns[1].id = 1;
    world.spawns[1].name = "Me";
    world.spawns[2].id = 2;
    world.spawns[2].name = "a_rat";
    world.spawns[2].position = {30.0f, 40.0f, 0.0f};
    world.target_id = 2;
    p.run(R"lua(
local shown = hs.WindowShown
hs.WindowShown = function(w) if w == "TargetWindow" then return true end return shown(w) end
hs.Gauge = function(t) if t == 6 then return 1, "a rat", 100 end return 0, "", 0 end
)lua");
    p.frames(2);
    p.run("drawn = {}");
    p.frames(1);
    CHECK(p.run("return tostring(drawn['50 ft'] == true)") == "true");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("Gamepad quests: the HUD tracker shows the tracked tasks and reads the list only on a new revision") {
    PadPack p;
    p.run(kForcedAndDrawn);
    p.run(kTasks);
    p.run("hs.WindowShown = function() return false end"); // no other window in the way
    p.frames(2);
    CHECK(ImGui::FindWindowByName("HUD Quest Tracker") == nullptr); // nothing tracked: no panel
    p.run("ui.SetSetting('tasks.tracked.7', '1') ui.SetSetting('tasks.tracked.9', '1')");
    p.run("drawn = {}");
    p.frames(2);
    auto* tracker = ImGui::FindWindowByName("HUD Quest Tracker");
    REQUIRE(tracker != nullptr);
    CHECK(tracker->Active);
    CHECK(p.run("return tostring(drawn['Rats in the Cellar'] == true)") == "true");
    CHECK(p.run("return tostring(drawn['1/3'] == true)") == "true");
    CHECK(p.run("return tostring(drawn['Kill a giant rat'] == true and drawn['2/5'] == true)") == "true");
    CHECK(p.run("return tostring(drawn['Talk to the cook'] == true)") == "true");
    // hidden and finished objectives are left out
    CHECK(p.run("return tostring(drawn['Hidden step'] == nil and drawn['Done step'] == nil)") == "true");
    // (125 s left when it was read; a second may have passed since)
    CHECK(p.run("return tostring(drawn['Speedy Courier'] == true and (drawn['2m 05s left'] or drawn['2m 04s left']) == true)") == "true");
    // the same revision: the list is not read again
    const std::string reads = p.run("return tostring(tasksRead)");
    p.frames(5);
    CHECK(p.run("return tostring(tasksRead)") == reads);
    // a new revision is read once
    p.run("taskRevision = 4");
    p.frames(3);
    CHECK(p.run("return tostring(tasksRead)") == std::to_string(std::stoi(reads) + 1));
    // a tracked task that leaves the list (done) drops its flag; the other stays
    p.run("table.remove(taskList, 1) taskRevision = 5");
    p.frames(3);
    CHECK(p.run("return tostring(ui.GetSetting('tasks.tracked.7') ~= '1')") == "true");
    CHECK(p.run("return ui.GetSetting('tasks.tracked.9') or ''") == "1");
    // untracked: the panel goes
    p.run("ui.SetSetting('tasks.tracked.9', '0')");
    p.frames(2);
    tracker = ImGui::FindWindowByName("HUD Quest Tracker");
    CHECK((tracker == nullptr || !tracker->Active));
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("Gamepad quests: the journal's Track button tracks the selected task and stops") {
    PadPack p;
    p.run(kForcedAndDrawn);
    p.run(kTasks);
    p.run(R"lua(
selectedTask = 7
local shown, info, row = hs.WindowShown, hs.ListInfo, hs.ListRow
hs.WindowShown = function(w) if w == "TaskWnd" then return true end return shown(w) end
hs.ListInfo = function(w, c)
  if w == "TaskWnd" and c == "TASK_TaskList" then return 1, 0, 0 end
  if w == "TaskWnd" then return 0, 0, -1 end
  return info(w, c)
end
hs.ListRow = function(w, c, r)
  if w == "TaskWnd" and c == "TASK_TaskList" and r == 0 then return { "", "Rats in the Cellar", "Unlimited" } end
  if w == "TaskWnd" then return nil end
  return row(w, c, r)
end
)lua");
    p.frames(4);
    REQUIRE(ImGui::FindWindowByName("Quest Journal") != nullptr);
    p.run("forced['##tasktrack'] = true");
    p.frames(2);
    CHECK(p.run("return ui.GetSetting('tasks.tracked.7') or ''") == "1");
    p.frames(2);
    REQUIRE(ImGui::FindWindowByName("HUD Quest Tracker") != nullptr);
    p.run("forced['##tasktrack'] = true");
    p.frames(2);
    CHECK(p.run("return tostring(ui.GetSetting('tasks.tracked.7') ~= '1')") == "true");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("Gamepad quests: the journal marks each tracked task's row, read again only on a new revision") {
    PadPack p;
    p.run(kForcedAndDrawn);
    p.run(kTasks);
    p.run(R"lua(
selectedTask = 7
local shown, info, row = hs.WindowShown, hs.ListInfo, hs.ListRow
journalRows = { { "", "Rats in the Cellar", "Unlimited" }, { "", "Speedy Courier", "0:02:05" } }
hs.WindowShown = function(w) if w == "TaskWnd" then return true end return shown(w) end
hs.ListInfo = function(w, c)
  if w == "TaskWnd" and c == "TASK_TaskList" then return #journalRows, 0, 0 end
  if w == "TaskWnd" then return 0, 0, -1 end
  return info(w, c)
end
hs.ListRow = function(w, c, r)
  if w == "TaskWnd" and c == "TASK_TaskList" then return journalRows[r + 1] end
  if w == "TaskWnd" then return nil end
  return row(w, c, r)
end
)lua");
    p.frames(4);
    REQUIRE(ImGui::FindWindowByName("Quest Journal") != nullptr);
    p.run("drawn = {}");
    p.frames(1);
    CHECK(p.run("return tostring(drawn['Tracked'] == nil)") == "true"); // nothing tracked
    // the other row (not the selected one) by its title's task id
    p.run("ui.SetSetting('tasks.tracked.9', '1')");
    p.run("drawn = {}");
    p.frames(1);
    CHECK(p.run("return tostring(drawn['Tracked'] == true)") == "true");
    // the list is read once a revision, not each frame
    const std::string reads = p.run("return tostring(tasksRead)");
    p.frames(5);
    CHECK(p.run("return tostring(tasksRead)") == reads);
    // the selected row by the selection's id
    p.run("ui.SetSetting('tasks.tracked.9', '0') ui.SetSetting('tasks.tracked.7', '1')");
    p.run("drawn = {}");
    p.frames(1);
    CHECK(p.run("return tostring(drawn['Tracked'] == true)") == "true");
    p.run("ui.SetSetting('tasks.tracked.7', '0')");
    // two tasks with one title: their rows are not told apart, so neither unselected row is marked
    p.run(R"lua(
taskList[3] = { id = 11, type = 0, title = "Speedy Courier", duration = 0, left = 0, done = 0, total = 0, objectives = {} }
journalRows[3] = { "", "Speedy Courier", "Unlimited" }
taskRevision = 4
ui.SetSetting('tasks.tracked.9', '1')
)lua");
    p.frames(2);
    p.run("drawn = {}");
    p.frames(1);
    CHECK(p.run("return tostring(drawn['Tracked'] == nil)") == "true");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("Gamepad quests: Objectives HUD shows tracked achievements even with no tracked quests") {
    PadPack p;
    p.run(kForcedAndDrawn);
    p.run(kTasks);
    p.run(R"lua(
hs.WindowShown = function() return false end
achievementReads, achievementRevision = 0, "1"
achievementRow = {
  id = 7, name = "Explorer", catalog_token = "20", definition_index = 2, status = "Open",
  done = 1, total = 2, objective_total = 2,
  objectives = {{ text = "Explore the ruins", count = "1", goal = "4" }},
}
ruins = achievementRow.objectives[1]
local complete = { text = "Cross the bridge", done = true }
hs.AchievementTracked = function(ids, revision, expanded)
  assert(#ids == 1 and ids[1] == 7, "expected only the pinned achievement ID")
  achievementReads = achievementReads + 1
  if revision == achievementRevision then return achievementRevision end
  local objectives = {}
  if expanded and expanded[7] then
    objectives = {complete, ruins}
    for i = 3, achievementRow.total do objectives[i] = { text = "Landmark " .. i, done = true } end
  elseif not ruins.done then
    objectives[1] = ruins
  end
  achievementRow.objectives = objectives
  return achievementRevision, {achievementRow}
end
)lua");
    p.frames(2);
    CHECK(p.run("return tostring(achievementReads)") == "0");
    CHECK(ImGui::FindWindowByName("HUD Quest Tracker") == nullptr);
    p.run("ui.SetSetting('achievements.tracked', '7'); drawn = {}");
    p.frames(2);
    const auto* tracker = ImGui::FindWindowByName("HUD Quest Tracker");
    REQUIRE(tracker != nullptr);
    CHECK(tracker->Active);
    CHECK((tracker->Flags & ImGuiWindowFlags_NoInputs) == ImGuiWindowFlags_NoInputs);
    CHECK(p.run(R"lua(return tostring(drawn.OBJECTIVES and drawn.ACHIEVEMENTS and not drawn.QUESTS
        and drawn.Explorer and drawn['1/2'] and drawn['Explore the ruins'] and drawn['1/4']
        and drawn['Show all (2)'] and not drawn['Done  Cross the bridge']))lua") == "true");

    // The parent stays click-through. A pointer click in the achievement child expands without a server update.
    REQUIRE(tracker->DC.ChildWindows.Size == 1);
    auto* list = tracker->DC.ChildWindows[0];
    CHECK((list->Flags & ImGuiWindowFlags_NoNav) == ImGuiWindowFlags_NoNav);
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(list->Pos.x + 40, list->Pos.y + 72);
    p.frames(1);
    io.AddMouseButtonEvent(0, true);
    p.frames(1);
    io.AddMouseButtonEvent(0, false);
    p.frames(1);
    p.run("drawn = {}");
    p.frames(2);
    CHECK(p.run("return tostring(drawn['Show fewer'] and drawn['Done  Cross the bridge'] and drawn['Explore the ruins'])") == "true");

    p.run("ui.SetSetting('tasks.tracked.7', '1'); drawn = {}");
    p.frames(2);
    CHECK(p.run("return tostring(drawn.QUESTS and drawn.ACHIEVEMENTS and drawn['Rats in the Cellar'] and drawn.Explorer)") == "true");
    p.run(R"lua(
achievementRevision = '2'
ruins.count = '3'
achievementRow.total, achievementRow.objective_total, achievementRow.done = 100, 100, 99
drawn = {}
)lua");
    p.frames(2);
    CHECK(p.run("return tostring(drawn['3/4'] and not drawn['1/4'] and not drawn['Done  Landmark 100'])") == "true");
    CHECK(tracker->Size.y <= 590);
    REQUIRE(list->ScrollMax.y > 0);
    ImGui::SetScrollY(list, list->ScrollMax.y);
    p.run("drawn = {}");
    p.frames(2);
    CHECK(p.run("return tostring(drawn['Done  Landmark 100'] and not drawn['Explore the ruins'] and drawn['Rats in the Cellar'])") == "true");
    ImGui::SetScrollY(list, 0);
    p.run("forced['##allachievement7'] = true");
    p.frames(2);
    p.run("drawn = {}");
    p.frames(1);
    CHECK(p.run("return tostring(drawn['Show all (100)'] and drawn['Explore the ruins'] and not drawn['Done  Cross the bridge'])") == "true");

    p.run("achievementRevision = '2a'; ruins.done = true; achievementRow.done = 100; drawn = {}");
    p.frames(2);
    CHECK(p.run("return tostring(drawn.Explorer and not drawn['Explore the ruins'] and drawn['Show all (100)'])") == "true");

    p.run("achievementRevision = '3'; achievementRow.status = 'Completed'; drawn = {}");
    p.frames(2);
    CHECK(p.run("return tostring(not drawn.Explorer and drawn['Rats in the Cellar'] and (ui.GetSetting('achievements.tracked') or '') == '')") == "true");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("Gamepad quests: the Shared page adds, removes, promotes and invites through the stock buttons") {
    PadPack p;
    p.run(kForcedAndDrawn);
    p.run(R"lua(
padPress, clicks, submitted, memberSel = nil, {}, {}, -1
hs.gamepad = {
  connected = function() return true end,
  type = function() return 'xbox' end,
  mode = function() return 'menu' end,
  set_mode = function() return 'menu' end,
  pressed = function(b) return b == padPress end,
  down = function(b) return b == padPress end,
  released = function() return false end,
  axis = function() return 0 end,
  glyph = function(b) return string.upper(b) end,
  takes_b = function() end,
  request_focus = function(window) ui.SetWindowFocus(window) end,
}
journalShown = false
local members = { "Bob", "Cid" }
local shown, info, row, state, childShown, click = hs.WindowShown, hs.ListInfo, hs.ListRow, hs.ChildState,
  hs.ChildShown, hs.ClickChild
hs.WindowShown = function(w) if w == "TaskWnd" then return journalShown end return shown(w) end
hs.ListInfo = function(w, c)
  if w == "TaskWnd" and c == "STASK_MemberList" then return #members, 0, memberSel end
  if w == "TaskWnd" then return 0, 0, -1 end
  return info(w, c)
end
hs.ListRow = function(w, c, r)
  if w == "TaskWnd" and c == "STASK_MemberList" then
    local n = members[r + 1]
    return n and { n, r == 0 and "Leader" or "", "" } or nil
  end
  if w == "TaskWnd" then return nil end
  return row(w, c, r)
end
hs.ListClick = function(w, c, r) if w == "TaskWnd" and c == "STASK_MemberList" then memberSel = r end return true end
hs.ChildState = function(w, id, ...)
  if w == "TaskWnd" and id:match("^STASK_") then return true end
  return state(w, id, ...)
end
hs.ChildShown = function(w, id, ...)
  if w == "TaskWnd" and id == "STASK_RemoveEveryoneButton" then return true end
  return childShown(w, id, ...)
end
hs.ClickChild = function(w, id, b)
  if w == "TaskWnd" then clicks[#clicks + 1] = id return true end
  return click(w, id, b)
end
hs.ChatWindows = function() return { { slot = 3 } } end
hs.ChatSubmit = function(slot, line) submitted[#submitted + 1] = slot .. ":" .. line end
)lua");
    p.frames(240); // the pack takes the pad's focus for a window only from 3 seconds after zoning in
    p.run("journalShown = true");
    p.frames(30);
    REQUIRE(ImGui::FindWindowByName("Quest Journal") != nullptr);
    p.run("padPress = 'rb'"); // Tasks -> Shared
    p.frames(1);
    p.run("padPress = nil");
    p.frames(3);
    auto last_click = [&] { return p.run("return clicks[#clicks] or ''"); };
    auto press = [&](const char* id) {
        p.run((std::string("forced['") + id + "'] = true").c_str());
        p.frames(3);
    };
    press("##stask1");
    CHECK(last_click() == "STASK_AddPlayerButton");
    press("##stask5");
    CHECK(last_click() == "STASK_InviteRaidButton");
    press("##stask6");
    CHECK(last_click() == "STASK_InviteExpedButton");
    // Remove and Make Leader need a member: with none selected they are off
    p.run("clicks = {}");
    press("##stask3");
    CHECK(last_click().empty());
    p.run("memberSel = 1"); // Cid
    press("##stask3");
    CHECK(last_click() == "STASK_RemovePlayerButton");
    // Make Leader asks first
    p.run("clicks = {}");
    press("##stask4");
    CHECK(last_click().empty());
    press("##confirmyes");
    CHECK(last_click() == "STASK_MakeLeaderButton");
    // Add by Name: the keyboard, then /taskaddplayer with the typed name (shift starts on: a capital)
    press("##stask2");
    for (const char* key : {"##kb4_5", "##kb2_9", "##kb4_5"}) press(key); // b, o, b
    press("##kbok");
    CHECK(p.run("return submitted[#submitted] or ''") == "3:/taskaddplayer Bob");
    // End Shared Task: the stock button
    press("##TaskWnd.STASK_RemoveEveryoneButton");
    CHECK(last_click() == "STASK_RemoveEveryoneButton");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("Gamepad quests: the compass draws its marks") {
    PadPack p;
    p.run(R"lua(
marks, triangles = {}, 0
local tri = ui.DrawTriangleFilled
ui.DrawTriangleFilled = function(...) triangles = triangles + 1 return tri(...) end
local shown = hs.WindowShown
hs.WindowShown = function(w) return w == "CompassWindow" end
hs.CompassStrips = function() return 0, 0, 0, 90 end
hs.CompassMarkers = function() return marks end
)lua");
    p.frames(2);
    p.run("triangles = 0");
    p.frames(1);
    const int base = std::stoi(p.run("return tostring(triangles)"));
    CHECK(base >= 1); // the centre mark
    p.run("marks = { 49, 30 } triangles = 0");
    p.frames(1);
    CHECK(std::stoi(p.run("return tostring(triangles)")) == base + 2);
    REQUIRE(ImGui::FindWindowByName("HUD Compass") != nullptr);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}
