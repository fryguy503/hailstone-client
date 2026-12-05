#include "app/world_objects.h"

#include "game/zone_ladders.h"
#include "net/game_connection.h"

namespace hailstone::app {

namespace {

game::mechanics::LadderSwitch ladder_at(const game::GroundObject& o, float height) {
    game::mechanics::LadderSwitch l;
    l.type = game::mechanics::kLadderSwitchType;
    l.x = o.position.x;
    l.y = o.position.y;
    l.z = o.position.z;
    l.heading = o.heading;
    l.height = height;
    return l;
}

} // namespace

// EQObject_Construct @0x503e20 gives the actor type 6 (Ladder) when the
// object's actor tag starts with "LADDER" (case-insensitive, 6 characters).
// The ladder actor's height (its vtable +0x60) is not traced: the top of the
// model's solid bounds at its scale is used.
std::optional<game::mechanics::LadderSwitch> WorldObjects::ladder(const net::GameConnection& conn,
                                                                  std::uint32_t drop_id) const {
    for (const auto& o : conn.ground_objects()) {
        if (o.drop_id != drop_id) continue;
        if (!game::is_ladder_actor(o.name)) return std::nullopt;
        auto it = objects_.find(drop_id);
        const float height = it != objects_.end() && it->second.model ? it->second.model->shape.hi.z * it->second.scale : 0.0f;
        return ladder_at(o, height);
    }
    return std::nullopt;
}

std::optional<game::mechanics::LadderSwitch> WorldObjects::scene_ladder(std::uint32_t index) const {
    const auto it = named_scene_.find(index);
    if (it == named_scene_.end() || !it->second.model || !game::is_ladder_actor(it->second.source.name))
        return std::nullopt;
    const auto& p = it->second;
    return ladder_at(p.source, p.model->shape.hi.z * p.scale);
}

} // namespace hailstone::app
