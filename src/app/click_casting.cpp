#include "app/click_casting.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <string_view>

#include <imgui_internal.h>

#include "core/config.h"
#include "game/spells.h"

namespace hailstone::app {

bool ClickCasting::valid(int button, int mods) {
    // Plain clicks target or open menus. Alt-left moves a frame and Alt-right opens its options.
    return button >= 0 && button <= 4 && mods >= 0 && mods <= 7 &&
           (button >= 2 || (mods != 0 && !(mods & 4)));
}

ClickCasting::Shortcuts ClickCasting::shortcuts(const game::KeyMap& map) {
    Shortcuts result;
    result.fill(-1);
    // Include both banks and Hailstone's extra commands (e.g. pings). Shared combos
    // alone miss the common case of a single hot button already on this shortcut.
    for (int cmd = 0; cmd < game::kKeySlots; ++cmd) {
        if (!game::named_key_command(cmd) || game::key_command_dropped(cmd) ||
            cmd == static_cast<int>(game::KeyCommand::CYCLEREPLY) ||
            cmd == static_cast<int>(game::KeyCommand::CYCLEREPLY_BACK)) continue;
        for (int bank = 0; bank < 2; ++bank) {
            const auto& key = map.binding(cmd, bank);
            if (key.code < 0xf0 || key.code > 0xf2) continue;
            const int button = key.code - 0xf0 + 2;
            const int mods = (key.shift ? 1 : 0) | (key.ctrl ? 2 : 0) | (key.alt ? 4 : 0);
            auto& owner = result[static_cast<std::size_t>(mods * 5 + button)];
            if (owner < 0) owner = cmd;
        }
    }
    return result;
}

const ClickBinding* ClickCasting::find(int button, int mods) const {
    for (const auto& b : bindings)
        if (b.button == button && b.mods == mods) return &b;
    return nullptr;
}

void ClickCasting::load(const Config& config) {
    const unsigned next = owner + 1;
    *this = {};
    owner = next;
    enabled = config.get_bool("click_cast.enabled", false);
    group = config.get_bool("click_cast.group", true);
    raid = config.get_bool("click_cast.raid", true);
    const auto saved = config.get_string("click_cast.bindings");
    std::string_view rest(saved);
    while (!rest.empty()) {
        const auto row = rest.substr(0, rest.find(','));
        rest.remove_prefix(std::min(rest.size(), row.size() + 1));
        if (row.size() < 5 || row[1] != ':' || row[3] != ':') continue;
        const int button = row[0] - '0', mods = row[2] - '0';
        if (!valid(button, mods) || find(button, mods)) continue;
        std::uint32_t id = 0;
        const auto* end = row.data() + row.size();
        const auto result = std::from_chars(row.data() + 4, end, id);
        if (result.ec == std::errc{} && result.ptr == end && game::is_spell_id(id))
            bindings.push_back({button, mods, id});
    }
}

void ClickCasting::save(Config& config) const {
    std::string saved;
    for (const auto& b : bindings) {
        if (!saved.empty()) saved += ',';
        saved += std::format("{}:{}:{}", b.button, b.mods, b.spell);
    }
    config.set_bool("click_cast.enabled", enabled);
    config.set_bool("click_cast.group", group);
    config.set_bool("click_cast.raid", raid);
    config.set("click_cast.bindings", saved);
}

void ClickCasting::begin_frame() {
    // Only a fresh paint can retire the field. The cached HUD keeps the last registration.
    recording = false;
    if (!press || !ImGui::GetCurrentContext()) return;
    // Follow ImGui's ordering of modifiers and mouse releases, even off the row.
    const auto& io = ImGui::GetIO();
    const int mods = (io.KeyShift ? 1 : 0) | (io.KeyCtrl ? 2 : 0) | (io.KeyAlt ? 4 : 0);
    if (mods != press->binding.mods) press->spawn = 0;
}

// ImGui can split a modifier, pointer move and press across several paints.
// Until the press arrives, even WantCaptureMouse can describe the old position.
static bool queued_press(int button) {
    const auto* ctx = ImGui::GetCurrentContext();
    if (!ctx) return false;
    for (const auto& event : ctx->InputEventsQueue)
        if (event.Type == ImGuiInputEventType_MouseButton && event.MouseButton.Button == button && event.MouseButton.Down)
            return true;
    return false;
}

bool ClickCasting::defer(const game::KeyCombo& key, bool down, bool mouse_over_ui, bool keyboard_free) {
    if (key.code < 0xf0 || key.code > 0xf2) return false;
    const int button = key.code - 0xf0 + 2;
    auto& p = pending[static_cast<std::size_t>(button - 2)];
    if (!down) {
        if (!p.key.bound()) return false;
        p.released = true;
        return true;
    }
    if (!recording) return false;
    const bool queued = queued_press(button);
    if (!mouse_over_ui && !queued) return false;
    p = {key, false, queued, keyboard_free};
    return true;
}

bool ClickCasting::waiting(Pending& p) const {
    if (!p.queued || !recording) return false;
    p.queued = queued_press(p.key.code - 0xf0 + 2);
    return true; // including the paint that just consumed the queued input
}

void ClickCasting::take(int button) {
    if (button >= 2 && button <= 4) pending[static_cast<std::size_t>(button - 2)] = {};
}

} // namespace hailstone::app
