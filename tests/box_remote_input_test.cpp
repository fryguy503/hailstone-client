// The remote windows' input (app/box_remote_input.h): over a shown box's window the display's mouse goes to the box,
// a press it took keeps the mouse its own until let go, the keys go to it while its windows take them, and the
// display's own windows over it keep theirs; on the box's side the events work its ImGui as a backend's would.
#include <doctest/doctest.h>

#include <cfloat>
#include <cmath>
#include <cstring>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "app/box_remote_input.h"
#include "ui/imgui_layer.h"

using namespace hailstone;
using net::box::UiInputEvent;
using net::box::UiInputType;

namespace {

struct Context {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* ctx = ImGui::CreateContext();
    Context() {
        ImGui::SetCurrentContext(ctx);
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // (the atlas built by NewFrame)
        io.DisplaySize = ImVec2(1280, 800);
        io.DeltaTime = 1.0f / 60.0f;
    }
    ~Context() {
        ImGui::DestroyContext(ctx);
        ImGui::SetCurrentContext(previous);
    }
};

// The box's last frame: the inventory, and a tooltip (which takes no mouse).
ui::RemoteFrame box_frame() {
    ui::RemoteFrame f;
    f.windows = {{1, "Inventory", 100.0f, 100.0f, 200.0f, 200.0f, true}, {2, "##Tooltip_00", 400.0f, 400.0f, 50.0f, 50.0f, false}};
    return f;
}

bool is_pos(const UiInputEvent& e, float x, float y) { return e.type == UiInputType::MousePos && e.x == x && e.y == y; }
bool is_nowhere(const UiInputEvent& e) { return is_pos(e, -FLT_MAX, -FLT_MAX); }
bool is_button(const UiInputEvent& e, std::uint32_t b, bool down) {
    return e.type == UiInputType::MouseButton && e.code == b && e.down == down;
}
bool is_key(const UiInputEvent& e, ImGuiKey key, bool down) {
    return e.type == UiInputType::Key && e.code == static_cast<std::uint32_t>(key) && e.down == down;
}

// The display's queued events of one type, as its own frame would see them.
int queued(ImGuiInputEventType type) {
    int n = 0;
    for (const ImGuiInputEvent& e : GImGui->InputEventsQueue) n += e.Type == type ? 1 : 0;
    return n;
}

} // namespace

TEST_CASE("Box input: over a box window the mouse is the box's, told once; elsewhere it is nowhere to the box") {
    Context display;
    const ui::RemoteFrame frame = box_frame();
    app::BoxInputRouter r;
    ImGuiIO& io = ImGui::GetIO();

    io.AddMousePosEvent(150.0f, 150.0f);
    auto out = r.route(&frame, false);
    REQUIRE(out.size() == 1);
    CHECK(is_pos(out[0], 150.0f, 150.0f));
    CHECK(r.mouse());
    CHECK(r.route(&frame, false).empty()); // (each event once: ImGui keeps them until its frame)
    CHECK(queued(ImGuiInputEventType_MousePos) == 1); // (the display keeps every place)

    // Over the tooltip (no mouse), then off: the box hears "nowhere" once.
    io.AddMousePosEvent(420.0f, 420.0f);
    out = r.route(&frame, false);
    REQUIRE(out.size() == 1);
    CHECK(is_nowhere(out[0]));
    CHECK_FALSE(r.mouse());
    io.AddMousePosEvent(600.0f, 600.0f);
    CHECK(r.route(&frame, false).empty());

    // The wheel: the display's away from the box's windows, the box's (and taken from the display) over them.
    io.AddMouseWheelEvent(0.0f, 1.0f);
    CHECK(r.route(&frame, false).empty());
    io.AddMousePosEvent(150.0f, 150.0f);
    io.AddMouseWheelEvent(0.0f, -1.0f);
    out = r.route(&frame, false);
    REQUIRE(out.size() == 2);
    CHECK(is_pos(out[0], 150.0f, 150.0f));
    CHECK((out[1].type == UiInputType::MouseWheel && out[1].y == -1.0f));
    CHECK(queued(ImGuiInputEventType_MouseWheel) == 1);

    // The box's windows gone (no frame): the box hears "nowhere" with no event of the display's.
    out = r.route(nullptr, false);
    REQUIRE(out.size() == 1);
    CHECK(is_nowhere(out[0]));
    CHECK_FALSE(r.mouse());
}

