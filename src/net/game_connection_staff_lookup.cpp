#include "net/game_connection.h"

#include <format>

#include "core/ascii_case.h"
#include "net/packet_io.h"
#include "net/staff_lookup_packets.h"

namespace hailstone::net {

namespace {

constexpr std::int64_t kLookupTimeoutMs = 10000;

std::string_view trim_args(std::string_view args) {
    const auto start = args.find_first_not_of(" \t");
    return start == std::string_view::npos ? std::string_view{} : args.substr(start, args.find_last_not_of(" \t") - start + 1);
}

} // namespace

bool GameConnection::staff_lookup_command(std::string_view command, std::string_view args) {
    if (command != "/gmfind" && command != "/servers" && command != "/searchcorpse" &&
        command != "/emotezone" && command != "/emoteworld" && command != "/emoteworldpacket" &&
        command != "/toggletell")
        return false;
    if (!player_is_gm() || !in_zone_before_exit() || zone_change_pending_ || pstatus_.dead) return true;
    if (command == "/gmfind" && !allow_server_command(command)) return true;
    if (command == "/emoteworldpacket" && !allow_server_command("/emoteworld")) return true;

    args = trim_args(args);
    const auto notice = [this](std::string text) { chat(ChatEvent::Kind::System, std::move(text)); };
    if (command == "/gmfind") {
        if (args.empty()) {
            if (const auto target = world_.spawns.find(world_.target_id); target != world_.spawns.end())
                args = target->second.name;
        }
        auto packet = encode_staff_player_lookup(args, character_);
        if (!packet) {
            notice("Select a target or enter /gmfind <character name>.");
            return true;
        }
        const auto now = session_now_ms();
        if (staff_lookup_pending_ && now < staff_lookup_pending_->expires_ms) {
            notice("A staff lookup is already waiting for a reply.");
        } else if (send_zone(*packet)) {
            staff_lookup_pending_ = PendingStaffLookup{std::string(args), now + kLookupTimeoutMs};
        }
    } else if (command == "/servers") {
        if (args.empty()) send_zone(encode_staff_servers(world_.player_id));
        else notice("Usage: /servers");
    } else if (command == "/searchcorpse") {
        if (auto packet = encode_staff_corpse_search(args)) {
            if (send_zone(*packet))
                staff_corpse_pending_ = PendingStaffLookup{std::string(args), session_now_ms() + kLookupTimeoutMs};
        } else {
            notice("Usage: /searchcorpse <character name>");
        }
    } else if (command == "/emotezone") {
        if (auto packet = encode_staff_zone_emote(args)) send_zone(*packet);
        else notice("Enter a zone announcement of up to 511 bytes without percent signs.");
    } else if (command == "/emoteworldpacket") {
        if (auto packet = encode_staff_world_emote(args)) send_zone(*packet);
        else notice("Enter a world announcement of up to 511 bytes without percent signs.");
    } else if (command == "/emoteworld") {
        if (auto text = staff_world_emote_command(args)) {
            if (!chat_blocked_) send_channel(8, {}, *text);
        } else {
            notice("Enter a world announcement of up to 511 bytes without percent signs.");
        }
    } else {
        if (iequals(args, "on")) send_zone(encode_staff_tell_toggle(true));
        else if (iequals(args, "off")) send_zone(encode_staff_tell_toggle(false));
        else notice("Usage: /toggletell on|off");
    }
    return true;
}

bool GameConnection::handle_staff_lookup(const AppPacket& packet) {
    const auto opcode = from_wire(packet.opcode);
    if (opcode != Op::GMFind && opcode != Op::GMSearchCorpse) return false;
    if (!player_is_gm() || !in_zone_before_exit() || zone_change_pending_) return true;
    const auto now = session_now_ms();
    if (opcode == Op::GMSearchCorpse) {
        if (!staff_corpse_pending_ || now >= staff_corpse_pending_->expires_ms) return true;
        auto result = decode_staff_corpse_result(packet);
        if (result && iequals(result->character, staff_corpse_pending_->target))
            chat(ChatEvent::Kind::System, std::format("A corpse for {} was found in zone {}.",
                                                   result->character, result->zone));
        return true;
    }
    if (!staff_lookup_pending_ || now >= staff_lookup_pending_->expires_ms) return true;
    auto reply = decode_staff_lookup_reply(packet);
    if (!reply || !iequals(reply->target, staff_lookup_pending_->target) || !iequals(reply->requester, character_))
        return true;

    staff_lookup_pending_.reset();
    if (reply->found) {
        chat(ChatEvent::Kind::System, std::format("Found {} in zone {} at ({:.2f}, {:.2f}, {:.2f}).",
                                               reply->target, reply->zone, reply->x, reply->y, reply->z));
    } else {
        chat(ChatEvent::Kind::System, std::format("{} could not be found.", reply->target));
    }
    return true;
}

} // namespace hailstone::net
