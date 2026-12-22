#include "app/connection_settings.h"

#include <array>

#include "core/config.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

struct Switch {
    std::string_view option; // the Options window's name
    std::string_view key;    // hailstone.ini's
    bool fallback;
    void (net::GameConnection::*set)(bool);
};

// Each one's meaning is its setter's (net/game_connection.h).
constexpr std::array<Switch, 12> kSwitches{{
    {"attack_until_xtarget_clear", "combat.attack_until_xtarget_clear", false,
     &net::GameConnection::set_attack_until_xtarget_clear},
    {"auto_target_xtarget", "combat.auto_target_xtarget", true, &net::GameConnection::set_auto_target_xtarget},
    {"face_on_attack", "combat.face_on_attack", true, &net::GameConnection::set_face_on_attack},
    {"illusion_mounts", "game.illusion_mounts", true, &net::GameConnection::set_illusion_mounts},
    {"emu_stacking", "game.emu_stacking", true, &net::GameConnection::set_emu_stacking},
    {"cast_animation_fallback", "game.cast_animation_fallback", true, &net::GameConnection::set_cast_animation_fallback},
    {"fall_reaction_by_damage", "game.fall_reaction_by_damage", true, &net::GameConnection::set_fall_reaction_by_damage},
    {"environment_damage_amounts", "game.environment_damage_amounts", false,
     &net::GameConnection::set_environment_damage_amounts},
    {"pack_stacks_first", "game.pack_stacks_first", true, &net::GameConnection::set_pack_stacks_first},
    {"cast_put_down", "game.cast_put_down", true, &net::GameConnection::set_cast_put_down},
    {"buttons_while_casting", "game.buttons_while_casting", true, &net::GameConnection::set_buttons_while_casting},
    {"cast_reply_timeout", "game.cast_reply_timeout", true, &net::GameConnection::set_cast_reply_timeout},
}};

const Switch* find_switch(std::string_view name) {
    for (const Switch& s : kSwitches)
        if (s.option == name) return &s;
    return nullptr;
}

} // namespace

void apply_connection_settings(const Config& config, net::GameConnection& conn) {
    conn.set_combat_report_range(config.get_float("combat.report_range", 0.0f)); // unset: RoF2's ranges
    conn.set_fast_camp(config.get_bool("game.fast_camp", false));
    conn.set_send_stop_at_once(config.get_bool("game.send_stop_at_once", true));
    conn.set_ground_npcs(config.get_bool("display.ground_npcs", true));
    for (const Switch& s : kSwitches) (conn.*s.set)(config.get_bool(s.key, s.fallback));
}

bool connection_option(std::string_view name) { return find_switch(name) != nullptr; }

bool take_connection_option(Config& config, net::GameConnection* conn, std::string_view name, int value) {
    const Switch* s = find_switch(name);
    if (!s) return false;
    config.set_run_override(s->key, value != 0 ? "1" : "0");
    if (conn) (conn->*s->set)(value != 0);
    return true;
}

} // namespace hailstone::app
