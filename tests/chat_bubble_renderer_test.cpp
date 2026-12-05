#include <doctest/doctest.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <string>

#include "app/chat_bubble_renderer.h"
#include "app/chat_bubbles_settings.h"

namespace {

using hailstone::app::ChatBubbleDrawCandidate;
using hailstone::app::ChatBubbleOptions;
using hailstone::app::ChatBubbleRenderer;

struct BubblePaint {
    int vertices = 0;
    float top = std::numeric_limits<float>::max();
    float right = 0.0f;
    ImU32 opacity = 0;
};

struct BubbleScene {
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context{ImGui::CreateContext(), ImGui::DestroyContext};
    ChatBubbleRenderer renderer;
    ChatBubbleOptions options;

    BubbleScene() {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {800.0f, 600.0f};
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    }

    BubblePaint draw(std::span<const ChatBubbleDrawCandidate> messages, std::uint64_t now = 1000,
                     ImVec2 mouse = {-1.0f, -1.0f}, bool allow_hover = false) {
        ImGui::NewFrame();
        auto& list = *ImGui::GetBackgroundDrawList();
        renderer.draw(list, options, messages, {0.0f, 0.0f, 800.0f, 600.0f}, mouse, now, 1.0f, allow_hover);
        BubblePaint result;
        result.vertices = list.VtxBuffer.Size;
        for (const auto& vertex : list.VtxBuffer) {
            result.top = std::min(result.top, vertex.pos.y);
            result.right = std::max(result.right, vertex.pos.x);
            result.opacity = std::max(result.opacity, (vertex.col & IM_COL32_A_MASK) >> IM_COL32_A_SHIFT);
        }
        ImGui::EndFrame();
        return result;
    }
};

ChatBubbleDrawCandidate message(std::uint64_t id, float x, float distance) {
    ChatBubbleDrawCandidate result;
    result.sequence = id;
    result.speaker = id;
    result.received_ms = 1000;
    result.text = "Take the road past the aqueduct. At the crossroads, look for the stone marker on your left.";
    result.name = "Guard Bob";
    result.badge = "10 WAR";
    result.anchor = {x, 350.0f};
    result.distance = distance;
    return result;
}

} // namespace

TEST_CASE("Chat bubble renderer: default off, range, line of sight, and timed opacity") {
    BubbleScene scene;
    auto sample = message(1, 240.0f, 40.0f);
    const auto messages = std::span{&sample, 1};
    CHECK(scene.draw(messages).vertices == 0);
    scene.options.enabled = true;
    CHECK(scene.draw(messages).vertices > 0);
    scene.options.distance = 35;
    CHECK(scene.draw(messages).vertices == 0);
    scene.options.distance = 65;
    sample.has_line_of_sight = false;
    CHECK(scene.draw(messages).vertices == 0);
    scene.options.los = false;
    CHECK(scene.draw(messages).vertices > 0);

    scene.options.duration = 2;
    scene.options.fade = 0.5f;
    const auto full = scene.draw(messages, 2900);
    const auto fade = scene.draw(messages, 3250);
    CHECK(full.opacity == 255);
    CHECK(fade.vertices > 0);
    CHECK(fade.opacity < full.opacity);
    CHECK(scene.draw(messages, 3500).vertices == 0);
}

TEST_CASE("Chat bubble renderer: hover and pointer pinning expand the shortened speech") {
    BubbleScene scene;
    scene.options.enabled = true;
    scene.options.width = 180;
    scene.options.long_mode = ChatBubbleOptions::LongMode::Expand;
    const auto sample = message(1, 240.0f, 30.0f);
    const auto messages = std::span{&sample, 1};
    const ImVec2 point{240.0f, 320.0f};
    const auto compact = scene.draw(messages);
    const auto hovered = scene.draw(messages, 1000, point, true);
    CHECK(hovered.top < compact.top - 20.0f);
    CHECK(hovered.vertices > compact.vertices);
    CHECK(scene.draw(messages).top == compact.top);
    REQUIRE(scene.renderer.toggle_at(point));
    CHECK(scene.draw(messages).top == hovered.top);
    REQUIRE(scene.renderer.toggle_at(point));
    CHECK(scene.draw(messages).top == compact.top);
    scene.options.long_mode = ChatBubbleOptions::LongMode::Clip;
    CHECK(scene.draw(messages, 1000, point, true).top == compact.top);
    CHECK_FALSE(scene.renderer.toggle_at(point));
}

TEST_CASE("Chat bubble renderer: nearest limit, overlap handling and per-speaker stack") {
    BubbleScene scene;
    scene.options.enabled = true;
    std::array messages{message(1, 640.0f, 50.0f), message(2, 210.0f, 0.0f)};
    scene.options.limit = 1;
    CHECK(scene.draw(messages).right < 400.0f);
    scene.options.limit = 2;
    CHECK(scene.draw(messages).right > 600.0f);

    messages[0].anchor = {215.0f, 350.0f};
    scene.options.overlap = ChatBubbleOptions::Overlap::Hide;
    const auto hidden = scene.draw(messages);
    scene.options.overlap = ChatBubbleOptions::Overlap::Shift;
    CHECK(scene.draw(messages).top < hidden.top - 20.0f);

    // Two messages from the same speaker share a single anchor.
    messages[0].speaker = messages[1].speaker;
    scene.options.stack = ChatBubbleOptions::Stack::Replace;
    const auto replace = scene.draw(messages);
    scene.options.stack = ChatBubbleOptions::Stack::Stack;
    CHECK(scene.draw(messages).top < replace.top - 20.0f);
}

TEST_CASE("Chat bubble renderer: caps the screen count and visible lines under heavy speech") {
    BubbleScene scene;
    scene.options.enabled = true;
    scene.options.show_name = false;
    std::array<ChatBubbleDrawCandidate, 11> messages;
    for (std::size_t i = 0; i < messages.size(); ++i) {
        messages[i] = message(i + 1, 55.0f + static_cast<float>(i) * 66.0f, static_cast<float>(i));
        messages[i].text = "Hi";
    }
    const int single_vertices = scene.draw(std::span{messages}.first(1)).vertices;
    REQUIRE(single_vertices > 0);
    CHECK(scene.draw(messages).vertices == single_vertices * 4);
    scene.options.limit = 99;
    CHECK(scene.draw(messages).vertices == single_vertices * 10);

    std::string long_message;
    for (int i = 0; i < 64; ++i) long_message += "A long sample ";
    auto long_bubble = message(20, 240.0f, 10.0f);
    long_bubble.text = long_message;
    const auto long_sample = std::span{&long_bubble, 1};
    const auto compact = scene.draw(long_sample);
    scene.options.long_mode = ChatBubbleOptions::LongMode::Wrap;
    const auto default_wrap = scene.draw(long_sample);
    CHECK(default_wrap.top < compact.top);
    scene.options.lines = 6;
    const auto max_wrap = scene.draw(long_sample);
    CHECK(max_wrap.top < default_wrap.top);
    scene.options.lines = 99;
    CHECK(scene.draw(long_sample).top == max_wrap.top);
    CHECK(scene.draw(long_sample).vertices == max_wrap.vertices);
}