TEST_CASE("Box input: a press on a box window keeps the mouse the box's until let go; one elsewhere is nowhere to it") {
    Context display;
    const ui::RemoteFrame frame = box_frame();
    app::BoxInputRouter r;
    ImGuiIO& io = ImGui::GetIO();

    io.AddMousePosEvent(150.0f, 150.0f);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    auto out = r.route(&frame, false);
    REQUIRE(out.size() == 2);
    CHECK(is_pos(out[0], 150.0f, 150.0f));
    CHECK(is_button(out[1], 0, true));
    // Dragged off the window: still the box's.
    io.AddMousePosEvent(700.0f, 700.0f);
    out = r.route(&frame, false);
    REQUIRE(out.size() == 1);
    CHECK(is_pos(out[0], 700.0f, 700.0f));
    CHECK(r.mouse());
    // Let go there: the release, then "nowhere".
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    out = r.route(&frame, false);
    REQUIRE(out.size() == 2);
    CHECK(is_button(out[0], 0, false));
    CHECK(is_nowhere(out[1]));
    CHECK_FALSE(r.mouse());

    // Pressed in the world: the box hears the press nowhere (its focus let go); dragged over its window, it still
    // hears nothing of the place until the button is let go.
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
    out = r.route(&frame, false);
    REQUIRE(out.size() == 1);
    CHECK(is_button(out[0], 1, true));
    io.AddMousePosEvent(150.0f, 150.0f);
    CHECK(r.route(&frame, false).empty());
    CHECK_FALSE(r.mouse());
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
    out = r.route(&frame, false);
    REQUIRE(out.size() == 2);
    CHECK(is_button(out[0], 1, false));
    CHECK(is_pos(out[1], 150.0f, 150.0f));
    CHECK(r.mouse());
    // Every press stayed the display's too: over a box window it presses nothing of its own.
    CHECK(queued(ImGuiInputEventType_MouseButton) == 4);
}

TEST_CASE("Box input: the display's own window over a box window keeps the mouse there") {
    Context display;
    const ui::RemoteFrame frame = box_frame();
    for (int i = 0; i < 2; ++i) { // (the display's window drawn: Active between frames)
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(120.0f, 120.0f));
        ImGui::SetNextWindowSize(ImVec2(60.0f, 60.0f));
        ImGui::Begin("Hot Bar");
        ImGui::End();
        ImGui::Render();
    }
    REQUIRE(ui::window_under(140.0f, 140.0f));
    app::BoxInputRouter r;
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(140.0f, 140.0f);
    CHECK(r.route(&frame, false).empty());
    CHECK_FALSE(r.mouse());
    io.AddMousePosEvent(250.0f, 250.0f);
    const auto out = r.route(&frame, false);
    REQUIRE(out.size() == 1);
    CHECK(is_pos(out[0], 250.0f, 250.0f));
    CHECK(r.mouse());
}

