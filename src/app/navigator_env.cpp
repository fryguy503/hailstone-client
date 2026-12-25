#include "app/navigator_env.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "app/world_objects.h"
#include "core/config.h"
#include "game/clicks.h"
#include "game/collision.h"
#include "game/mechanics/character.h"
#include "game/mechanics/abilities.h"
#include "game/mechanics/melee.h"
#include "game/swept_sphere.h"
#include "net/game_connection.h"

namespace hailstone::app {

std::optional<float> melee_range_to(const net::GameConnection& conn, std::uint32_t id) {
    const auto& world = conn.world();
    const game::Spawn* me = world.player();
    auto it = world.spawns.find(id);
    if (!me || it == world.spawns.end()) return std::nullopt;
    auto actor = [](const game::Spawn& s) {
        game::mechanics::SkillActor a;
        a.melee_radius = s.melee_radius;
        a.scale = s.heights.model_scale;
        a.avatar_height = s.heights.avatar_height;
        return a;
    };
    const auto a = actor(*me), b = actor(it->second);
    return game::mechanics::melee_range(&a, &b);
}

bool use_door(net::GameConnection& conn, const WorldObjects& objects, const game::mechanics::Character* ch,
              std::uint8_t id, std::optional<glm::vec3> hit) {
    const game::Door* d = conn.door(id);
    if (!d) return false;
    game::SwitchClickInput in;
    in.switch_damage = game::switch_damage(d->type);
    if (const net::Item* held = conn.inventory().cursor()) {
        in.item_on_cursor = true;
        in.item_base_type = held->item_class;
        in.item_type = held->item_type;
        in.item_id = static_cast<std::int32_t>(held->id);
    }
    auto use = game::clicked_switch(in, [&](std::int32_t skill) {
        return ch ? ch->adjusted_skill(static_cast<std::uint32_t>(skill))
                  : conn.skill_value(static_cast<std::uint32_t>(skill));
    });
    return conn.click_door(id, objects.door_radius(id), use.key, use.skill, hit);
}

bool door_reachable(const net::GameConnection& conn, const WorldObjects& objects, std::uint8_t id,
                    std::optional<glm::vec3> hit) {
    return conn.door_in_reach(id, objects.door_radius(id), hit);
}

Navigator::Env navigator_env(NavigatorSources sources, const Config& config) {
    auto src = std::make_shared<NavigatorSources>(std::move(sources));
    Navigator::Env nenv;
    nenv.spawn = [src](std::uint32_t id) -> const game::Spawn* {
        net::GameConnection* conn = src->connection();
        if (!conn) return nullptr;
        auto it = conn->world().spawns.find(id);
        return it == conn->world().spawns.end() ? nullptr : &it->second;
    };
    nenv.melee_range = [src](std::uint32_t id) -> std::optional<float> {
        net::GameConnection* conn = src->connection();
        return conn ? melee_range_to(*conn, id) : std::nullopt;
    };
    nenv.line_of_sight = [src](const glm::vec3& a, const glm::vec3& b) {
        const game::CollisionMesh* c = src->collision();
        return c && c->line_of_sight(a, b);
    };
    nenv.door = [src](std::uint8_t id) -> const game::Door* {
        net::GameConnection* conn = src->connection();
        return conn ? conn->door(id) : nullptr;
    };
    nenv.doors = [src] {
        std::vector<const game::Door*> v;
        if (net::GameConnection* conn = src->connection())
            for (const game::Door& d : conn->doors()) v.push_back(&d);
        return v;
    };
    nenv.use_door = [src](std::uint8_t id) {
        net::GameConnection* conn = src->connection();
        const WorldObjects* objects = src->objects();
        return conn && objects && use_door(*conn, *objects, src->character ? src->character() : nullptr, id);
    };
    nenv.door_reachable = [src](std::uint8_t id) {
        net::GameConnection* conn = src->connection();
        const WorldObjects* objects = src->objects();
        return conn && objects && door_reachable(*conn, *objects, id);
    };
    nenv.ground_object = [src](std::uint32_t id) -> const game::GroundObject* {
        net::GameConnection* conn = src->connection();
        if (!conn) return nullptr;
        for (const game::GroundObject& o : conn->ground_objects())
            if (o.drop_id == id) return &o;
        return nullptr;
    };
    nenv.click_object = [src](std::uint32_t id) {
        net::GameConnection* conn = src->connection();
        return conn && conn->click_object(id);
    };
    nenv.door_in_way = [src](const glm::vec3& from, const glm::vec3& to) -> std::optional<std::uint8_t> {
        const WorldObjects* objects = src->objects();
        if (!objects) return std::nullopt;
        game::SphereSweep s = game::SphereSweep::make(from, to, 2.0f);
        if (!s.valid()) return std::nullopt;
        std::vector<WorldObjects::DoorHit> hits;
        objects->sweep_sphere(s, &hits);
        // Passing the doors not shut (Navigator::passes_open_doors): the first shut one, behind any open leaf.
        net::GameConnection* conn = src->connection();
        Navigator* nav = src->navigator ? src->navigator() : nullptr;
        const bool pass = nav && nav->options().pass_open_doors && conn;
        std::erase_if(hits, [&](const WorldObjects::DoorHit& h) {
            const game::Door* d = pass ? conn->door(h.id) : nullptr;
            return d && d->state != game::kSwitchClosed;
        });
        if (hits.empty()) return std::nullopt;
        auto first = std::min_element(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.t < b.t; });
        return first->id;
    };
    // The same way as MQ's own lines (/nav's), so they reach the chat and the log alike.
    nenv.chat = [src](const std::string& t) {
        if (net::GameConnection* conn = src->connection()) conn->ui_message(t);
        else if (src->chat_without_connection) src->chat_without_connection(t);
    };
    nenv.request_server_path = [src](std::uint32_t id, game::ServerPathOrigin origin) {
        net::GameConnection* conn = src->connection();
        return conn ? conn->request_quiet_path(id, origin) : game::ServerPathLease{};
    };
    nenv.server_path = [src](const game::ServerPathLease& lease) -> std::optional<std::vector<glm::vec3>> {
        net::GameConnection* conn = src->connection();
        return conn ? conn->take_quiet_path(lease) : std::nullopt;
    };
    nenv.cancel_server_path = [src](const game::ServerPathLease& lease) {
        if (net::GameConnection* conn = src->connection()) conn->cancel_server_path(lease);
    };
    nenv.interaction_context = [src]() -> std::uint64_t {
        net::GameConnection* conn = src->connection();
        return conn ? conn->interaction_context() : 0;
    };
    nenv.started = [src] {
        net::GameConnection* conn = src->connection();
        if (conn && conn->follow_target()) conn->stop_follow(false);
    };
    nenv.threads = std::clamp(config.get_int("nav.threads", 2), 1, 8);
    // On by default: a zone with no cached mesh starts building it at the zone-in, so it is there when first wanted.
    nenv.prebuild = config.get_bool("nav.prebuild", true);
    nenv.assist_follow = config.get_bool("nav.follow", true);
    return nenv;
}

} // namespace hailstone::app
