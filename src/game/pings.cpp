// Adapted from Beacon 0.2.3, Copyright (c) 2026 Fryguy, MIT. See THIRD_PARTY.md.
#include "game/pings.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>

#include "core/ascii_case.h"
#include "game/group.h"
#include "game/social.h"
#include "game/world_geometry.h"
#include "game/world_state.h"
#include "net/ping_transport.h"

namespace hailstone::game::pings {
namespace {

bool letter(char ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'); }

bool validPoint(Point point) {
    const auto valid = [](float x) { return std::isfinite(x) && std::abs(x) <= kWorldGeometryMaxCoordinate; };
    return valid(point.x) && valid(point.y) && valid(point.z);
}

bool validPing(const Ping& p) {
    if ((p.scope != Scope::Group && p.scope != Scope::Raid) || p.kind < Kind::Danger || p.kind > Kind::Clear ||
        !p.zone || !validPoint(p.point)) return false;
    if (p.kind == Kind::Camp || p.kind == Kind::Clear) return !p.actor && !p.npcTag;
    return !p.npcTag || (p.actor && p.kind != Kind::Mana);
}

bool take(std::string_view& line, std::string_view token) {
    if (!line.starts_with(token)) return false;
    line.remove_prefix(token.size());
    return true;
}

bool number(std::string_view& line, std::uint32_t& result) {
    if (line.empty()) return false;
    const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), result);
    if (error != std::errc{} || (end - line.data() > 1 && line.front() == '0')) return false;
    line.remove_prefix(static_cast<std::size_t>(end - line.data()));
    return true;
}

// Parse only the fixed two-decimal representation. Check the bound before rounding to float.
bool coordinate(std::string_view& line, float& result) {
    const bool negative = take(line, "-");
    std::uint32_t integer{};
    if (!number(line, integer) || !take(line, ".") || line.size() < 2 || line[0] < '0' || line[0] > '9' ||
        line[1] < '0' || line[1] > '9') return false;
    const double value = integer + ((line[0] - '0') * 10 + (line[1] - '0')) / 100.0;
    line.remove_prefix(2);
    if (value > kWorldGeometryMaxCoordinate) return false;
    result = static_cast<float>(negative ? -value : value);
    return true;
}

} // namespace

bool eligible(const Spawn& spawn) {
    // HP can be unknown or rounded to zero while alive. A corpse can retain the same ID and incarnation.
    return spawn.id && spawn.incarnation && !spawn.removal_pending && !spawn.is_corpse && !spawn.mercenary &&
           !spawn.pet_owner_id && !spawn.name.empty() && validPoint(spawn.position);
}

std::uint32_t npcTag(const Spawn& spawn) {
    if (!spawn.is_npc || spawn.name.empty()) return 0;
    // Beacon's SDK record holds 63 bytes of the original server name, including any numeric suffix.
    std::uint32_t tag = 2166136261u;
    for (char ch : std::string_view(spawn.name).substr(0, 63))
        tag = (tag ^ static_cast<unsigned char>(ch)) * 16777619u;
    tag = (tag ^ spawn.race) * 16777619u;
    tag = (tag ^ spawn.class_id) * 16777619u;
    return tag ? tag : 1u;
}

bool matches(const Ping& ping, const Spawn& spawn) {
    return ping.actor == spawn.id && eligible(spawn) && ping.npcTag == npcTag(spawn);
}

bool ignored(std::string_view sender, const SocialState& social) {
    // As in GameConnection::is_ignored, ignore the chat server prefix on ignore-list entries.
    for (std::string_view entry : social.ignored) {
        const auto dot = entry.rfind('.');
        if (dot != entry.npos) entry.remove_prefix(dot + 1);
        if (iequals(entry, sender)) return true;
    }
    return false;
}