TEST_CASE("Box input: a box menu over the display's own window takes the mouse there, hidden from the display") {
    Context display;
    for (int i = 0; i < 2; ++i) { // (the display's chat window drawn: Active between frames)
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(100.0f, 100.0f));
        ImGui::SetNextWindowSize(ImVec2(300.0f, 300.0f));
        ImGui::Begin("Chat");
        ImGui::End();
        ImGui::Render();
    }
    REQUIRE(ui::window_under(150.0f, 150.0f));
    // The box's chat tab menu, drawn over the display's windows (UiWindow::top).
    ui::RemoteFrame frame;
    frame.windows = {{7, "##gamemenu1", 140.0f, 140.0f, 80.0f, 120.0f, true, true}};
    app::BoxInputRouter r;
    ImGuiIO& io = ImGui::GetIO();
    const auto display_pos = [] {
        const ImGuiInputEvent* e = nullptr;
        for (const ImGuiInputEvent& q : GImGui->InputEventsQueue)
            if (q.Type == ImGuiInputEventType_MousePos) e = &q;
        return e ? ImVec2(e->MousePos.PosX, e->MousePos.PosY) : ImVec2(0.0f, 0.0f);
    };

    // On the menu: the box's, and the display's own place is nowhere (its chat window neither hovers nor clicks).
    io.AddMousePosEvent(150.0f, 150.0f);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    auto out = r.route(&frame, false);
    REQUIRE(out.size() == 2);
    CHECK(is_pos(out[0], 150.0f, 150.0f));
    CHECK(is_button(out[1], 0, true));
    CHECK(r.mouse());
    CHECK(display_pos().x == -FLT_MAX);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    (void)r.route(&frame, false);
    CHECK(r.mouse());
    // Off the menu onto the chat window: the display's again, its place its own.
    io.AddMousePosEvent(300.0f, 300.0f);
    out = r.route(&frame, false);
    REQUIRE(out.size() == 1);
    CHECK(is_nowhere(out[0]));
    CHECK_FALSE(r.mouse());
    CHECK(display_pos().x == 300.0f);
    // The menu gone from under a still pointer on it: the display is given its place back with no move.
    io.AddMousePosEvent(150.0f, 150.0f);
    (void)r.route(&frame, false);
    CHECK(display_pos().x == -FLT_MAX);
    ui::RemoteFrame none;
    out = r.route(&none, false);
    REQUIRE(out.size() == 1);
    CHECK(is_nowhere(out[0]));
    CHECK(display_pos().x == 150.0f);
    CHECK(r.route(&none, false).empty()); // (the place it was given is not routed as a move)
    // And one coming under a still pointer hides it again.
    out = r.route(&frame, false);
    REQUIRE(out.size() == 1);
    CHECK(is_pos(out[0], 150.0f, 150.0f));
    CHECK(display_pos().x == -FLT_MAX);
}

TEST_CASE("Box input: keys go to the box while its windows take them; a release goes where its press went") {
    Context display;
    ui::RemoteFrame frame = box_frame();
    app::BoxInputRouter r;
    // Before the box's frame says its windows take the keys, they are the display's.
    CHECK_FALSE(r.take_key(ImGuiKey_A, true));
    CHECK_FALSE(r.take_text('a'));
    frame.keyboard = true;
    (void)r.route(&frame, false);
    CHECK(r.keyboard());
    CHECK(r.take_key(ImGuiKey_B, true));
    CHECK(r.take_text('b'));
    // The modifiers are never taken: both have them, from the display's queue.
    CHECK_FALSE(r.take_key(ImGuiKey_LeftShift, true));
    CHECK_FALSE(r.take_key(ImGuiMod_Shift, true));
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    auto out = r.route(&frame, false);
    REQUIRE(out.size() == 3);
    CHECK(is_key(out[0], ImGuiKey_B, true));
    CHECK((out[1].type == UiInputType::Text && out[1].code == 'b'));
    CHECK(is_key(out[2], ImGuiMod_Shift, true));
    CHECK(queued(ImGuiInputEventType_Key) == 1);

    // The box's field let go (its next frame): B's release still the box's; A's, pressed for the display, and new
    // keys the display's.
    frame.keyboard = false;
    CHECK(r.route(&frame, false).empty());
    CHECK_FALSE(r.keyboard());
    CHECK(r.take_key(ImGuiKey_B, false));
    CHECK_FALSE(r.take_key(ImGuiKey_A, false));
    CHECK_FALSE(r.take_key(ImGuiKey_C, true));
    CHECK_FALSE(r.take_text('c'));
    out = r.route(&frame, false);
    REQUIRE(out.size() == 1);
    CHECK(is_key(out[0], ImGuiKey_B, false));
}

