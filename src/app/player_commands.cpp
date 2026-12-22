#include "app/player_commands.h"

#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <string>
#include <utility>

#include "app/actions_ui.h"
#include "app/lua_ui.h"
#include "core/ascii_case.h"
#include "game/item_notify.h"
#include "mq/popup.h"
#include "mq/typed_escapes.h"
#include "plugin/hooks.h"
#include "plugin/policy.h"

namespace hailstone::app {

void PlayerCommands::add_to(plugin::Hooks& hooks) {
    const auto conn_command = [this](void (net::GameConnection::*fn)(std::string_view)) {
        return [this, fn](std::string_view args) {
            if (net::GameConnection* c = env_.conn()) (c->*fn)(args);
        };
    };
    hooks.add_command(plugin::Hooks::kClient, "/makemevisible", [this](std::string_view) {
        if (net::GameConnection* c = env_.conn()) c->make_me_visible(false); // MakeMeVisible(0, false), as MQ calls it
    }, plugin::kCapActions);
    hooks.add_command(plugin::Hooks::kClient, "/removelev", [this](std::string_view) {
        if (net::GameConnection* c = env_.conn()) c->removelev_command();
    }, plugin::kCapActions);
    hooks.add_command(plugin::Hooks::kClient, "/removeaura", conn_command(&net::GameConnection::removeaura_command),
                      plugin::kCapActions);
    hooks.add_command(plugin::Hooks::kClient, "/removebuff", conn_command(&net::GameConnection::removebuff_command),
                      plugin::kCapActions);
    hooks.add_command(plugin::Hooks::kClient, "/removepetbuff",
                      conn_command(&net::GameConnection::removepetbuff_command), plugin::kCapActions);
    // MQ's popups on the game's centre-screen text (mq/popup.h); display only, as /echo.
    static constexpr std::pair<const char*, mq::PopupKind> kPopups[] = {
        {"/popup", mq::PopupKind::Plain}, {"/popcustom", mq::PopupKind::Custom}, {"/popupecho", mq::PopupKind::Echo}};
    for (const auto& entry : kPopups) {
        const mq::PopupKind kind = entry.second; // (not a structured binding: Apple Clang will not capture one)
        hooks.add_command(plugin::Hooks::kClient, entry.first, [this, kind](std::string_view args) {
            net::GameConnection* c = env_.conn();
            if (!c) return;
            mq::Popup p = mq::parse_popup(args, kind);
            if (!p.usage.empty()) {
                c->client_message(p.usage); // the client's own codes
                return;
            }
            // The player's escapes as codes, the BEL a ${...} brought in out (mq/typed_escapes.h), as /echo.
            p.text = mq::typed_line(p.text, !plugin::caller_name().empty());
            mq::show_popup(c->text_overlay(), p, static_cast<std::uint32_t>(net::GameConnection::now_ms()));
            if (kind == mq::PopupKind::Echo) c->client_message(mq::popup_echo_line(p));
        });
    }
    hooks.add_command(plugin::Hooks::kClient, "/memspell", conn_command(&net::GameConnection::memspell_command),
                      plugin::kCapActions);
    hooks.add_command(plugin::Hooks::kClient, "/itemnotify", [this](std::string_view args) { itemnotify(args); },
                      plugin::kCapActions);
    hooks.add_command(plugin::Hooks::kClient, "/notify", [this](std::string_view args) { notify(args); },
                      plugin::kCapActions);
    // MQ's /nomodkey, /shiftkey and /ctrlkey: the command after them runs with those keys forced for its clicks
    // (E3 sends "/nomodkey /itemnotify ..." so a key the player holds changes nothing). The line itself is checked
    // as any line is, the caller's permissions held.
    hooks.add_command(plugin::Hooks::kClient, "/nomodkey", [this](std::string_view args) { run_with_keys(args, {}); });
    hooks.add_command(plugin::Hooks::kClient, "/shiftkey",
                      [this](std::string_view args) { run_with_keys(args, {true, false, false}); });
    hooks.add_command(plugin::Hooks::kClient, "/ctrlkey",
                      [this](std::string_view args) { run_with_keys(args, {false, true, false}); });
    hooks.add_command(plugin::Hooks::kClient, "/click", [this](std::string_view args) { click(args); },
                      plugin::kCapActions);
    hooks.add_command(plugin::Hooks::kClient, "/luasocial", [this](std::string_view args) { lua_social(args); });
}

net::SlotClickKeys PlayerCommands::keys() const {
    if (forced_keys_) return *forced_keys_;
    return env_.held_keys ? env_.held_keys() : net::SlotClickKeys{};
}

void PlayerCommands::run_with_keys(std::string_view line, net::SlotClickKeys keys) {
    while (!line.empty() && line.front() == ' ') line.remove_prefix(1);
    net::GameConnection* c = env_.conn();
    if (!c || line.empty()) return;
    const std::optional<net::SlotClickKeys> before = forced_keys_; // (nested: /shiftkey /nomodkey ...)
    const auto mods_before = env_.host->forced_mods;
    forced_keys_ = keys;
    env_.host->forced_mods = std::array<bool, 2>{keys.shift, keys.ctrl};
    c->send_command(std::string(line));
    forced_keys_ = before;
    env_.host->forced_mods = mods_before;
}

void PlayerCommands::notify(std::string_view args) {
    if (env_.conn()) run_notify_command(*env_.host, env_.ui(), args);
}

// MQ's ItemNotify on Hailstone's own clicks: leftmouseup is the slot's left click (CInvSlot::HandleLButtonUp: pick up,
// put down, loot), rightmouseup its right click (use, read, open or close a bag), rightmouseheld the item's display.
// MQ clicks the slot's window, so a closed bag's slot works only through its fallbacks; here every slot works as if
// its window were open.
void PlayerCommands::itemnotify(std::string_view args) {
    net::GameConnection* c = env_.conn();
    if (!c) return;
    const game::ItemNotify n = game::parse_item_notify(args);
    if (!n.error.empty()) {
        c->ui_message(n.error);
        return;
    }
    const auto& inv = c->inventory();
    std::optional<net::ItemSlot> slot = n.slot;
    if (!slot) { // an item carried, by id or exact name: the first in slot order, bags' contents after their bag
        auto match = [&](const net::Item& it) {
            return n.item_id ? it.id == n.item_id : iequals(it.name, n.item_name);
        };
        for (const auto& [key, it] : inv.items()) {
            if (key.first != net::kInvPossessions) continue;
            if (match(it)) {
                slot = net::ItemSlot::possessions(key.second);
                break;
            }
            for (const auto& b : it.contents)
                if (match(b.item)) {
                    slot = net::ItemSlot::possessions(key.second, static_cast<std::int16_t>(b.index));
                    break;
                }
            if (slot) break;
        }
        if (!slot) {
            c->ui_message(n.item_id ? std::format("Item '#{}' not found.", n.item_id)
                                    : std::format("Item '{}' not found.", n.item_name));
            return;
        }
    }
    // A slot in a bag: the bag must be there, and the slot one it has (MQ's messages).
    if (slot->sub >= 0) {
        const net::Item* bag = inv.at(slot->parent());
        if (!bag || !bag->is_bag()) {
            c->ui_message(std::format("There was no container in slot {}", slot->slot));
            return;
        }
        if (slot->sub >= bag->bag_slots) {
            c->ui_message(std::format("{} is not a valid slot for this container.", slot->sub));
            return;
        }
    }
    const net::SlotClickKeys k = keys();
    switch (n.notification) {
    case game::ItemNotification::LeftMouseUp: c->click_slot(*slot, k.shift, k.ctrl); break;
    case game::ItemNotification::RightMouseUp:
        if (UiApi* ui = env_.ui()) ui->right_click_item(*slot, k);
        else c->right_click_item(*slot, k);
        break;
    case game::ItemNotification::RightMouseHeld: {
        const net::Item* it = nullptr;
        if (slot->type == net::kInvCorpse) {
            const auto& loot = c->loot_session();
            if (loot && loot->open)
                if (auto f = loot->items.find(slot->slot); f != loot->items.end()) it = &f->second;
        } else {
            it = inv.at(*slot);
        }
        if (it && env_.host->inspect_item) env_.host->inspect_item(*it);
        break;
    }
    }
}

// MQ's /click left|right target: the left or right click on the target the mouse would give it
// (LeftClickedOnPlayer: with an item on the cursor, the item is given; RightClickedOnPlayer: loot, talk ...).
// MQ's other places (center, item, a screen point) are not here.
void PlayerCommands::click(std::string_view args) {
    net::GameConnection* c = env_.conn();
    if (!c) return;
    std::string button, where;
    {
        std::string_view rest = args;
        auto next = [&rest] {
            while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
            const std::size_t end = std::min(rest.find(' '), rest.size());
            std::string w(rest.substr(0, end));
            rest.remove_prefix(end);
            for (char& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return w;
        };
        button = next();
        where = next();
    }
    if ((button != "left" && button != "right") || where != "target") {
        c->ui_message("[MQ] /click: only /click left target and /click right target are supported.");
        return;
    }
    const std::uint32_t id = c->world().target_id;
    if (!id || !c->world().spawns.contains(id)) return;
    if (button == "left") {
        if (env_.left_click) env_.left_click(id);
    } else if (env_.right_click) {
        env_.right_click(id);
    }
}

void PlayerCommands::lua_social(std::string_view args) {
    while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
    net::GameConnection* c = env_.conn();
    auto say = [c](const std::string& text) {
        if (c) c->ui_message(text);
    };
    ActionsUi* actions = env_.actions ? env_.actions() : nullptr;
    if (!actions) return;
    game::HotButtonStore& store = actions->hot_buttons();
    constexpr int kSocials = game::kSocialPages * game::kSocialButtons;
    int social = -1;
    if (args.empty() || args == "new") {
        for (int i = 0; i < kSocials && social < 0; ++i)
            if (store.social(i).empty()) social = i;
        if (social < 0) return say("[Lua] every social is in use");
    } else {
        int n = 0;
        auto [p, ec] = std::from_chars(args.data(), args.data() + args.size(), n);
        if (ec != std::errc() || n < 1 || n > kSocials) return say("[Lua] usage: /luasocial [1..120 | new]");
        social = n - 1;
    }
    env_.host->lua_social_edit = social;
}

} // namespace hailstone::app
