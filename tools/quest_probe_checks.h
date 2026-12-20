#pragma once

// playprobe's quest runner: the parts of the step 4 checks (tools/quest_probe_step4.inc) that read no connection,
// kept apart so tests/quest_probe_checks_test.cpp pins them. Test tool code: nothing in the client calls it.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/byte_io.h"
#include "game/fellowship_categories.h"
#include "game/world_state.h"
#include "game/zone_names.h"
#include "net/content_feed.h"
#include "net/handshake_packets.h"
#include "net/packet.h"
#include "net/quest_npc_packets.h"
#include "net/session_packets.h"
#include "net/zone_link_packets.h"
#include "plugin/policy.h"

namespace hailstone::probe {

inline std::string ascii_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::string trim(std::string_view s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return std::string(s.substr(b, e - b + 1));
}

// A spawn's or a quest NPC's name as the checks compare it: game::display_name (no '#', no trailing digits, '_' as
// ' '), lower case. "Captain_Tillin", "captain tillin" and the spawn "Captain_Tillin000" all give "captain tillin".
inline std::string name_key(const std::string& name) { return ascii_lower(game::display_name(name)); }

// A zone named by id or short name; 0 when it is neither.
inline std::uint32_t zone_arg(const std::string& word) {
    if (word.empty()) return 0;
    if (std::all_of(word.begin(), word.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }))
        return static_cast<std::uint32_t>(std::strtoul(word.c_str(), nullptr, 10));
    return game::zone_id_by_short_name(ascii_lower(word));
}

// "key = value" with the spaces around '=' and at the ends dropped, the key in lower case; a line without '=' is
// only trimmed.
inline std::string policy_line_key(std::string_view line) {
    const std::string t = trim(line);
    const auto eq = t.find('=');
    if (eq == std::string::npos) return t;
    return ascii_lower(trim(std::string_view(t).substr(0, eq))) + " = " + trim(std::string_view(t).substr(eq + 1));
}

// Whether the policy text (hailstone.cfg's form, as feed domain 6 carries it) holds LINE. "[section] key = value"
// looks only in that section; a LINE without a section anywhere. Spaces around '=' and the key's case do not count;
// the value's case does. Comments (';' or '#' first) are not lines.
inline bool policy_has_line(std::string_view text, std::string_view line) {
    std::string want_section;
    std::string_view rest = line;
    {
        const std::string t = trim(line);
        if (!t.empty() && t.front() == '[') {
            const auto close = t.find(']');
            if (close == std::string::npos) return false;
            want_section = ascii_lower(trim(std::string_view(t).substr(1, close - 1)));
            rest = std::string_view(line).substr(line.find(']') + 1);
        }
    }
    const std::string want = policy_line_key(rest);
    if (want.empty()) return false;
    std::string section;
    std::size_t from = 0;
    while (from <= text.size()) {
        std::size_t end = text.find('\n', from);
        if (end == std::string_view::npos) end = text.size();
        const std::string l = trim(text.substr(from, end - from));
        from = end + 1;
        if (l.empty() || l.front() == ';' || l.front() == '#') continue;
        if (l.front() == '[') {
            const auto close = l.find(']');
            section = ascii_lower(trim(std::string_view(l).substr(1, close == std::string::npos ? l.size() - 1 : close - 1)));
            continue;
        }
        if ((want_section.empty() || section == want_section) && policy_line_key(l) == want) return true;
    }
    return false;
}

// "on" / "off" for the words a hailstone.cfg takes for a switch (on, off, true, false, yes, no; any case); anything
// else as it is, trimmed.
inline std::string rule_word(std::string_view v) {
    const std::string l = ascii_lower(trim(v));
    if (l == "on" || l == "true" || l == "yes") return "on";
    if (l == "off" || l == "false" || l == "no") return "off";
    return trim(v);
}

// The rule the client plays by, named "section.key" (hailstone.cfg's names): "on" / "off" for a switch, a number
// as text, a script section's value as written. nullopt for a name the rules do not have.
inline std::optional<std::string> rule_value(const plugin::Rules& r, std::string_view name) {
    const std::string n = ascii_lower(std::string(name));
    const auto dot = n.find('.');
    if (dot == std::string::npos) return std::nullopt;
    const std::string section = n.substr(0, dot), key = n.substr(dot + 1);
    const auto sw = [](bool on) { return std::optional<std::string>(on ? "on" : "off"); };
    if (section == "map" && key == "vanilla") return sw(r.map_vanilla);
    if (section == "camping" && key == "client_fast_camp") return sw(r.client_fast_camp);
    if (section == "abilities" && key == "autoskill") return sw(r.autoskill);
    if (section == "movement" && key == "npc_collision") return sw(r.npc_collision);
    if (section == "movement" && key == "passable_ladders") return sw(r.passable_ladders);
    if (section == "movement" && key == "solid_ladders") return sw(r.solid_ladders);
    if (section == "client" && key == "deny") return sw(r.deny_client);
    if (section == "management" && key == "min_status") return std::to_string(r.management_min_status);
    if (section == "qol")
        for (const auto& q : plugin::kQolRuleKeys)
            if (q.key == key) return sw(r.qol.*q.field);
    if (auto s = r.script_sections.find(section); s != r.script_sections.end())
        if (auto v = s->second.find(key); v != s->second.end()) return v->second;
    return std::nullopt;
}

// The applied feed's text row: domain `domain`, key `key`; nullopt when the store has none.
inline std::optional<std::string> fed_row(const net::ContentStore& store, std::uint8_t domain, const std::string& key) {
    const auto it = store.rows().find({domain, key});
    if (it == store.rows().end()) return std::nullopt;
    return it->second;
}