TEST_CASE("Box input: the display holding everything, or the box let go of, ends what the box holds") {
    Context display;
    ui::RemoteFrame frame = box_frame();
    frame.keyboard = true;
    ImGuiIO& io = ImGui::GetIO();
    {
        app::BoxInputRouter r;
        io.AddMousePosEvent(150.0f, 150.0f);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        (void)r.route(&frame, false);
        CHECK(r.mouse());
        CHECK(r.take_key(ImGuiKey_Z, true));
        // Mouse look (or the display's modal, or its UI hidden): the key taken still goes, then the press and the key
        // let go, the mouse gone.
        auto out = r.route(&frame, true);
        REQUIRE(out.size() == 4);
        CHECK(is_key(out[0], ImGuiKey_Z, true));
        CHECK(is_button(out[1], 0, false));
        CHECK(is_key(out[2], ImGuiKey_Z, false));
        CHECK(is_nowhere(out[3]));
        CHECK_FALSE(r.mouse());
        CHECK_FALSE(r.keyboard());
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        CHECK(r.route(&frame, true).empty());
    }
    io.ClearEventsQueue();
    io.ClearInputMouse();
    {
        app::BoxInputRouter r;
        io.AddMousePosEvent(160.0f, 160.0f);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        (void)r.route(&frame, false);
        // The box hidden: what it holds let go, once.
        auto out = r.release();
        REQUIRE(out.size() == 2);
        CHECK(is_button(out[0], 0, false));
        CHECK(is_nowhere(out[1]));
        CHECK(r.release().empty());
        CHECK_FALSE(r.mouse());
    }
}

TEST_CASE("Box input: on the box's side the events click its button and type in its field; others are left out") {
    Context box;
    char text[32] = "";
    int clicks = 0;
    bool keys = false;
    const auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(300.0f, 200.0f));
        ImGui::Begin("Bag");
        ImGui::SetCursorPos(ImVec2(20.0f, 40.0f));
        if (ImGui::Button("Take", ImVec2(80.0f, 30.0f))) ++clicks;
        ImGui::SetCursorPos(ImVec2(20.0f, 100.0f));
        ImGui::SetNextItemWidth(200.0f);
        ImGui::InputText("##qty", text, sizeof text);
        ImGui::End();
        ImGui::Render();
        keys = ui::keyboard_for_ui(-1);
    };
    const auto apply = [&](std::vector<UiInputEvent> events) {
        CHECK(app::apply_box_input(events) == 0);
        for (int i = 0; i < 3; ++i) frame(); // (ImGui takes one button change a frame)
    };
    frame();
    frame();

    apply({{UiInputType::MousePos, 0, false, 60.0f, 55.0f}, {UiInputType::MouseButton, 0, true, 0.0f, 0.0f}});
    apply({{UiInputType::MouseButton, 0, false, 0.0f, 0.0f}});
    CHECK(clicks == 1);
    CHECK_FALSE(keys);

    // Into the field: its windows take the keys, and the characters are typed.
    apply({{UiInputType::MousePos, 0, false, 60.0f, 110.0f}, {UiInputType::MouseButton, 0, true, 0.0f, 0.0f}});
    apply({{UiInputType::MouseButton, 0, false, 0.0f, 0.0f}});
    CHECK(keys);
    apply({{UiInputType::Text, 'h', false, 0.0f, 0.0f}, {UiInputType::Text, 'i', false, 0.0f, 0.0f}});
    CHECK(std::strcmp(text, "hi") == 0);

    // What is not ImGui's: a legacy key code, a mouse key, a sixth button, no character, past Unicode, a place NaN.
    const std::vector<UiInputEvent> bad = {
        {UiInputType::Key, 5, true, 0.0f, 0.0f},
        {UiInputType::Key, static_cast<std::uint32_t>(ImGuiKey_MouseLeft), true, 0.0f, 0.0f},
        {UiInputType::MouseButton, 7, true, 0.0f, 0.0f},
        {UiInputType::Text, 0, false, 0.0f, 0.0f},
        {UiInputType::Text, 0x110000, false, 0.0f, 0.0f},
        {UiInputType::MousePos, 0, false, std::nanf(""), 0.0f},
    };
    CHECK(app::apply_box_input(bad) == bad.size());

    // The display gone: the field let go, the mouse nowhere.
    apply({{UiInputType::MouseButton, 0, true, 0.0f, 0.0f}});
    app::release_box_input();
    frame();
    frame(); // (ImGui says a field let go of the frame after)
    CHECK_FALSE(ImGui::GetIO().MouseDown[0]);
    CHECK_FALSE(ImGui::IsMousePosValid());
    CHECK_FALSE(keys);
}