std::string displayName(const Spawn& spawn) {
    // Limit chat to ordinary name characters even when a server sends command or macro syntax.
    std::string out;
    for (char ch : display_name(spawn.name)) {
        if (letter(ch) || (ch >= '0' && ch <= '9') || ch == '-' || ch == '\'') out += ch;
        else if (ch == ' ' && !out.empty() && out.back() != ' ') out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out.empty() ? "target" : out;
}

std::string callout(const Ping& ping, const Spawn* actor, std::uint32_t self) {
    std::string line = "[PING] ";
    if (ping.kind == Kind::Clear) return line + "Camp cleared";
    if (ping.kind == Kind::Assist && ping.npcTag) line += "Attack";
    else if (ping.kind == Kind::Move && ping.actor) line += "Moving";
    else line += label(ping.kind);
    if (ping.actor && actor) {
        if (ping.kind == Kind::Mana && ping.actor == self) return line;
        return line + (ping.kind == Kind::Move ? " to " : " on ") + displayName(*actor);
    }
    return line + std::format(" @ {:.2f}, {:.2f}, {:.2f}", ping.point.y, ping.point.x, ping.point.z);
}

// Beacon v1: version scope zone instance sender actor npcTag kind Y X Z. Never encode a name or local incarnation.
std::string encode(const Ping& ping, std::uint32_t sender) {
    if (!sender || !validPing(ping)) return {};
    return std::format("1 {} {} {} {} {} {} {} {:.2f} {:.2f} {:.2f}", static_cast<int>(ping.scope), ping.zone,
                       ping.instance, sender, ping.actor, ping.npcTag, static_cast<int>(ping.kind),
                       ping.point.y, ping.point.x, ping.point.z);
}

std::optional<Ping> decode(std::string_view sender, std::string_view payload, std::uint32_t zone,
                           std::uint32_t instance, const WorldState& world, const GroupState& group,
                           const RaidState& raid, const SocialState& social) {
    if (payload.size() > net::kPingMaxPayload || !world.player_id || sender.empty() || sender.size() > 63 ||
        !std::all_of(sender.begin(), sender.end(), letter) || ignored(sender, social)) return {};
    Ping ping;
    std::uint32_t scope{}, kind{}, id{};
    if (!take(payload, "1 ") || !number(payload, scope) || scope > static_cast<std::uint32_t>(Scope::Raid) ||
        !take(payload, " ") || !number(payload, ping.zone) || ping.zone != zone ||
        !take(payload, " ") || !number(payload, ping.instance) || ping.instance != instance ||
        !take(payload, " ") || !number(payload, id) || !id || id == world.player_id ||
        !take(payload, " ") || !number(payload, ping.actor) ||
        !take(payload, " ") || !number(payload, ping.npcTag) ||
        !take(payload, " ") || !number(payload, kind) || kind > static_cast<std::uint32_t>(Kind::Clear) ||
        !take(payload, " ") || !coordinate(payload, ping.point.y) ||
        !take(payload, " ") || !coordinate(payload, ping.point.x) ||
        !take(payload, " ") || !coordinate(payload, ping.point.z) || !payload.empty()) return {};
    ping.scope = static_cast<Scope>(scope);
    ping.kind = static_cast<Kind>(kind);
    if (!validPing(ping)) return {};

    const auto* self = world.player();
    if (self && iequals(sender, self->name)) return {};
    const auto peer = world.spawns.find(id);
    if (peer == world.spawns.end()) return {};
    const auto& player = peer->second;
    if (player.id != id || !eligible(player) || player.is_npc || !iequals(sender, player.name)) return {};
    if (ping.scope == Scope::Raid) {
        if (!raid.active || !raid.is_member(player.name)) return {};
    } else {
        const int slot = group.slot_of(player.name);
        if (!group.active || slot < 0) return {};
        const auto& member = group.slots[static_cast<std::size_t>(slot)];
        if (member.offline || member.merc) return {};
    }
    if (ping.actor) {
        // An NPC can arrive after the ping. Keep its last position until a matching spawn appears.
        const auto actor = world.spawns.find(ping.actor);
        if (actor == world.spawns.end() ? !ping.npcTag : !matches(ping, actor->second)) return {};
    }
    ping.sender = player.name;
    return ping;
}

int sector(float x, float y, float dead) {
    if (!std::isfinite(x) || !std::isfinite(y) || std::hypot(x, y) <= dead) return -1;
    // Screen Y increases downwards. Alert points north, then clockwise in 60 degree steps.
    return static_cast<int>(std::floor(std::atan2(x, -y) * (3.0 / std::numbers::pi) + 6.5)) % 6;
}

std::optional<Screen> project(const float* matrix, const float* viewport, Point point) {
    const auto component = [&](int i) {
        return matrix[i] * point.x + matrix[4 + i] * point.y + matrix[8 + i] * point.z + matrix[12 + i];
    };
    const float w = component(3);
    if (!(w > .1f)) return {};
    const float x = component(0) / w, y = component(1) / w;
    if (!(std::abs(x) <= 1.f && std::abs(y) <= 1.f)) return {};
    return Screen{viewport[0] + (x + 1.f) * .5f * viewport[2], viewport[1] + (1.f - y) * .5f * viewport[3]};
}

int Budget::available(Time now) const {
    return static_cast<int>(std::count_if(refill.begin(), refill.end(), [now](Time t) { return t <= now; }));
}

bool Budget::take(Time now) {
    if (refill.front() > now) return false;
    refill = {refill[1], refill[2], now + interval};
    return true;
}

bool State::allowRemote(std::string_view sender, Time now) {
    auto match = std::find_if(peers.begin(), peers.end(), [&](const Peer& p) { return iequals(p.name, sender); });
    if (match == peers.end()) {
        match = std::find_if(peers.begin(), peers.end(), [&](const Peer& p) { return p.limit.refill.back() <= now; });
        if (match == peers.end()) return false;
        match->name = sender;
    }
    return match->limit.take(now);
}

bool State::chime(Time now) {
    if (now < nextSound) return false;
    nextSound = now + soundInterval;
    return true;
}

void State::leave(Scope scope) {
    for (auto& mark : marks)
        if (mark.ping.scope == scope) mark = {};
}

void State::retireIgnored(const SocialState& social) {
    if (social.ignored.empty()) return;
    for (auto& mark : marks)
        if (mark.until && ignored(mark.ping.sender, social)) mark = {};
}

bool State::apply(const Ping& ping, std::uint64_t incarnation, Time now) {
    if (ping.kind == Kind::Clear) {
        auto& current = camp(ping.scope);
        if (!current.present(now) || !iequals(current.ping.sender, ping.sender)) return false;
        current = {};
        return true;
    }
    if (ping.kind == Kind::Camp) {
        auto& current = camp(ping.scope);
        current = {};
        current.ping = ping;
        current.ping.actor = 0;
        current.ping.npcTag = 0;
        current.until = std::numeric_limits<Time>::max();
        return true;
    }
    Mark* next = &marks[0];
    for (std::size_t i = 0; i < 3; ++i) {
        auto& candidate = marks[i];
        // Keep only the newest call from a sender and the newest label on an actor.
        if (candidate.present(now) && (iequals(candidate.ping.sender, ping.sender) ||
                                      (ping.actor && ping.actor == candidate.ping.actor))) candidate = {};
        if (candidate.until < next->until) next = &candidate;
    }
    *next = {ping, now + lifetime, incarnation, false};
    return true;
}

} // namespace hailstone::game::pings
