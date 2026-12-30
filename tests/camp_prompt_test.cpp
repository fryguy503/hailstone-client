#include <doctest/doctest.h>

#include <imgui.h>
#include <imgui_internal.h>

#include "app/camp_prompt.h"
#include "game/bank_snapshot.h"
#include "game/inventory.h"

using namespace hailstone;

namespace {

struct CampScreen {
    ImGuiContext* context = ImGui::CreateContext();
    app::CampPrompt prompt;
    game::Inventory inventory;
    bool enabled = true;
    std::optional<app::CampPrompt::Destination> answer;

    CampScreen() {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigInputTrickleEventQueue = false;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.DisplaySize = {800, 600};
        io.DeltaTime = 1.0f / 60.0f;
    }
    ~CampScreen() { ImGui::DestroyContext(context); }

    void frame(const game::BankSnapshot* last_seen = nullptr, std::uint64_t bank_revision = 0) {
        ImGui::NewFrame();
        answer = prompt.draw(inventory, nullptr, enabled, last_seen, bank_revision);
        ImGui::Render();
    }

    ImVec2 footer(bool right) {
        const auto* w = ImGui::FindWindowByName("Camp out###camp_warning");
        REQUIRE(w);
        const auto pad = ImGui::GetStyle().WindowPadding;
        return {w->Pos.x + (right ? w->Size.x - pad.x - 15 : pad.x + 15),
                w->Pos.y + w->Size.y - pad.y - ImGui::GetFrameHeight() / 2};
    }

    void click(ImVec2 at) {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(at.x, at.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
    }
};

} // namespace

TEST_CASE("Camp warning: a live bank replaces the last-seen list without a possessions change") {
    CampScreen screen;
    game::Inventory bank;
    net::Item item;
    item.id = 14;
    item.name = "A temporary stone";
    item.no_rent = 0;
    REQUIRE(bank.put({net::kInvBank, 0}, item));
    const auto last_seen = game::bank_snapshot_of(bank, 1);
    REQUIRE(screen.prompt.request(screen.inventory, 0, true, &last_seen, 1));
    screen.frame(&last_seen, 1);
    CHECK(screen.prompt.open());
    screen.frame(nullptr, 2);
    CHECK_FALSE(screen.prompt.open());
    CHECK_FALSE(screen.answer);
}

TEST_CASE("Camp warning: the native question holds its destination and only a deliberate click accepts") {
    CampScreen screen;
    auto& prompt = screen.prompt;
    auto& inventory = screen.inventory;
    CHECK_FALSE(prompt.request(inventory, 0, true));
    net::Item item;
    item.id = 15;
    item.name = "A temporary blade";
    item.no_rent = 0;
    const auto slot = net::ItemSlot::possessions(net::kSlotGeneral1);
    REQUIRE(inventory.put(slot, item));
    CHECK_FALSE(prompt.request(inventory, 0, false));
    REQUIRE(prompt.request(inventory, 0, true));
    REQUIRE(prompt.request(inventory, 2, true));
    screen.frame();
    screen.frame();
    REQUIRE(prompt.open());
    REQUIRE_FALSE(screen.answer);

    SUBCASE("a repeated camp command preserves the original choice") {
        screen.click(screen.footer(true));
        REQUIRE(screen.answer);
        CHECK(screen.answer->kind == 0);
        CHECK_FALSE(screen.answer->window_close);
    }
    SUBCASE("closing the window upgrades the pending camp and requires a fresh confirmation") {
        const auto at = screen.footer(true);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(at.x, at.y);
        screen.frame();
        io.AddMouseButtonEvent(0, true);
        screen.frame();
        prompt.mark_window_close();
        screen.frame();
        io.AddMouseButtonEvent(0, false);
        screen.frame();
        CHECK_FALSE(screen.answer);
        REQUIRE(prompt.open());
        screen.click(screen.footer(true));
        REQUIRE(screen.answer);
        CHECK(screen.answer->kind == 1);
        CHECK(screen.answer->window_close);
        CHECK_FALSE(prompt.open());
        screen.frame();
        CHECK_FALSE(screen.answer);
    }
    SUBCASE("opting out and staying in game only changes future requests") {
        const auto& style = ImGui::GetStyle();
        auto at = screen.footer(false);
        at.y -= ImGui::GetFrameHeight() + 2 * style.ItemSpacing.y + 1;
        screen.click(at);
        CHECK_FALSE(screen.enabled);
        REQUIRE(prompt.open());
        const float width = ImGui::CalcTextSize("Camp anyway").x + 2 * style.FramePadding.x + ImGui::GetFontSize();
        at = screen.footer(true);
        at.x -= width + style.ItemSpacing.x;
        screen.click(at);
        CHECK_FALSE(prompt.open());
        CHECK_FALSE(screen.answer);
        CHECK_FALSE(prompt.request(inventory, 0, screen.enabled));
    }
    SUBCASE("escape leaves the player in game") {
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
        screen.frame();
        CHECK_FALSE(screen.answer);
        CHECK_FALSE(prompt.open());
    }
    SUBCASE("gamepad back leaves the player in game") {
        ImGui::GetIO().AddKeyEvent(ImGuiKey_GamepadFaceRight, true);
        screen.frame();
        CHECK_FALSE(screen.answer);
        CHECK_FALSE(prompt.open());
    }
    SUBCASE("a changed inventory cannot be confirmed by a click on the old list") {
        auto& io = ImGui::GetIO();
        const auto at = screen.footer(true);
        io.AddMousePosEvent(at.x, at.y);
        screen.frame();
        io.AddMouseButtonEvent(0, true);
        screen.frame();
        item.name = "Replacement";
        REQUIRE(inventory.put(slot, item));
        screen.frame(); // hold the button past the refresh
        io.AddMouseButtonEvent(0, false);
        screen.frame();
        CHECK_FALSE(screen.answer);
        CHECK(prompt.open());
        REQUIRE(inventory.take(slot));
        screen.frame();
        CHECK_FALSE(prompt.open());
        CHECK_FALSE(screen.answer);
    }
    SUBCASE("the Options checkbox controls subsequent requests") {
        screen.click(screen.footer(false));
        screen.frame();
        screen.frame();
        const auto* w = ImGui::FindWindowByName("Options###camp_warning");
        REQUIRE(w);
        screen.click({w->Pos.x + w->WindowPadding.x + 6, w->Pos.y + w->TitleBarHeight + w->WindowPadding.y + 6});
        CHECK_FALSE(screen.enabled);
        prompt.dismiss();
        CHECK_FALSE(prompt.request(inventory, 0, screen.enabled));
    }
}
