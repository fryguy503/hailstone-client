#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <imgui.h>
#include "app/nameplate_canvas_painter.h"
#include "app/nameplate_layer.h"

namespace {
struct CanvasGui {
    ImGuiContext* context = ImGui::CreateContext();
    CanvasGui() {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1600, 1200};
        io.DeltaTime = 1.0f / 60.0f;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        ImGui::NewFrame();
    }
    ~CanvasGui() { ImGui::EndFrame(); ImGui::DestroyContext(context); }
};
hailstone::game::NameplateCanvasModel model() {
    hailstone::game::NameplateCanvasModel value;
    value.token = "current"; value.bounds = {-120, -80, 240, 100};
    return value;
}
}

TEST_CASE("nameplate canvas painter: primitives preserve local anchors and clip to the declared bounds") {
    CanvasGui gui;
    using namespace hailstone;
    auto value = model();
    for (int kind = 0; kind < 10; ++kind) {
        game::CanvasCommand command;
        command.kind = static_cast<game::CanvasCommandKind>(kind);
        command.x0 = -60; command.y0 = -50; command.x1 = 60; command.y1 = -20;
        command.x2 = 0; command.y2 = -10; command.x = 0; command.y = -40;
        command.radius = 8; command.text = "Canvas"; command.texture = 1;
        value.commands.push_back(command);
    }
    auto* draw = ImGui::GetBackgroundDrawList();
    app::NameplateCanvasPaintStyle style;
    style.image_live = [](std::uintptr_t texture) { return texture == 1; };
    const auto before = draw->VtxBuffer.Size;
    REQUIRE(app::paint_nameplate_canvas(*draw, value, {300, 200}, style));
    CHECK(draw->VtxBuffer.Size > before);
    const auto bounds = app::nameplate_canvas_bounds(value, {300, 200});
    CHECK(bounds == glm::vec4(180, 120, 420, 220));
    for (const auto& command : draw->CmdBuffer) {
        if (command.ElemCount == 0) continue;
        CHECK(command.ClipRect.x >= bounds.x); CHECK(command.ClipRect.y >= bounds.y);
        CHECK(command.ClipRect.z <= bounds.z); CHECK(command.ClipRect.w <= bounds.w);
    }
}

TEST_CASE("nameplate canvas painter: alpha composes and hidden or invalid commands emit no geometry") {
    CanvasGui gui;
    using namespace hailstone;
    auto value = model();
    game::CanvasCommand command;
    command.kind = game::CanvasCommandKind::RectFilled;
    command.x0 = -20; command.y0 = -20; command.x1 = 20; command.y1 = 0;
    command.color = 0x123456; command.alpha = 0.5f;
    value.commands.push_back(command);
    auto* draw = ImGui::GetBackgroundDrawList();
    const auto first = draw->VtxBuffer.Size;
    REQUIRE(app::paint_nameplate_canvas(*draw, value, {200, 200}, {}, 0.5f));
    for (int i = first; i < draw->VtxBuffer.Size; ++i) {
        const auto alpha = (draw->VtxBuffer[i].col >> IM_COL32_A_SHIFT) & 255u;
        CHECK(alpha <= 64);
    }
    const auto count = draw->VtxBuffer.Size;
    value.hide = true;
    CHECK_FALSE(app::paint_nameplate_canvas(*draw, value, {200, 200}, {}));
    value.hide = false; value.commands[0].x0 = std::numeric_limits<float>::infinity();
    CHECK_FALSE(app::paint_nameplate_canvas(*draw, value, {200, 200}, {}));
    CHECK(draw->VtxBuffer.Size == count);
}