// The feed's policy domain and its one row (hailstone-native.md: domain 6, key "1", the client form of
// hs_client_policy). The kit categories (domain 7) are applied by the connection (GameConnection::kit_categories).
inline constexpr std::uint8_t kFedPolicyDomain = 6;

// playprobe --build TEXT: the Hailstone hello inside OP_SendLoginInfo (net/handshake_packets.h) given TEXT as its
// build. False (the packet unchanged) when the packet carries no hello.
inline bool set_hello_build(net::AppPacket& p, std::string_view build) {
    constexpr std::size_t kBuildAt = net::kClientHelloOffset + 16; // magic, protocol, reserved, caps, content version
    if (p.data.size() < net::kClientHelloOffset + net::kClientHelloSize) return false;
    ByteReader r(std::span<const std::byte>(p.data).subspan(net::kClientHelloOffset, net::kClientHelloSize));
    if (!net::read_client_hello(r)) return false;
    const std::size_t n = std::min(build.size(), net::kClientHelloBuildSize - 1);
    for (std::size_t i = 0; i < net::kClientHelloBuildSize; ++i)
        p.data[kBuildAt + i] = i < n ? static_cast<std::byte>(build[i]) : std::byte{0};
    return true;
}

// OP_HailstoneSession 0x1442 (hailstone-native.md, slice N8c; net/session_packets.h), world or zone -> client. The
// probe reads it itself too, so expect-account-status can print what the packets said beside what the connection holds.
inline constexpr std::uint16_t kOpHailstoneSession = net::kOpHailstoneSession;
inline constexpr std::uint32_t kHailstoneSessionMagic = net::kHailstoneSessionMagic;
inline std::optional<std::uint16_t> session_account_status(const net::AppPacket& p) {
    const auto v = net::decode_hailstone_session(p);
    return v ? v->account_status : std::nullopt;
}

// give-money's coin, platinum first as the step takes it, into the trade's types (0 copper .. 3 platinum).
struct Purse {
    std::uint32_t coin[4] = {}; // copper, silver, gold, platinum
    std::uint64_t copper() const { return coin[0] + coin[1] * 10ull + coin[2] * 100ull + coin[3] * 1000ull; }
};
inline std::optional<Purse> purse_arg(std::string_view words) {
    Purse p;
    std::string w(words);
    std::size_t at = 0;
    for (int type = 3; type >= 0; --type) {
        while (at < w.size() && w[at] == ' ') ++at;
        if (at >= w.size() || !std::isdigit(static_cast<unsigned char>(w[at]))) return std::nullopt;
        char* end = nullptr;
        p.coin[type] = static_cast<std::uint32_t>(std::strtoul(w.c_str() + at, &end, 10));
        at = static_cast<std::size_t>(end - w.c_str());
    }
    while (at < w.size() && w[at] == ' ') ++at;
    if (at != w.size() || p.copper() == 0) return std::nullopt;
    return p;
}

// An answer the quest-npcs / zone-links steps count: one the connection took (a bad packet is logged and dropped
// there, so it must not count here either).
inline bool is_quest_npcs_reply(const net::AppPacket& p) {
    return p.opcode == net::kOpHsQuestNpcs && net::decode_quest_npcs(p).has_value();
}
inline bool is_zone_links_reply(const net::AppPacket& p) {
    return p.opcode == net::kOpHsZoneLinks && net::decode_zone_links(p).has_value();
}

// expect-spawn's words: "NAME" (present within the step's time) or "NAME hold S" (present now and every moment for
// S seconds after). nullopt for no name or a bad hold.
struct SpawnArg {
    std::string name;
    int hold_seconds = 0; // 0: no hold
};
inline std::optional<SpawnArg> spawn_arg(std::string_view words) {
    const std::string w = trim(words);
    const auto at = w.find(" hold ");
    SpawnArg a;
    if (at == std::string::npos) {
        if (w.empty() || w.find(' ') != std::string::npos) return std::nullopt;
        a.name = w;
        return a;
    }
    a.name = trim(std::string_view(w).substr(0, at));
    const std::string n = trim(std::string_view(w).substr(at + 6));
    if (a.name.empty() || a.name.find(' ') != std::string::npos || n.empty() ||
        !std::all_of(n.begin(), n.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }) ||
        n.size() > 4)
        return std::nullopt;
    a.hold_seconds = std::atoi(n.c_str());
    if (a.hold_seconds <= 0) return std::nullopt;
    return a;
}

// expect-npc-name's "newest": the living NPC that arrived last (OP_ZoneEntry / OP_NewSpawn order, oldest first in
// `arrivals`), not the highest id: the zone reuses freed entity ids. 0 when none of them is here.
inline std::uint32_t newest_npc(const std::vector<std::uint32_t>& arrivals,
                                const std::unordered_map<std::uint32_t, game::Spawn>& spawns) {
    for (auto it = arrivals.rbegin(); it != arrivals.rend(); ++it) {
        const auto s = spawns.find(*it);
        if (s != spawns.end() && s->second.is_npc && !s->second.is_corpse) return *it;
    }
    return 0;
}
// Records an arrival: an id seen again moves to the end; the list keeps the last `cap`.
inline void note_arrival(std::vector<std::uint32_t>& arrivals, std::uint32_t id, std::size_t cap = 512) {
    if (id == 0) return;
    arrivals.erase(std::remove(arrivals.begin(), arrivals.end(), id), arrivals.end());
    arrivals.push_back(id);
    if (arrivals.size() > cap) arrivals.erase(arrivals.begin(), arrivals.begin() + static_cast<std::ptrdiff_t>(arrivals.size() - cap));
}

} // namespace hailstone::probe
