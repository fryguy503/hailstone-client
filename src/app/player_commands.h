#pragma once

// MacroQuest's commands that act for the player (docs/commands.md): /makemevisible, /removelev, /removeaura,
// /removebuff, /removepetbuff, /memspell, /itemnotify, /notify, /nomodkey, /shiftkey, /ctrlkey, /click and the
// popups; and Hailstone's /luasocial, on the character's socials. Registered as the client's, so they come before
// the game's abbreviations (/click is /clickthrough there, /memspell /memspellset), by both the window's ClientApp and a headless box's BoxLogin: the same commands run
// wherever the character is played (docs/research/headless-boxes.md "Commands").

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>

#include "net/game_connection.h"

namespace hailstone::plugin { class Hooks; }

namespace hailstone::app {

class ActionsUi;
class UiApi;
struct UiHost;

struct PlayerCommandEnv {
    std::function<net::GameConnection*()> conn; // none: the commands do nothing
    std::function<UiApi*()> ui;                 // the stock windows, none without
    UiHost* host = nullptr;                     // /notify's windows, the forced keys' dialogs, the item display
    // The modifier keys held now (the window's keyboard; a box has none of its own).
    std::function<net::SlotClickKeys()> held_keys;
    // /click left|right target: the window's or box's own left and right click on a spawn.
    std::function<void(std::uint32_t id)> left_click, right_click;
    std::function<ActionsUi*()> actions; // the character's hot buttons and socials (/luasocial), none before made
};

class PlayerCommands {
public:
    explicit PlayerCommands(PlayerCommandEnv env) : env_(std::move(env)) {}
    void add_to(plugin::Hooks& hooks);

    // The modifier keys a command's click uses: those /nomodkey, /shiftkey or /ctrlkey forced while their line runs,
    // else the ones held (MacroQuest's clicks read the keyboard too).
    net::SlotClickKeys keys() const;
    // /nomodkey, /shiftkey, /ctrlkey: `line` run through the command interpreter with these keys forced.
    void run_with_keys(std::string_view line, net::SlotClickKeys keys);
    // /itemnotify (game/item_notify.h): the mouse notification on the slot or item the line names, with keys().
    void itemnotify(std::string_view args);
    // /notify (game/window_notify.h): a window child's click, list or tab selection.
    void notify(std::string_view args);
    // /click left|right target.
    void click(std::string_view args);
    // /luasocial [n | new]: the Lua social editor on social n (1..120), or on the first empty social.
    void lua_social(std::string_view args);

private:
    PlayerCommandEnv env_;
    std::optional<net::SlotClickKeys> forced_keys_;
};

} // namespace hailstone::app