TEST_CASE("nameplate canvas painter: overlays track the top of stock and offset custom captions") {
    CanvasGui gui;
    using namespace hailstone;
    const glm::vec2 position{500, 300};
    CHECK(app::nameplate_overlay_anchor(position, nullptr, 0) == position);
    const auto highlighted = app::nameplate_overlay_anchor(position, nullptr, 20);
    CHECK(highlighted.x == position.x);
    CHECK(highlighted.y == doctest::Approx(277));
    auto caption = model();
    caption.bounds = {-80, -50, 200, 50};
    caption.offset_x = 10;
    caption.offset_y = -32;
    const auto anchor = app::nameplate_overlay_anchor(position, &caption, 20);
    CHECK(anchor == glm::vec2(530, 218));

    auto icon = model();
    icon.overlay = true;
    icon.clickable = false;
    icon.bounds = {-8, -20, 16, 16};
    auto& command = icon.commands.emplace_back();
    command.x0 = -8; command.y0 = -20; command.x1 = 8; command.y1 = -4;
    auto* draw = ImGui::GetBackgroundDrawList();
    REQUIRE(app::paint_nameplate_canvas(*draw, icon, anchor, {}, 0.5f));
    for (const auto& vertex : draw->VtxBuffer) {
        CHECK(vertex.pos.x >= 522);
        CHECK(vertex.pos.x <= 538);
        CHECK(vertex.pos.y >= 198);
        CHECK(vertex.pos.y <= 214);
        CHECK(((vertex.col >> IM_COL32_A_SHIFT) & 255u) == 128u);
    }
}

TEST_CASE("nameplate layer: a stock caption, second line, target highlight and overlay fade together") {
    CanvasGui gui;
    using namespace hailstone;
    auto* draw = ImGui::GetBackgroundDrawList();
    struct PlainLayer : app::NameplateLayer {
        explicit PlainLayer(ImDrawList* list) { dl_ = list; }
    } layer(draw);
    app::NameplateText plate;
    plate.pos = {500, 300};
    plate.name = "Scout";
    const auto emit = [&](float alpha) {
        const int before = draw->VtxBuffer.Size;
        plate.alpha = alpha;
        layer.draw(plate);
        return draw->VtxBuffer.Size - before;
    };
    const int name = emit(1);
    REQUIRE(name > 0);
    plate.lines = {"<Guild>"};
    const int lines = emit(1);
    REQUIRE(lines > name);
    plate.target = plate.highlight = true;
    const int highlighted = emit(1);
    REQUIRE(highlighted > lines);
    auto icon = model();
    icon.overlay = true;
    icon.clickable = false;
    icon.bounds = {-8, -20, 16, 16};
    auto& rect = icon.commands.emplace_back();
    rect.x0 = -8; rect.y0 = -20; rect.x1 = 8; rect.y1 = -4; rect.alpha = 0.5f;
    plate.overlay = &icon;
    const int start = draw->VtxBuffer.Size;
    const int full = emit(1);
    REQUIRE(full > highlighted);
    REQUIRE(emit(0.5f) == full);
    for (int i = 0; i < full; ++i) {
        const auto original = draw->VtxBuffer[start + i].col >> IM_COL32_A_SHIFT;
        const auto faded = draw->VtxBuffer[start + full + i].col >> IM_COL32_A_SHIFT;
        CHECK(faded == (original + 1u) / 2u);
    }
    CHECK(emit(0) == 0);
}

TEST_CASE("nameplate canvas painter: image handles are checked again at draw time") {
    CanvasGui gui;
    using namespace hailstone;
    auto value = model();
    game::CanvasCommand image;
    image.kind = game::CanvasCommandKind::Image;
    image.x0 = -20; image.y0 = -20; image.x1 = 20; image.y1 = 0; image.texture = 42;
    value.commands.push_back(image);
    app::NameplateCanvasPaintStyle style;
    style.image_live = [](std::uintptr_t) { return false; };
    CHECK_FALSE(app::paint_nameplate_canvas(*ImGui::GetBackgroundDrawList(), value, {200, 200}, style));
    CHECK(ImGui::GetBackgroundDrawList()->VtxBuffer.Size == 0);
}

