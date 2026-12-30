// Adapted from Beacon 0.2.3, Copyright (c) 2026 Fryguy, MIT. See THIRD_PARTY.md.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <glm/vec3.hpp>

namespace hailstone::game {
struct GroupState;
struct RaidState;
struct SocialState;
struct Spawn;
struct WorldState;

namespace pings {

// Beacon v1 wire values. The first six kinds also give the wheel's clockwise order.
enum class Kind { Danger, Assist, Move, Mana, Regroup, Camp, Clear };
enum class Scope { Group = 0, Raid = 1 };
inline constexpr std::array names{"Alert", "Assist", "Moving here", "Low mana", "Regroup", "Camp", "Clear camp"};
constexpr const char* label(Kind k) { return names[static_cast<std::size_t>(k)]; }
constexpr const char* channel(Scope s) { return s == Scope::Raid ? "Raid" : "Group"; }
// The saved preference (0 Auto, 1 Group, 2 Raid) only matters when both rosters are active.
constexpr std::optional<Scope> audience(int choice, bool grouped, bool raided) {
    if (grouped && (!raided || choice == 1)) return Scope::Group;
    if (raided) return Scope::Raid;
    return std::nullopt;
}

using Point = glm::vec3; // Zone-file coordinates.
struct Ping {
    Kind kind{};
    Scope scope{};
    std::uint32_t zone{}, instance{}, actor{};
    Point point{0.0f};
    std::string sender;
    std::uint32_t npcTag{}; // Zero for players and ground. Incarnation tokens are local to one client.
};

bool eligible(const Spawn& spawn);
std::uint32_t npcTag(const Spawn& spawn);
bool matches(const Ping& ping, const Spawn& spawn);
bool ignored(std::string_view sender, const SocialState& social);
std::string displayName(const Spawn& spawn);
std::string callout(const Ping& ping, const Spawn* actor, std::uint32_t self);

// The relay supplies the name. Check it against the spawn ID in the body and the current roster.
std::string encode(const Ping& ping, std::uint32_t sender);
std::optional<Ping> decode(std::string_view sender, std::string_view payload, std::uint32_t zone,
                           std::uint32_t instance, const WorldState& world, const GroupState& group,
                           const RaidState& raid, const SocialState& social);

int sector(float x, float y, float dead);
struct Screen {
    float x{}, y{};
};
std::optional<Screen> project(const float* matrix, const float* viewport, Point point);

using Time = std::int64_t; // Caller-supplied monotonic milliseconds.
inline constexpr Time lifetime = 7000;
inline constexpr Time interval = 8000;
inline constexpr Time soundInterval = 3400;

struct Budget {
    std::array<Time, 3> refill{};
    int available(Time now) const;
    bool take(Time now);
};

struct Mark {
    Ping ping;
    Time until{};
    std::uint64_t incarnation{};
    bool lastKnown{};
    bool present(Time now) const { return until > now; }
};

struct State {
    Budget local;
    struct Peer {
        std::string name;
        Budget limit;
    };
    std::array<Peer, 80> peers{};
    std::array<Mark, 5> marks{}; // Three transient calls and one camp per audience.
    Time nextSound{};

    bool allowRemote(std::string_view sender, Time now);
    bool chime(Time now);
    Mark& camp(Scope scope) { return marks[3 + static_cast<std::size_t>(scope)]; }
    const Mark& camp(Scope scope) const { return marks[3 + static_cast<std::size_t>(scope)]; }
    void leave(Scope scope);
    void retireIgnored(const SocialState& social);
    bool apply(const Ping& ping, std::uint64_t incarnation, Time now);
};

} // namespace pings
} // namespace hailstone::game
