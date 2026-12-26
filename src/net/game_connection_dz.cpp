// GameConnection: expeditions over EQEmu's packets (net/dz_packets.h). The server owns the expedition: the
// leader's commands go to it as typed and its answers (the info, member list and leader packets, and its own chat
// lines) update the window (app/lua_ui_adventure.cpp). Its expiry warning comes with the server's own chat line.

#include <algorithm>
#include <cctype>
#include <limits>

#include "core/log.h"
#include "game/coords.h"
#include "game/slash_commands.h"
#include "net/game_connection.h"

namespace hailstone::net {

namespace {

bool same_name(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

} // namespace

bool GameConnection::dz_is_leader() const {
    return expedition_.info.assigned && !expedition_.info.leader.empty() &&
           same_name(expedition_.info.leader, character_);
}

bool GameConnection::kick_players_available(KickPlayersScope scope) const {
    if (!in_zone_before_exit() || character_.empty()) return false;
    if (scope == KickPlayersScope::Expedition) return dz_is_leader();
    return tasks_.find(game::kTaskTypeShared, 0) && shared_task_is_leader();
}

void GameConnection::request_kick_players(KickPlayersScope scope) {
    if (!kick_players_available(scope)) return;
    const bool expedition = scope == KickPlayersScope::Expedition;
    const auto& name = expedition ? expedition_.info.name : tasks_.find(game::kTaskTypeShared, 0)->title;
    Confirmation prompt;
    prompt.id = expedition ? kConfirmKickExpedition : kConfirmKickSharedTask;
    const auto same_prompt = [&](const Confirmation& other) { return other.id == prompt.id; };
    if ((confirmation_ && same_prompt(*confirmation_)) ||
        std::any_of(confirm_queue_.begin(), confirm_queue_.end(), same_prompt)) return;
    prompt.text = expedition ? "Remove everyone, including you, from the expedition"
                             : "End the shared task and remove everyone, including you";
    if (!name.empty()) prompt.text += expedition ? " \"" + name + "\"" : " from \"" + name + "\"";
    prompt.text += "?";
    prompt.plain_text = true;
    prompt.timeout_ms = 10000;
    prompt.data = expedition ? expedition_assignment_revision_ : tasks_.shared_assignment_revision;
    ask(std::move(prompt));
}

void GameConnection::confirm_kick_players(const Confirmation& confirmation) {
    const bool expedition = confirmation.id == kConfirmKickExpedition;
    const auto scope = expedition ? KickPlayersScope::Expedition : KickPlayersScope::SharedTask;
    const auto current = [this, &confirmation, expedition, scope] {
        const auto revision = expedition ? expedition_assignment_revision_ : tasks_.shared_assignment_revision;
        return confirmation.data == revision && kick_players_available(scope);
    };
    send_zone(encode_kick_players(character_, scope), true, current);
}

std::vector<glm::vec3> GameConnection::compass_points() const {
    std::vector<glm::vec3> v;
    for (const auto& c : expedition_.compass) v.push_back(c.at);
    // EQEmu sets the compass only when the adventure's way in is in this zone; the packet's x, y are already
    // zone-file order (it swaps the server's).
    if (adventure_.data.assigned && adventure_.data.compass) v.push_back({adventure_.data.x, adventure_.data.y, adventure_.data.z});
    if (const auto& path = find_path(); !path.empty()) v.push_back(path.front()); // the path's destination end
    if (task_compass_) v.push_back(task_compass_->position); // the task NPC (0x76ff70)
    return v;
}

void GameConnection::dz_add_player(const std::string& name) {
    if (in_zone_before_exit() && !name.empty()) send_zone(encode_dz_add_player(name));
}

void GameConnection::dz_remove_player(const std::string& name) {
    if (in_zone_before_exit() && !name.empty()) send_zone(encode_dz_remove_player(name));
}

void GameConnection::dz_make_leader(const std::string& name) {
    if (in_zone_before_exit() && !name.empty()) send_zone(encode_dz_make_leader(name));
}

void GameConnection::dz_swap_player(const std::string& add, const std::string& remove) {
    if (in_zone_before_exit() && !add.empty() && !remove.empty()) send_zone(encode_dz_swap_player(add, remove));
}

void GameConnection::dz_quit() {
    if (in_zone_before_exit() && expedition_.info.assigned) send_zone(encode_dz_quit());
}

void GameConnection::dz_list_timers() {
    if (in_zone_before_exit()) send_zone(encode_dz_list_timers());
}

void GameConnection::dz_player_list() {
    if (in_zone_before_exit() && expedition_.info.assigned) send_zone(encode_dz_player_list());
}

std::optional<std::uint32_t> GameConnection::dz_entrance_switch() const {
    if (!in_zone_before_exit() || !expedition_.info.assigned) return std::nullopt;
    std::optional<std::uint32_t> found;
    for (const auto& point : expedition_.compass) {
        if (point.type != 1 || point.switch_id == 0 || point.switch_id == std::numeric_limits<std::uint32_t>::max())
            continue;
        if (found && *found != point.switch_id) return std::nullopt;
        found = point.switch_id;
    }
    return found;
}

void GameConnection::dz_choose_zone(int index) {
    auto& c = expedition_.choices;
    if (index >= 0 && index < static_cast<int>(c.size()) && in_zone_before_exit())
        send_zone(encode_dz_choose_zone_reply(c[static_cast<std::size_t>(index)]));
    c.clear();
}

void GameConnection::answer_dz_invite(bool accept) {
    if (!expedition_.invite) return;
    DzInvite inv = std::move(*expedition_.invite);
    expedition_.invite.reset();
    if (in_zone_before_exit() && !zone_change_pending_) send_zone(encode_dz_invite_response(inv, accept));
}

void GameConnection::handle_dz(Op op, const AppPacket& p) {
    auto& e = expedition_;
    switch (op) {
    case Op::DzExpeditionInfo:
        if (auto v = decode_dz_info(p)) {
            bool fresh = v->assigned && !e.info.assigned;
            if (e.info.assigned && (!v->assigned || v->name != e.info.name))
                std::erase_if(e.compass, [](const DzCompassPoint& point) { return point.type == 1; });
            if (v->assigned != e.info.assigned || v->name != e.info.name)
                ++expedition_assignment_revision_;
            e.info = std::move(*v);
            if (!e.info.assigned) {
                e.members.clear();
                e.window_open = false;
            } else if (fresh) {
                e.window_open = true; // the window shows when an expedition is assigned
            }
        }
        break;
    case Op::DzExpeditionInvite:
        if (zone_exit_ != ZoneExit::None || zone_change_pending_) break;
        if (auto v = decode_dz_invite(p)) {
            // There is only one pending offer. Remove its question even if another dialog is in front of it.
            if (e.invite) {
                answer_dz_invite(false);
                discard_questions([](const Confirmation& c) { return c.id == kConfirmDzInvite; });
            }
            std::string text = v->inviter + " invites you to join the expedition " + v->expedition; // this client's line
            if (v->swapping && !v->swap_name.empty()) text += ", replacing " + v->swap_name;
            text += ". Join?";
            e.invite = std::move(*v);
            Confirmation prompt{kConfirmDzInvite, std::move(text), {}};
            prompt.plain_text = true;
            ask(std::move(prompt));
        }
        break;
    case Op::DzExpeditionLockoutTimers:
        if (auto v = decode_dz_lockouts(p)) {
            e.lockouts = std::move(*v);
            e.lockouts_at = now_ms();
        }
        break;
    case Op::DzMemberList:
        if (auto v = decode_dz_members(p)) e.members = std::move(*v);
        break;
    case Op::DzMemberListStatus:
        if (auto v = decode_dz_members(p))
            for (auto& m : *v) {
                auto it = std::find_if(e.members.begin(), e.members.end(),
                                       [&](const DzMember& x) { return same_name(x.name, m.name); });
                if (it != e.members.end()) it->status = m.status;
                else if (e.members.size() < kDzMembersMax) e.members.push_back(std::move(m));
            }
        break;
    case Op::DzMemberListName:
        if (auto v = decode_dz_member_name(p)) {
            auto it = std::find_if(e.members.begin(), e.members.end(),
                                   [&](const DzMember& x) { return same_name(x.name, v->name); });
            if (v->add && it == e.members.end() && e.members.size() < kDzMembersMax)
                e.members.push_back(DzMember{v->name, DzMemberStatus::Unknown});
            else if (!v->add && it != e.members.end()) e.members.erase(it);
        }
        break;
    case Op::DzSetLeaderName:
        if (auto v = decode_dz_leader(p)) e.info.leader = std::move(*v);
        break;
    case Op::DzExpeditionEndsWarning:
        // EQEmu sends its own chat line (DZ_MINUTES_REMAIN) with it; nothing else to show.
        if (auto v = decode_dz_ends_warning(p)) log::debug("dz: {} minutes left", *v);
        break;
    case Op::DzChooseZone:
        if (auto v = decode_dz_choose_zone(p)) e.choices = std::move(*v);
        break;
    case Op::DzCompass:
        if (auto v = decode_dz_compass(p)) e.compass = std::move(*v);
        break;
    default:
        break;
    }
}

// ---------------------------------------------------------------- commands

bool GameConnection::dz_command(std::string_view h, const std::string& args) {
    if (!in_zone_before_exit()) return false;
    std::string_view rest = args;
    if (h == "Cmd_kickplayers") {
        const auto type = game::next_cmd_arg(rest);
        const bool expedition = same_name(type, "exp");
        if ((!expedition && !same_name(type, "task")) || !game::next_cmd_arg(rest).empty()) {
            ui_message("Usage: /kickplayers exp or /kickplayers task");
            return true;
        }
        const auto scope = expedition ? KickPlayersScope::Expedition : KickPlayersScope::SharedTask;
        if (kick_players_available(scope)) request_kick_players(scope);
        else ui_message(expedition ? "Only the expedition leader can remove everyone from the expedition."
                                   : "Only the shared-task leader can end the shared task for everyone.");
        return true;
    }
    if (h == "Cmd_dzhelp") {
        // Cmd_dzhelp @0x4ec890: seven help lines.
        for (std::uint32_t id : {0xdd1u, 0xdd0u, 0xdcfu, 0xdcbu, 0xdccu, 0xdcdu, 0xdceu}) system(id);
        return true;
    }
    // The name commands take the first word (63 characters), an empty one too: their usage lines (0xdcb..0xdce) only
    // show for a null argument, which InterpretCmd never passes.
    if (h == "Send_OP_DzAddPlayer") { send_zone(encode_dz_add_player(game::next_cmd_arg(rest).substr(0, 63))); return true; }
    if (h == "Cmd_dzremoveplayer") { send_zone(encode_dz_remove_player(game::next_cmd_arg(rest).substr(0, 63))); return true; }
    if (h == "Cmd_dzmakeleader") { send_zone(encode_dz_make_leader(game::next_cmd_arg(rest).substr(0, 63))); return true; }
    if (h == "Cmd_dzswapplayer") {
        // Cmd_dzswapplayer @0x4ec4c0: the first word is the member to remove, the second the one to add.
        std::string remove = game::next_cmd_arg(rest).substr(0, 63);
        std::string add = game::next_cmd_arg(rest).substr(0, 63);
        send_zone(encode_dz_swap_player(add, remove));
        return true;
    }
    if (h == "Cmd_dzplayerlist") { send_zone(encode_dz_player_list()); return true; }
    if (h == "Send_OP_DzListTimers") { send_zone(encode_dz_list_timers()); return true; }
    if (h == "Send_OP_DzQuit_004ec7f0") { send_zone(encode_dz_quit()); return true; }
    if (h == "Cmd_compareexpedraid") {
        // Cmd_compareexpedraid @0x4eda40: the expedition's members not in the raid, then the raid's members not in
        // the expedition (the exe's own English lines).
        for (const auto& m : expedition_.members)
            if (!raid_.is_member(m.name))
                chat(ChatEvent::Kind::System, m.name + " is in your current expedition but not in your raid.");
        for (const auto& r : raid_.members)
            if (std::none_of(expedition_.members.begin(), expedition_.members.end(),
                             [&](const DzMember& m) { return same_name(m.name, r.name); }))
                chat(ChatEvent::Kind::System, r.name + " is not in your current expedition but is in your raid.");
        return true;
    }
    return false;
}

} // namespace hailstone::net