TEST_CASE("nameplate canvas painter: rounded primitive costs bound actual tessellation") {
    CanvasGui gui;
    using namespace hailstone;
    for (const bool filled : {false, true}) {
        auto value = model();
        game::CanvasCommand command;
        command.kind = filled ? game::CanvasCommandKind::RectFilled : game::CanvasCommandKind::Rect;
        command.x0 = -100; command.y0 = -80; command.x1 = 100; command.y1 = 20;
        command.rounding = 2048; command.thickness = 64;
        value.commands.push_back(command);
        auto* draw = ImGui::GetBackgroundDrawList();
        const auto before = draw->VtxBuffer.Size;
        REQUIRE(app::paint_nameplate_canvas(*draw, value, {300, 300}, {}));
        CHECK(static_cast<std::size_t>(draw->VtxBuffer.Size - before) <= game::canvas_command_vertices(command));
    }
}

TEST_CASE("nameplate canvas measurement: advance and glyph ink match rendered text at scale") {
    CanvasGui gui;
    using namespace hailstone;
    app::NameplateCanvasPaintStyle style;
    for (const float size : {4.0f, 16.0f, 47.5f, 256.0f}) {
        const auto measured = app::measure_nameplate_canvas_text("gjQ!", size, 0, style);
        REQUIRE(measured);
        auto value = model(); value.bounds = {-500, -500, 1000, 1000};
        game::CanvasCommand command;
        command.kind = game::CanvasCommandKind::Text; command.text = "gjQ!"; command.size = size;
        value.commands.push_back(command);
        auto* draw = ImGui::GetBackgroundDrawList();
        const auto first = draw->VtxBuffer.Size;
        REQUIRE(app::paint_nameplate_canvas(*draw, value, {600, 600}, style));
        for (int i = first; i < draw->VtxBuffer.Size; ++i) {
            const auto& vertex = draw->VtxBuffer[i];
            CHECK(vertex.pos.x >= 600 + measured->ink_x0 - 1.01f);
            CHECK(vertex.pos.x <= 600 + measured->ink_x1 + 1.01f);
            CHECK(vertex.pos.y >= 600 + measured->ink_y0 - 1.01f);
            CHECK(vertex.pos.y <= 600 + measured->ink_y1 + 1.01f);
        }
    }
    CHECK_FALSE(app::measure_nameplate_canvas_text("test", std::numeric_limits<float>::quiet_NaN(), 0, style));
    CHECK_FALSE(app::measure_nameplate_canvas_text("test", 512, 0, style));
}

TEST_CASE("nameplate canvas painter: rounded gradients preserve corner shape and interpolated alpha") {
    CanvasGui gui;
    using namespace hailstone;
    auto value = model();
    game::CanvasCommand gradient;
    gradient.kind = game::CanvasCommandKind::Gradient;
    gradient.x0 = -60; gradient.y0 = -60; gradient.x1 = 60; gradient.y1 = -20;
    gradient.rounding = 12; gradient.color = 0xff0000; gradient.color2 = 0x0000ff;
    gradient.alpha = 0.25f; gradient.alpha2 = 0.75f;
    value.commands.push_back(gradient);
    auto* draw = ImGui::GetBackgroundDrawList();
    const auto first = draw->VtxBuffer.Size;
    REQUIRE(app::paint_nameplate_canvas(*draw, value, {300, 300}, {}));
    CHECK(static_cast<std::size_t>(draw->VtxBuffer.Size - first) <= game::canvas_command_vertices(gradient));
    bool top = false, bottom = false;
    for (int i = first; i < draw->VtxBuffer.Size; ++i) {
        const auto& vertex = draw->VtxBuffer[i];
        const auto alpha = (vertex.col >> IM_COL32_A_SHIFT) & 255u;
        CHECK(alpha <= 192);
        if (alpha == 0) continue;
        CHECK_FALSE((std::abs(vertex.pos.x - 240) < 0.01f && std::abs(vertex.pos.y - 240) < 0.01f));
        if (vertex.pos.y < 241) {
            top = true;
            CHECK(((vertex.col >> IM_COL32_R_SHIFT) & 255u) > 240);
            CHECK(alpha <= 70);
        }
        if (vertex.pos.y > 279) {
            bottom = true;
            CHECK(((vertex.col >> IM_COL32_B_SHIFT) & 255u) > 240);
            CHECK(alpha > 150);
        }
    }
    CHECK(top); CHECK(bottom);
}
