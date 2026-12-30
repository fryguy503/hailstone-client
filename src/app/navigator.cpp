#include "app/navigator.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <limits>
#include <format>
#include <iterator>
#include <system_error>

#include <imgui.h>

#include "assets/regions.h"
#include "core/log.h"
#include "core/profile.h"
#include "core/process_serial.h"
#include "game/collision.h"
#include "game/coords.h"
#include "game/doors.h"
#include "game/world_state.h"
#include "nav/zone_nav.h"

namespace hailstone::app {

namespace {

// How often a walk to a moving spawn looks for a new path, and how far the spawn must have moved.
constexpr double kRepathSeconds = 0.5;
constexpr float kRepathMoved = 3.0f;
// A goal this far over or under where a walk ended is on another floor (nav::FollowerTuning::vertical_reach).
constexpr float kOtherFloor = 8.0f;
// A spawn walk (/nav id, target, spawn) may end this far under or over the spawn's feet: a levitating spawn floats
// above the floor its path ends on by more than the 8 a corner allows (Hailstone; MQ2Nav compares in 3D).
constexpr float kSpawnArriveHeight = 15.0f;
// /stick walks straight at its spot within this (flat), when the way is in plain sight; over the mesh beyond.
constexpr float kStickStraight = 40.0f;
// A swimmer heads up to climb out (the swim jump) when a shore is this near along the path (Navigator::swim_pitch,
// shore_ahead), looking for its floor from this far over the path (our numbers).
constexpr float kShoreReach = 12.0f;
constexpr float kShoreProbeUp = 8.0f;
// Climbing a ladder (Navigator::steer_ladder, our numbers): the look pitch up or down it, and how near its other end
// a walk that found a new path on it still counts as on it.
constexpr float kLadderPitch = 1.2f;
constexpr float kLadderNear = 8.0f;
constexpr float kLadderOff = 2.0f; // this near the far end's floor: off the ladder
// How far on along the path a swimmer aims its pitch (Navigator::swim_pitch).
constexpr float kSwimAhead = 4.0f;
// /afollow's view of the spawn's feet. A player's is where its last position update put it (Spawn::update_position),
// not where the steps between updates moved it on (WorldState::smooth): seen in game, before a swimmer was stepped
// at the water's pace, those ran it up to 35 ahead of where it was and snapped it back at each update, so the trail
// ran ahead of it and doubled back, and one snap of more than kAFollowWarp was taken for a warp. An NPC's (a pet's
// too) is where it is drawn: EQEmu sends a moving NPC's update when it starts, when its speed changes, and otherwise
// only every 5 s (MobMovementManager), so between updates the steps are where it is, and its updates alone would
// jump the trail by up to a warp. A rider's (Spawn::on_vehicle) too: it is drawn following the boat, which its own
// updates do not. Hailstone's choice.
glm::vec3 afollow_feet(const game::Spawn& s) {
    const glm::vec3 at = s.is_npc || s.on_vehicle != 0 ? s.position : s.update_position.value_or(s.position);
    return at - glm::vec3(0.0f, 0.0f, s.heights.avatar_height);
}
// An unsticking strafe is held back when the floor this far to either side is more than kStrafeDrop under the feet
// (looked for from kStrafeStepUp over them).
constexpr float kStrafeProbe = 4.0f;
constexpr float kStrafeStepUp = 4.0f;
constexpr float kStrafeDrop = 5.0f;
// How long the server has to answer a /find before the walk gives up.
constexpr double kServerPathSeconds = 3.0;
// A door is clicked again no sooner than this.
constexpr double kDoorRetrySeconds = 0.5; // between any two door clicks (each door: kDoorReclickSeconds)
constexpr double kDoorWaitSeconds = 8.0;
constexpr double kDoorReclickSeconds = 15.0; // a door this walk clicked is not clicked again sooner // how long a walk holds for a clicked door to open
constexpr float kDoorProbe = 6.0f; // how far on a stalled walk looks for a door's model in its way
constexpr float kDoorLookAhead = 30.0f;     // how far along the path a door is looked for, to click it early
constexpr double kDoorLookSeconds = 0.2;    // how often
constexpr double kDoorOpenedSeconds = 120.0; // a door a walk opened is not clicked shut for this long while open
constexpr int kDoorDetours = 2;              // ways round one door's leaf a walk tries before it treats it as a stall
// Shutting clicks on one door in kDoorOpenedSeconds, by any walk: the give-way click on a door at rest open that a
// walk opened lately (Navigator::shutting_click). Every other click opens the door (one at rest shut, or one that
// reads open while in the way: inverted doors, a gate's other halves) and is not counted: the server shuts a door
// again after its close timer, so every pass through it needs one. One keeps a door that blocks both ways (the Plane
// of Hate's side doors) to open, shut to give way, open again, and no more.
constexpr int kDoorShutClicksPerSpell = 1;
constexpr double kSecondsPerMinute = 60.0;
constexpr int kDoorOpenedMinutes = static_cast<int>(kDoorOpenedSeconds / kSecondsPerMinute); // for the log
constexpr float kDoorSwingClear = 14.0f;     // a walk keeps this far (times the door's scale) from a door swinging
constexpr double kDoorNoAnswerSeconds = 1.5; // a clicked door that has not moved by then is not waited out here

glm::vec3 door_position(const game::Door& d) { return {d.y, d.x, d.z}; }

// "1 click", "2 clicks".
std::string counted(int n, std::string_view one) { return std::format("{} {}{}", n, one, n == 1 ? "" : "s"); }

nav::Area classify(const assets::ZoneRegions* regions, const glm::vec3& p) {
    if (!regions) return nav::Area::Ground;
    assets::RegionInfo r = regions->lookup(p);
    if (r.is_zone_line()) return nav::Area::ZoneLine;
    if (r.is_lava() || r.type() == assets::RegionType::Slime) return nav::Area::Lava;
    if (r.is_water()) return nav::Area::Water;
    if (r.is_pvp()) return nav::Area::PvP;
    return nav::Area::Ground;
}

} // namespace

namespace {
// /follow's detour keeps the heading aimed at its next point: its forward is the original's own bands
// (app/client_app_player.cpp), which SteerOutput::over_point's hold would run on past the point.
nav::FollowerTuning follow_tuning() {
    nav::FollowerTuning t;
    t.hold_over_point = false;
    return t;
}
} // namespace

Navigator::Navigator(Env env) : env_(std::move(env)), follow_path_(follow_tuning()) {
    options_.assist_follow = env_.assist_follow;
    // Not done partway up or down a ladder: stopped there, the climber would hang on it (or fall off it).
    follower_.set_hold_arrival([this](const glm::vec3& feet) {
        nav::LadderLink l;
        const int leg = ladder_leg(feet, &l);
        // Under the top's floor going up; over the foot's going down (a swimmer at a foot in the water floats with
        // the feet under it).
        return leg > 0 ? feet.z < l.top.z - kLadderOff : leg < 0 && feet.z > l.foot.z + kLadderOff;
    });
}

Navigator::~Navigator() = default;

namespace {
// The zone's geometry as the mesh takes it: its collision, its water and its zone lines.
std::shared_ptr<const nav::InputGeometry> route_geometry(const game::CollisionMesh& collision,
                                                         const assets::ZoneRegions* regions) {
    // The regions' water: water surfaces join the mesh (swum on) and are marked Water.
    nav::InputGeometry::WaterTest water;
    if (regions) water = [regions](const glm::vec3& p) { return regions->lookup(p).is_water(); };
    // The zone lines' volumes, marked exactly (their BSP leaves' boxes, or EQG's boxes), a little higher than the
    // volume: the client also fires a zone line buried under the ground from above it (game/zone_lines.h).
    std::vector<nav::AreaBox> boxes;
    if (regions && collision.bounds()) {
        const glm::vec3 margin(200.0f);
        auto [lo, hi] = *collision.bounds();
        for (const auto& c : regions->leaf_cells(lo - margin, hi + margin, [regions](std::uint32_t r) {
                 return regions->info(r).is_zone_line();
             }))
            boxes.push_back({c.lo, c.hi + glm::vec3(0.0f, 0.0f, 10.0f), nav::Area::ZoneLine});
    }
    return nav::InputGeometry::from_collision(collision, nav::BuildParams{}, water, std::move(boxes));
}

std::unique_ptr<nav::ZoneNav> route_mesh(std::shared_ptr<const nav::InputGeometry> geometry,
                                         const assets::ZoneRegions* regions, std::filesystem::path cache_file,
                                         int threads, bool hold_builders) {
    nav::ZoneNav::Config cfg;
    cfg.threads = threads;
    cfg.cache_file = std::move(cache_file);
    cfg.hold_builders = hold_builders;
    return std::make_unique<nav::ZoneNav>(std::move(geometry), cfg,
                                          [regions](const glm::vec3& p) { return classify(regions, p); });
}
} // namespace

Navigator::Routes::Routes() = default;
Navigator::Routes::Routes(Routes&&) noexcept = default;
Navigator::Routes& Navigator::Routes::operator=(Routes&&) noexcept = default;
Navigator::Routes::~Routes() = default;

void Navigator::zone_loaded(const game::CollisionMesh& collision, const assets::ZoneRegions* regions,
                            std::filesystem::path cache_file) {
    zone_unloaded(); // the last zone's mesh goes before this one's is made
    take_routes(collision, regions, make_routes(collision, regions, route_options(std::move(cache_file))));
}

Navigator::Routes Navigator::make_routes(const game::CollisionMesh& collision, const assets::ZoneRegions* regions,
                                         RouteOptions options) {
    const core::profile::Zone timed("navmesh");
    Routes routes;
    std::error_code ec;
    if (options.prebuild || (!options.cache_file.empty() && std::filesystem::exists(options.cache_file, ec))) {
        routes.geometry = route_geometry(collision, regions);
        routes.mesh = route_mesh(routes.geometry, regions, options.cache_file, options.threads, true);
    }
    routes.cache_file = std::move(options.cache_file);
    return routes;
}

void Navigator::take_routes(const game::CollisionMesh& collision, const assets::ZoneRegions* regions, Routes routes) {
    zone_unloaded();
    // Door ids are the zone's: what walks did with the last zone's doors does not carry over.
    doors_opened_.clear();
    doors_clicks_.clear();
    doors_gave_way_.clear();
    swing_.reset();
    collision_ = &collision;
    regions_ = regions;
    cache_file_ = std::move(routes.cache_file);
    geo_ = std::move(routes.geometry);
    ladder_links_ = geo_ ? geo_->ladder_links() : std::vector<nav::LadderLink>{};
    zone_ = std::move(routes.mesh);
    if (zone_ && zone_->from_cache()) geo_.reset(); // keep only ladder_links_ once cached tiles are loaded
    if (zone_) zone_->start_builders();
}

void Navigator::ensure_zone() {
    if (zone_ || !collision_) return;
    geo_ = route_geometry(*collision_, regions_);
    ladder_links_ = geo_ ? geo_->ladder_links() : std::vector<nav::LadderLink>{};
    start_zone(true);
}

void Navigator::start_zone(bool use_cache) {
    zone_.reset();
    if (!geo_) return;
    if (!use_cache && !cache_file_.empty()) {
        std::error_code ec;
        std::filesystem::remove(cache_file_, ec);
    }
    zone_ = route_mesh(geo_, regions_, cache_file_, env_.threads, false);
    if (zone_ && zone_->from_cache()) geo_.reset(); // keep only ladder_links_ once cached tiles are loaded
}

void Navigator::zone_unloaded() {
    if (goal_.kind != GoalKind::None || stick_ || afollow_) stop("");
    end_follow();
    zone_.reset();
    geo_.reset();
    ladder_links_.clear();
    collision_ = nullptr;
    regions_ = nullptr;
}

void Navigator::rebuild() {
    if (goal_.kind != GoalKind::None) stop("");
    if (!geo_) {
        if (!collision_) return;
        geo_ = route_geometry(*collision_, regions_);
        ladder_links_ = geo_ ? geo_->ladder_links() : std::vector<nav::LadderLink>{};
        start_zone(false);
        return;
    }
    start_zone(false);
}

bool Navigator::goal_allowed() const {
    if (goal_.context && env_.interaction_context && env_.interaction_context() != goal_.context) return false;
    const auto revision = goal_revision_;
    const auto eligible = goal_.eligible; // callbacks can replace the goal (and its std::function)
    bool allowed = false;
    try { allowed = !eligible || eligible(); }
    catch (...) {}
    if (revision != goal_revision_) return true;
    if (!allowed) return false;
    if (goal_.kind == GoalKind::Spawn) {
        const auto id = goal_.spawn;
        const auto incarnation = goal_.incarnation;
        const auto* actor = env_.spawn ? env_.spawn(id) : nullptr;
        if (revision != goal_revision_) return true;
        return actor && actor->incarnation == incarnation;
    }
    return true;
}

std::optional<glm::vec3> Navigator::goal_point() const {
    const auto revision = goal_revision_;
    if (!goal_allowed() || revision != goal_revision_) return std::nullopt;
    switch (goal_.kind) {
    case GoalKind::Point: return goal_.point;
    case GoalKind::Spawn:
        if (const game::Spawn* s = env_.spawn ? env_.spawn(goal_.spawn) : nullptr)
            if (s->incarnation == goal_.incarnation)
                return s->position - glm::vec3(0.0f, 0.0f, s->heights.avatar_height);
        return std::nullopt;
    case GoalKind::Door:
        if (const game::Door* d = env_.door ? env_.door(goal_.door) : nullptr) return door_position(*d);
        return std::nullopt;
    case GoalKind::Item:
        if (const game::GroundObject* o = env_.ground_object ? env_.ground_object(goal_.item) : nullptr) return o->position;
        return std::nullopt;
    case GoalKind::None: break;
    }
    return std::nullopt;
}

bool Navigator::plan(const glm::vec3& from) {
    const auto revision = goal_revision_;
    auto to = goal_point();
    if (!to || revision != goal_revision_) return false;
    goal_.point = *to;
    std::vector<glm::vec3> points;
    if (goal_.straight) {
        points.push_back(from);
        points.insert(points.end(), goal_.via.begin(), goal_.via.end());
        points.push_back(*to);
    } else if (zone_ && zone_->mesh().tile_count() > 0) {
        nav::PathResult r = zone_->mesh().find_path(from, *to, options_);
        // While tiles are still coming, a partial path may only mean the rest is not built yet: wait for them.
        if (r.partial && !zone_->complete()) return false;
        points = std::move(r.points);
        partial_ = r.partial;
    }
    if (points.empty()) return false;
    if (partial_ && !partial_told_ && env_.chat && !goal_.quiet) {
        partial_told_ = true;
        env_.chat(std::format("[Nav] {} cannot be reached over the mesh; going as near as it allows.", goal_.label));
    }
    if (revision != goal_revision_) return false;
    if (follower_.state() == nav::FollowState::Moving || follower_.state() == nav::FollowState::NeedsPath)
        follower_.replace(std::move(points), !goal_.flat);
    else
        follower_.start(std::move(points), goal_.distance, !goal_.flat);
    // /afollow's trail is walked flat (a levitating spawn's points are in the air), but its points in the water keep
    // their height: the swim goes to the depth the spawn swam at, not over it.
    if (goal_.trail) follower_.set_height_rule([this](const glm::vec3& p) { return wet_point(p); });
    else follower_.set_height_rule(nullptr);
    // A spawn may float above the floor the path ends on (levitating, a flyer): the walk ends up to kSpawnArriveHeight
    // under or over it, where a point's walk keeps the corners' 8.
    if (goal_.kind == GoalKind::Spawn) follower_.set_arrive_height(kSpawnArriveHeight);
    retire_server_path(); // a local mesh result supersedes its still-pending server fallback
    return true;
}

std::string Navigator::begin(Goal g) {
    if (goal_.live) *goal_.live = false;
    retire_server_path();
    const auto revision = ++goal_revision_;
    g.live = std::make_shared<bool>(true);
    if (env_.interaction_context) g.context = env_.interaction_context();
    follower_.stop();
    goal_ = std::move(g);
    paused_ = false;
    server_asked_at_ = -1.0;
    waiting_mesh_ = false;
    partial_ = false;
    partial_told_ = false;
    door_waiting_.reset();
    door_failed_.clear();
    doors_shut_.clear();
    doors_clicked_.clear();
    doors_refused_.clear();
    early_door_.reset();
    early_checked_at_ = -10.0;
    door_detour_.reset();
    detour_tries_.clear();
    replan_at_ = now_ + kRepathSeconds;
    if (!goal_.straight) ensure_zone();
    if (!goal_.straight && !zone_) {
        goal_ = {};
        return "this zone has no navigation mesh";
    }
    const bool planned = plan(feet_);
    if (revision != goal_revision_) return "navigation changed while checking the destination";
    if (!planned) {
        const bool allowed = goal_allowed();
        if (revision != goal_revision_) return "navigation changed while checking the destination";
        if (!allowed) {
            finish("");
            return "this destination is no longer available to Find";
        }
        if (zone_->complete()) {
            std::string why = "no path to " + goal_.label;
            goal_ = {};
            return why;
        }
        // The tiles on the way are still being built: the walk starts when they are there.
        waiting_mesh_ = true;
        if (env_.chat)
            env_.chat(std::format("Building this zone's navigation mesh ({} of {} tiles); the walk starts when it can.",
                                  zone_->tiles_done(), zone_->tiles_total()));
        // Meanwhile a spawn's path can come from the server, when there is no mesh under the player.
        if (goal_.kind == GoalKind::Spawn && env_.request_server_path && !zone_->mesh().nearest(feet_)) {
            if (!server_owner_) server_owner_ = core::next_process_identity();
            const auto lease = env_.request_server_path(goal_.spawn,
                {server_owner_, goal_revision_, goal_.eligible ? game::ServerPathOrigin::Purpose::NpcFind : game::ServerPathOrigin::Purpose::ManualNavigation,
                 goal_.live, true});
            if (revision != goal_revision_) {
                if (lease && env_.cancel_server_path) env_.cancel_server_path(lease);
                return "navigation changed while requesting the server fallback";
            }
            server_lease_ = lease;
            if (server_lease_) server_asked_at_ = now_;
        }
    }
    if (env_.started) env_.started();
    log::debug("nav: walking to {}", goal_.label);
    return {};
}

std::string Navigator::go_to_point(const glm::vec3& world, float distance, std::string label, bool straight,
                                   bool flat) {
    stick_.reset();
    afollow_.reset();
    Goal g;
    g.kind = GoalKind::Point;
    g.point = world;
    g.distance = distance > 0.0f ? distance : 2.0f;
    g.straight = straight;
    g.flat = flat;
    g.moveto = straight;
    if (straight) moveto_arrived_ = false; // a new /moveto: not arrived yet (MQ2MoveUtils clears StoppedMoveto)
    g.label = std::move(label);
    return begin(std::move(g));
}

std::string Navigator::moveto_spawn(std::uint32_t id, float distance) {
    const game::Spawn* s = env_.spawn ? env_.spawn(id) : nullptr;
    if (!s) return "no such spawn";
    const std::uint64_t incarnation = s->incarnation;
    std::string err = go_to_point(s->display_valid ? s->display_position : s->position, distance, s->name, true, true);
    if (!err.empty()) return err;
    goal_.spawn = id;
    goal_.incarnation = incarnation;
    goal_.track_spawn = true;
    goal_.track_at = now_ + kMoveToTrackSeconds;
    return {};
}

std::string Navigator::walk_to_click(const glm::vec3& world, float distance) {
    stick_.reset();
    afollow_.reset();
    Goal g;
    g.kind = GoalKind::Point;
    g.point = world;
    g.distance = distance > 0.0f ? distance : 2.0f;
    g.quiet = true;
    g.label = "the spot clicked";
    std::string why = begin(g);
    if (why == "this zone has no navigation mesh") {
        g.straight = true;
        why = begin(std::move(g));
    }
    return why;
}

std::string Navigator::go_to_spawn(std::uint32_t id, float distance) {
    return go_to_spawn_guarded(id, distance, {});
}

std::string Navigator::go_to_spawn_guarded(std::uint32_t id, float distance, std::function<bool()> eligible) {
    // A rejected Find action must not cancel an unrelated walk or inspect the newly hidden destination.
    const auto revision = goal_revision_;
    try { if (eligible && !eligible()) return "this destination is no longer available to Find"; }
    catch (...) { return "this destination is no longer available to Find"; }
    if (revision != goal_revision_) return "navigation changed while checking the destination";
    stick_.reset();
    afollow_.reset();
    const game::Spawn* s = env_.spawn ? env_.spawn(id) : nullptr;
    if (!s) return "no such spawn";
    Goal g;
    g.kind = GoalKind::Spawn;
    g.spawn = id;
    g.incarnation = s->incarnation;
    g.distance = distance > 0.0f ? distance : 5.0f;
    g.label = s->name;
    g.eligible = std::move(eligible);
    return begin(std::move(g));
}

std::string Navigator::go_to_door(std::uint8_t id, bool click) {
    stick_.reset();
    afollow_.reset();
    const game::Door* d = env_.door ? env_.door(id) : nullptr;
    if (!d) return "no such door";
    Goal g;
    g.kind = GoalKind::Door;
    g.door = id;
    g.click = click;
    // Close enough to use it (UseSwitch's reach is the player's height + 20 + the actor's radius).
    g.distance = 8.0f;
    g.label = d->name;
    return begin(std::move(g));
}

std::string Navigator::go_to_item(std::uint32_t drop_id, bool click) {
    stick_.reset();
    afollow_.reset();
    const game::GroundObject* o = env_.ground_object ? env_.ground_object(drop_id) : nullptr;
    if (!o) return "no such ground item";
    Goal g;
    g.kind = GoalKind::Item;
    g.item = drop_id;
    g.click = click;
    // MQ's LMouseUp picks a ground item up under kGroundItemReach; stand well inside that.
    g.distance = 5.0f;
    g.label = o->name;
    return begin(std::move(g));
}

void Navigator::retire_server_path() {
    if (server_lease_ && env_.cancel_server_path) env_.cancel_server_path(server_lease_);
    server_lease_ = {};
    server_asked_at_ = -1.0;
}

void Navigator::finish(const std::string& message) {
    if (goal_.live) *goal_.live = false;
    retire_server_path();
    ++goal_revision_;
    last_finish_ = message;
    if (!message.empty() && env_.chat) env_.chat(message);
    log::debug("nav: {}", message.empty() ? std::string("stopped") : message);
    follower_.stop();
    goal_ = {};
    paused_ = false;
    server_asked_at_ = -1.0;
    waiting_mesh_ = false;
}

void Navigator::stop(std::string_view why) {
    stick_.reset();
    afollow_.reset();
    finish(std::string(why));
}

void Navigator::set_paused(bool paused) {
    paused_ = paused && (goal_.kind != GoalKind::None || stick_ || afollow_);
}

std::string Navigator::stick(std::uint32_t id, const nav::StickOptions& options) {
    const game::Spawn* s = env_.spawn ? env_.spawn(id) : nullptr;
    if (!s || s->is_corpse) return "no such spawn";
    Stick chosen{id, s->incarnation, env_.interaction_context ? env_.interaction_context() : 0, options, s->name};
    if (goal_.live) *goal_.live = false;
    retire_server_path();
    ++goal_revision_;
    follower_.stop();
    goal_ = {};
    paused_ = false;
    afollow_.reset();
    stick_ = std::move(chosen);
    const auto name = stick_->label;
    if (env_.started) env_.started();
    log::debug("nav: sticking to {} ({:.1f})", name, stick_distance());
    return {};
}

void Navigator::unstick(std::string_view why) {
    if (!stick_) return;
    if (goal_.live) *goal_.live = false;
    retire_server_path();
    ++goal_revision_;
    stick_.reset();
    afollow_.reset();
    follower_.stop();
    goal_ = {};
    paused_ = false;
    if (!why.empty() && env_.chat) env_.chat(std::string(why));
    log::debug("nav: stick off{}{}", why.empty() ? "" : ": ", why);
}

std::string Navigator::afollow(std::uint32_t id, const nav::AFollowOptions& options) {
    const game::Spawn* s = env_.spawn ? env_.spawn(id) : nullptr;
    if (!s || s->is_corpse) return "no such spawn";
    AFollow chosen;
    chosen.spawn = id;
    chosen.incarnation = s->incarnation;
    chosen.context = env_.interaction_context ? env_.interaction_context() : 0;
    chosen.options = options;
    chosen.options.distance = std::max(options.distance, 1.0f);
    chosen.label = s->name;
    const glm::vec3 at = afollow_feet(*s);
    chosen.trail.push_back({at, false});
    chosen.last_leader = at;
    chosen.dirty = true;
    if (goal_.live) *goal_.live = false;
    retire_server_path();
    ++goal_revision_;
    follower_.stop();
    goal_ = {};
    paused_ = false;
    stick_.reset();
    afollow_ = std::move(chosen);
    if (env_.started) env_.started();
    log::debug("nav: following {} ({:.1f}{})", afollow_->label, afollow_->options.distance,
               afollow_->options.doors ? "" : ", no doors");
    return {};
}

void Navigator::afollow_off(std::string_view why) {
    if (!afollow_) return;
    if (goal_.live) *goal_.live = false;
    retire_server_path();
    ++goal_revision_;
    afollow_.reset();
    follower_.stop();
    goal_ = {};
    paused_ = false;
    if (!why.empty() && env_.chat) env_.chat(std::string(why));
    log::debug("nav: afollow off{}{}", why.empty() ? "" : ": ", why);
}

bool Navigator::afollow_current() const {
    if (!afollow_) return false;
    if (afollow_->context && env_.interaction_context && env_.interaction_context() != afollow_->context) return false;
    const auto* actor = env_.spawn ? env_.spawn(afollow_->spawn) : nullptr;
    return actor && !actor->is_corpse && actor->incarnation == afollow_->incarnation;
}

float Navigator::afollow_left(const glm::vec3& feet) const {
    if (!afollow_) return 0.0f;
    float left = 0.0f;
    glm::vec2 at(feet);
    for (const TrailPoint& p : afollow_->trail) {
        if (p.after_warp) return left; // walked to the warp's point only
        left += glm::length(glm::vec2(p.at) - at);
        at = glm::vec2(p.at);
    }
    if (!afollow_->leader_gone && afollow_->last_leader) left += glm::length(glm::vec2(*afollow_->last_leader) - at);
    return left;
}

// /afollow (MQ2AdvPath's follow, Hailstone's own walk): the spawn leaves a trail, a point each kAFollowSpacing it
// moves, and the player walks the trail rather than straight at it, so it goes where the spawn went (round corners,
// up ramps, through doors, into a zone line). It holds still once the trail left, and the gap to the spawn, is within
// the distance, and walks on as the spawn moves away. The spawn gone (dead, zoned, out of range): the trail is
// walked to its end, then the follow ends. The spawn warped (a jump past kAFollowWarp): the trail is walked to where
// it warped, and the player waits there until it warps too, or the spawn comes within kAFollowWarp. Hailstone's
// choices: what MQ2AdvPath does in each case is only a guide.
nav::SteerOutput Navigator::afollow_frame(const Frame& f) {
    afollow_mode_ = "walk";
    if (f.player_input) {
        afollow_mode_ = "keys";
        afollow_off("You are no longer following anything.");
        return {};
    }
    AFollow& a = *afollow_;
    // The player's own warp: the trail before the spawn's warp is behind it now.
    if (a.last_feet && glm::length(glm::vec2(f.feet - *a.last_feet)) > kAFollowWarp) {
        while (!a.trail.empty() && !a.trail.front().after_warp) a.trail.pop_front();
        for (TrailPoint& p : a.trail) p.after_warp = false;
        a.waiting_warp = false;
        a.dirty = true;
        follower_.stop();
        goal_ = {};
    }
    a.last_feet = f.feet;
    // The spawn's trail.
    if (!a.leader_gone) {
        if (afollow_current()) {
            const game::Spawn* s = env_.spawn(a.spawn);
            const glm::vec3 at = afollow_feet(*s);
            const float moved = a.last_leader ? glm::distance(at, *a.last_leader) : kAFollowSpacing;
            if (moved >= kAFollowSpacing) {
                const bool warp = moved > kAFollowWarp || (!a.trail.empty() && a.trail.back().after_warp);
                a.trail.push_back({at, warp});
                a.last_leader = at;
                a.dirty = true;
            }
        } else {
            a.leader_gone = true;
            a.dirty = true;
        }
    }
    if (paused_) {
        afollow_mode_ = "paused";
        return {};
    }
    if (!f.can_move && !f.sitting) {
        afollow_mode_ = "cannot move";
        return {};
    }
    // A point near the feet further along (the spawn came back past the player) cuts off the loop before it; never
    // across a warp.
    {
        std::optional<std::size_t> near;
        const std::size_t look = std::min<std::size_t>(a.trail.size(), 40);
        for (std::size_t i = 1; i < look && a.trail[i].after_warp == a.trail.front().after_warp; ++i)
            if (glm::length(glm::vec2(a.trail[i].at - f.feet)) <= 3.0f) near = i;
        if (near) {
            if (trace_)
                log::info("afollow trace: trail cut by {} (a later point within 3 across of the feet, {:.1f} under it)",
                          *near, f.feet.z - a.trail[*near].at.z);
            a.trail.erase(a.trail.begin(), a.trail.begin() + static_cast<std::ptrdiff_t>(*near));
            a.dirty = true;
        }
    }
    // The trail before the spawn's warp walked (its last point within reach): wait where it warped, unless where it
    // went is near.
    a.waiting_warp = false;
    const bool warp_ahead =
        std::any_of(a.trail.begin(), a.trail.end(), [](const TrailPoint& p) { return p.after_warp; });
    if (warp_ahead && !a.trail.front().after_warp && afollow_left(f.feet) <= 2.0f) {
        while (!a.trail.front().after_warp) a.trail.pop_front();
        a.dirty = true;
    }
    if (!a.trail.empty() && a.trail.front().after_warp) {
        // The spawn itself back within kAFollowWarp (it came back, or went less far than its trail says): the trail
        // since the warp is joined where it passes nearest the feet.
        bool leader_near = false;
        if (!a.leader_gone && afollow_current())
            leader_near = glm::length(glm::vec2(afollow_feet(*env_.spawn(a.spawn)) - f.feet)) <= kAFollowWarp;
        if (leader_near) {
            std::size_t nearest = 0;
            float best = std::numeric_limits<float>::max();
            for (std::size_t i = 0; i < a.trail.size(); ++i) {
                const float d = glm::length(glm::vec2(a.trail[i].at - f.feet));
                if (d < best) {
                    best = d;
                    nearest = i;
                }
            }
            a.trail.erase(a.trail.begin(), a.trail.begin() + static_cast<std::ptrdiff_t>(nearest));
        }
        if (leader_near || glm::length(glm::vec2(a.trail.front().at - f.feet)) <= kAFollowWarp) {
            for (TrailPoint& p : a.trail) p.after_warp = false;
            a.dirty = true;
        } else {
            afollow_mode_ = "wait warp";
            a.waiting_warp = true;
            if (goal_.kind != GoalKind::None) {
                follower_.stop();
                goal_ = {};
            }
            return {};
        }
    }
    // Near enough: hold. The spawn gone and its trail walked: done. A warp ahead is walked to, not held short of.
    const float left = afollow_left(f.feet);
    const float want = a.leader_gone || warp_ahead ? 1.0f : a.options.distance;
    // Sitting: stood up only to go after it; near enough, left sitting (a player meditating at the leader's side).
    if (!f.can_move) {
        afollow_mode_ = "sitting";
        return a.trail.empty() || left <= want ? nav::SteerOutput{} : stand_up(f);
    }
    if (a.trail.empty() || left <= want) {
        if (a.leader_gone) {
            afollow_mode_ = "gone";
            afollow_off(std::format("[AFollow] {} is gone.", a.label));
            return {};
        }
        if (goal_.kind != GoalKind::None) {
            follower_.stop();
            goal_ = {};
        }
        nav::SteerOutput held = afollow_depth(f);
        afollow_mode_ = held.vertical_only ? "hold depth" : held.move_down ? "hold sink" : "hold";
        return held;
    }
    // The walk: the trail up to a warp, finished where the distance to the spawn is reached (its gap from the trail's
    // last point taken off).
    std::vector<glm::vec3> pts;
    for (const TrailPoint& p : a.trail) {
        if (p.after_warp) break;
        pts.push_back(p.at);
    }
    const bool to_warp = pts.size() < a.trail.size();
    float arrive = 1.0f;
    if (!a.leader_gone && !to_warp && a.last_leader)
        arrive = std::max(1.0f, a.options.distance - glm::length(glm::vec2(*a.last_leader - pts.back())));
    if (goal_.kind == GoalKind::None) {
        Goal g;
        g.kind = GoalKind::Point;
        g.straight = true;
        g.flat = true; // the spawn's heights: a levitating one's trail is in the air
        g.trail = true;
        g.no_doors = !a.options.doors;
        g.label = a.label;
        g.distance = arrive;
        g.point = pts.back();
        g.via.assign(pts.begin(), pts.end() - 1);
        afollow_mode_ = "walk start";
        const std::string err = begin(std::move(g));
        if (!afollow_) return {};
        if (!err.empty()) {
            afollow_off(std::format("[AFollow] {}: {}.", afollow_->label, err));
            return {};
        }
    } else if (a.dirty) {
        // The trail grew or was cut: the walk's points after its next corner follow the trail as it is now (a grown
        // trail extends the walk without restarting it, so its stall clock still sees a player that is stuck).
        const auto& fp = follower_.points();
        const glm::vec3* next = follower_.next() < fp.size() ? &fp[follower_.next()] : nullptr;
        auto in_trail = next ? std::find(pts.begin(), pts.end(), *next) : pts.end();
        const bool grows = in_trail != pts.end() && follower_.state() == nav::FollowState::Moving &&
                           static_cast<std::size_t>(pts.end() - in_trail) >= fp.size() - follower_.next();
        if (grows) {
            afollow_mode_ = "walk grow";
            const auto have = static_cast<std::ptrdiff_t>(fp.size() - follower_.next());
            follower_.extend(std::vector<glm::vec3>(in_trail + have, pts.end()));
        } else {
            afollow_mode_ = "walk replan";
            goal_.point = pts.back();
            goal_.via.assign(pts.begin(), pts.end() - 1);
            plan(f.feet);
        }
        goal_.point = pts.back();
        goal_.via.assign(pts.begin(), pts.end() - 1);
    }
    goal_.distance = arrive;
    follower_.set_arrive(arrive);
    a.dirty = false;
    last_finish_.clear();
    nav::SteerOutput out = walk_frame(f);
    if (!afollow_) return out;
    // Levitating: the spawn's trail is the height it sank to (its move-down key), so the walk sinks to it too, by
    // the same key, rather than floating on over it and catching on what the spawn passed under. A levitating body
    // cannot rise (the physics' push up is nothing), so only lower is acted on.
    if (out.active && f.levitating && !f.swimming && goal_.kind != GoalKind::None &&
        follower_.next() < follower_.points().size())
        out.move_down = follower_.ahead(f.feet, kAFollowSinkAhead).z < f.feet.z - kAFollowSink;
    // Trail points the walk has passed (those before its next corner) are off the trail.
    if (goal_.kind != GoalKind::None) {
        const auto& fp = follower_.points();
        if (follower_.next() < fp.size()) {
            auto it = std::find_if(afollow_->trail.begin(), afollow_->trail.end(),
                                   [&](const TrailPoint& p) { return p.at == fp[follower_.next()]; });
            if (it != afollow_->trail.end() && it != afollow_->trail.begin())
                afollow_->trail.erase(afollow_->trail.begin(), it);
        }
    } else if (!last_finish_.empty()) {
        afollow_.reset(); // no way on, stuck: said already
    }
    return out;
}

// Hailstone's choices. Swimming, as /follow's held swim (game::follow_swim_step): near enough across, the swim still
// goes to the spawn's depth, straight up or down where it is, so a follower holding at the surface does not leave a
// spawn that dived (or one that came up) at another depth. Out of breath, swim_pitch heads up whatever the spawn's
// depth. Levitating: the move-down key while the spawn is lower (it cannot rise to one that is higher).
nav::SteerOutput Navigator::afollow_depth(const Frame& f) const {
    nav::SteerOutput out;
    if (!afollow_current()) return out;
    const game::Spawn* s = env_.spawn(afollow_->spawn);
    const glm::vec3 leader = afollow_feet(*s);
    if (f.levitating && !f.swimming) {
        out.move_down = leader.z < f.feet.z - kAFollowSink;
        return out;
    }
    if (!f.swimming) return out;
    if (!wet_point(leader) || std::abs(leader.z - f.feet.z) <= kAFollowDepth) return out;
    // Aimed straight over or under the feet: swim_pitch's steep pitch for a column, and its surface and air rules.
    const auto pitch = swim_pitch(f, glm::vec3(f.feet.x, f.feet.y, leader.z), std::nullopt);
    if (!pitch || *pitch == 0.0f) return out;
    out.active = true;
    out.yaw = std::atan2(leader.y - f.feet.y, leader.x - f.feet.x);
    out.pitch = pitch;
    out.vertical_only = true;
    return out;
}

void Navigator::set_afollow_trace(bool on) {
    trace_ = on;
    trace_mode_ = {};
    trace_at_ = -1e9;
    log::info("afollow trace: {}", on ? "on" : "off");
}

// One line: when (the local wall clock, so the logs of several clients line up; and the frame's own clock), what the
// navigation did, the player's own place and motion, and while following, the spawn, the trail, the walk's next
// corner and the steering. Heights are feet; yaw and pitch in degrees; "across" is flat distance.
void Navigator::trace_frame(const Frame& f, const nav::SteerOutput& out) {
    const std::string_view mode = afollow_ ? afollow_mode_
                                  : stick_ ? std::string_view("stick")
                                  : goal_.kind != GoalKind::None ? std::string_view("nav")
                                                                 : std::string_view("idle");
    const bool walking = goal_.kind != GoalKind::None && follower_.next() < follower_.points().size();
    const std::size_t next = walking ? follower_.next() : 0;
    const bool changed = mode != trace_mode_ || next != trace_next_ || out.jump || out.strafe != trace_strafe_;
    if (!changed && f.now - trace_at_ < kTraceSeconds) return;
    trace_mode_ = mode;
    trace_next_ = next;
    trace_strafe_ = out.strafe;
    trace_at_ = f.now;
    // Local time, as E3's own chat stamps it.
    const auto wall = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(wall);
    char clock[16] = "?";
    if (const std::tm* tm = std::localtime(&tt)) std::strftime(clock, sizeof clock, "%H:%M:%S", tm);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(wall.time_since_epoch()).count() % 1000;
    std::string line = std::format(
        "afollow trace: {}.{:03} t={:.3f} {} feet=({:.1f}, {:.1f}, {:.1f}) v=({:.2f}, {:.2f}, {:.2f}) swim={:d} "
        "head_under={:d} air={:.0f} lev={:d}",
        clock, ms, f.now, mode, f.feet.x, f.feet.y, f.feet.z, f.velocity.x, f.velocity.y, f.velocity.z, f.swimming,
        f.head_under, f.air * 100.0f, f.levitating);
    if (afollow_) {
        const AFollow& a = *afollow_;
        if (const game::Spawn* s = afollow_current() ? env_.spawn(a.spawn) : nullptr) {
            const glm::vec3 at = afollow_feet(*s);
            const glm::vec3 drawn = s->position - glm::vec3(0.0f, 0.0f, s->heights.avatar_height);
            line += std::format(" | leader=({:.1f}, {:.1f}, {:.1f}) drawn=({:.1f}, {:.1f}, {:.1f}) fly={} across={:.1f} "
                                "dz={:.1f} wet={:d}",
                                at.x, at.y, at.z, drawn.x, drawn.y, drawn.z, s->fly_mode,
                                glm::length(glm::vec2(at - f.feet)), at.z - f.feet.z, wet_point(at));
        } else {
            line += " | leader gone";
        }
        line += std::format(" | left={:.1f} want={:.1f} trail={}", afollow_left(f.feet), a.options.distance,
                            a.trail.size());
        if (!a.trail.empty())
            line += std::format(" first=({:.1f}, {:.1f}, {:.1f})", a.trail.front().at.x, a.trail.front().at.y,
                                a.trail.front().at.z);
    }
    if (walking) {
        static constexpr std::string_view kStates[] = {"idle", "moving", "arrived", "needs path", "failed"};
        static_assert(std::size(kStates) == static_cast<std::size_t>(nav::FollowState::Failed) + 1,
                      "a name for each FollowState");
        const glm::vec3& c = follower_.points()[next];
        const glm::vec3 along = follower_.ahead(f.feet, kSwimAhead);
        line += std::format(" | next={}/{} corner=({:.1f}, {:.1f}, {:.1f}) across={:.1f} dz={:.1f} wet={:d} "
                            "along_dz={:.1f} arrive={:.1f} {}{}",
                            next, follower_.points().size(), c.x, c.y, c.z, glm::length(glm::vec2(c - f.feet)),
                            c.z - f.feet.z, wet_point(c), along.z - f.feet.z, follower_.arrive_distance(),
                            kStates[static_cast<std::size_t>(follower_.state())], follower_.stuck() ? " stuck" : "");
    }
    line += std::format(" | steer active={:d} yaw={:.0f} pitch={} fwd={:d} vonly={:d} down={:d} jump={:d} strafe={} "
                        "over={:d}",
                        out.active, glm::degrees(out.yaw),
                        out.pitch ? std::format("{:.0f}", glm::degrees(*out.pitch)) : "-",
                        out.forward, out.vertical_only, out.move_down, out.jump, out.strafe, out.over_point);
    log::info("{}", line);
}

float Navigator::stick_distance() const {
    if (!stick_) return 0.0f;
    if (stick_->options.distance > 0.0f) return stick_->options.distance;
    const auto melee = env_.melee_range ? env_.melee_range(stick_->spawn) : std::nullopt;
    return melee ? std::max(*melee * kStickMeleeShare, 1.0f) : 10.0f;
}

bool Navigator::stick_current() const {
    if (!stick_ || (stick_->context && env_.interaction_context && env_.interaction_context() != stick_->context)) return false;
    const auto* actor = env_.spawn ? env_.spawn(stick_->spawn) : nullptr;
    return actor && !actor->is_corpse && actor->incarnation == stick_->incarnation;
}

nav::SteerOutput Navigator::stick_frame(const Frame& f) {
    if (f.player_input) {
        unstick("You are no longer sticking to anything.");
        return {};
    }
    if (!stick_current()) {
        unstick(std::format("[Stick] {} is gone.", stick_->label));
        return {};
    }
    if (paused_) return {};
    if (!f.can_move && !f.sitting) return {};
    const auto revision = goal_revision_;
    const game::Spawn* s = env_.spawn ? env_.spawn(stick_->spawn) : nullptr;
    if (!s) return {};
    const glm::vec3 at = s->position - glm::vec3(0.0f, 0.0f, s->heights.avatar_height);
    const float yaw = game::heading_to_yaw(s->heading);
    const float want = stick_distance();
    if (revision != goal_revision_ || !stick_) return {};
    if (!stick_current()) {
        unstick(std::format("[Stick] {} is gone.", stick_->label));
        return {};
    }
    glm::vec2 to_me = glm::vec2(f.feet - at);
    const float away = glm::length(to_me);
    // Behind: the player's bearing from the spawn within 45 degrees of its back.
    const glm::vec2 facing(std::cos(yaw), std::sin(yaw));
    const bool in_arc = !stick_->options.behind || (away > 0.01f && glm::dot(to_me / away, -facing) >= std::cos(glm::radians(45.0f)));
    glm::vec3 spot = at;
    float reach = want * 0.8f; // walked to a little inside, so it does not stop and start at the edge
    if (stick_->options.behind) {
        spot = at - glm::vec3(facing * (want * 0.6f), 0.0f);
        reach = want * 0.3f;
    }
    // Sitting: stood up only when it has to move to keep the distance; in range, left sitting and not turned (a player
    // meditating beside the one it sticks to).
    if (!f.can_move) return away <= want && in_arc ? nav::SteerOutput{} : stand_up(f);
    nav::SteerOutput out;
    if (away <= want && in_arc) {
        // Near enough: hold, facing it.
        if (goal_.kind != GoalKind::None) {
            follower_.stop();
            goal_ = {};
        }
        out.active = true;
        out.yaw = away > 0.01f ? std::atan2(-to_me.y, -to_me.x) : yaw + glm::pi<float>();
        return out;
    }
    // Close and in plain sight: straight at the spot. Plain sight at the body's middle can still have a wall's
    // corner in the body's way, so the straight line must also stay on the mesh (which keeps its margin from walls)
    // until it is within reach of the spot: a mob against a wall stands off the mesh's margin itself. Off the mesh
    // (no answer), sight alone. Doors are not in the zone's geometry, so sight runs through a shut one: a door in
    // the line's way (blocking_door, at the body's middle) sends the stick over the mesh, whose walk clicks it, until
    // the line is clear again (the door open, with the doors not shut passed, or swung out of the way).
    const glm::vec2 to_spot = glm::vec2(spot - f.feet);
    const glm::vec3 eye(0.0f, 0.0f, f.height * 0.5f);
    auto mesh_clear = [&] {
        if (!zone_ || !zone_->mesh().initialised()) return true;
        std::optional<float> part = zone_->mesh().walkable_part(f.feet, spot, options_);
        if (!part) return true;
        return (1.0f - *part) * glm::length(to_spot) <= want;
    };
    auto door_clear = [&] { return !doors_on() || !blocking_door(f.feet + eye, spot + eye); };
    if (glm::length(to_spot) <= kStickStraight && env_.line_of_sight && env_.line_of_sight(f.feet + eye, spot + eye) &&
        door_clear() && mesh_clear()) {
        if (goal_.kind != GoalKind::None) {
            follower_.stop();
            goal_ = {};
        }
        out.active = true;
        out.yaw = std::atan2(to_spot.y, to_spot.x);
        out.forward = glm::length(to_spot) > reach;
        if (!out.forward) out.yaw = std::atan2(-to_me.y, -to_me.x);
        return out;
    }
    // Further, or round a corner: over the mesh (straight without one, as MQ2MoveUtils walks), the path found
    // again as the spot moves.
    if (goal_.kind == GoalKind::None) {
        Goal g;
        g.kind = GoalKind::Point;
        g.point = spot;
        g.distance = reach;
        g.label = stick_->label;
        std::string err = begin(g);
        if (!err.empty() && !zone_) {
            g.straight = true;
            err = begin(std::move(g));
        }
        if (!err.empty()) {
            unstick(std::format("[Stick] {}: {}.", stick_->label, err));
            return {};
        }
    } else if (f.now >= replan_at_ && glm::distance(goal_.point, spot) > kRepathMoved) {
        replan_at_ = f.now + kRepathSeconds;
        goal_.point = spot;
        plan(f.feet);
    }
    last_finish_.clear();
    out = walk_frame(f);
    if (goal_.kind == GoalKind::None && !last_finish_.empty()) stick_.reset(); // no path, stuck: said already
    return out;
}

nav::NavStatus Navigator::status() const {
    nav::NavStatus s;
    if (zone_) {
        s.tiles_done = zone_->tiles_done();
        s.tiles_total = zone_->tiles_total();
        s.mesh_loaded = zone_->mesh().tile_count() > 0;
        s.mesh_complete = zone_->complete();
    }
    s.active = goal_.kind != GoalKind::None && !stick_ && !afollow_;
    if (stick_) {
        s.stick_spawn = stick_->spawn;
        s.stick_distance = stick_distance();
    }
    s.paused = paused_;
    s.moveto = s.active && goal_.moveto;
    s.moveto_arrived = moveto_arrived_;
    s.stuck = (s.moveto || stick_.has_value()) && follower_.stuck();
    if (afollow_) {
        s.afollow_spawn = afollow_->spawn;
        s.afollow_distance = afollow_->options.distance;
        s.afollow_waypoints = afollow_->trail.size();
        s.afollow_length = afollow_left(feet_);
        s.afollow_waiting_warp = afollow_->waiting_warp;
    }
    s.goal = goal_.label;
    s.remaining = follower_.remaining(feet_);
    return s;
}

std::optional<float> Navigator::path_length(const glm::vec3& world) const {
    if (!zone_) return std::nullopt;
    nav::PathResult r = zone_->mesh().find_path(feet_, world, options_);
    if (!r.found() || r.partial) return std::nullopt;
    float len = 0.0f;
    for (std::size_t i = 1; i < r.points.size(); ++i) len += glm::distance(r.points[i - 1], r.points[i]);
    return len;
}

std::optional<std::vector<glm::vec3>> Navigator::plan_between(const glm::vec3& from, const glm::vec3& to) {
    ensure_zone();
    if (!zone_) return std::nullopt;
    nav::PathResult r = zone_->mesh().find_path(from, to, options_);
    if (!r.found()) {
        if (!zone_->complete()) return std::nullopt; // the tiles on the way may not be built yet
        return std::vector<glm::vec3>{};
    }
    return std::move(r.points);
}

std::optional<std::uint8_t> Navigator::door_in_way(const Frame& f) const {
    // A body-sized sphere a few units on towards the next corner (along it in 3D, so a swimmer's way up or down
    // counts, then level), as the movement sweep meets the doors.
    if (!env_.door_in_way || follower_.next() >= follower_.points().size()) return std::nullopt;
    glm::vec3 to = follower_.points()[follower_.next()] - f.feet;
    glm::vec2 flat(to);
    glm::vec3 mid = f.feet + glm::vec3(0.0f, 0.0f, f.height * 0.5f);
    for (glm::vec3 way : {to, glm::vec3(flat, 0.0f)}) {
        if (glm::length(way) < 0.01f) continue;
        if (auto id = blocking_door(mid, mid + glm::normalize(way) * kDoorProbe)) return id;
    }
    return std::nullopt;
}

std::optional<std::uint8_t> Navigator::blocking_door(const glm::vec3& from, const glm::vec3& to) const {
    if (!env_.door_in_way) return std::nullopt;
    auto id = env_.door_in_way(from, to);
    if (!id || !options_.pass_open_doors || !env_.door) return id;
    const game::Door* d = env_.door(*id);
    if (d && d->state != game::kSwitchClosed) return std::nullopt;
    return id;
}

void Navigator::note_opened(std::uint8_t id, double now) {
    std::erase_if(doors_opened_, [&](const auto& e) { return e.first == id || now - e.second > kDoorOpenedSeconds; });
    doors_opened_.emplace_back(id, now);
}

int Navigator::recent_clicks(std::uint8_t id, double now) const {
    int n = 0;
    for (const auto& [door, at] : doors_clicks_)
        if (door == id && now - at < kDoorOpenedSeconds) ++n;
    return n;
}

bool Navigator::gave_way(const game::Door& d, double now) const {
    if (d.state != game::kSwitchClosed) return false;
    for (const auto& [door, at] : doors_gave_way_)
        if (door == d.id && now - at < kDoorOpenedSeconds) return true;
    return false;
}

bool Navigator::may_click(const game::Door& d, double now) const {
    return !shutting_click(d, now) || recent_clicks(d.id, now) < kDoorShutClicksPerSpell;
}

bool Navigator::shutting_click(const game::Door& d, double now) const {
    return d.state == game::kSwitchOpen && opened_lately(d.id, now);
}

void Navigator::note_refused(const game::Door& d, double now) {
    if (std::find(doors_refused_.begin(), doors_refused_.end(), d.id) != doors_refused_.end()) return;
    doors_refused_.push_back(d.id);
    log::info("nav: door {} ({}) not clicked: {} in {}", d.id, d.name, counted(recent_clicks(d.id, now), "click"),
              counted(kDoorOpenedMinutes, "minute"));
}

int Navigator::detour_tries(std::uint8_t id) const {
    for (const auto& [door, n] : detour_tries_)
        if (door == id) return n;
    return 0;
}

bool Navigator::opened_lately(std::uint8_t id, double now) const {
    for (const auto& [door, at] : doors_opened_)
        if (door == id && now - at < kDoorOpenedSeconds) return true;
    return false;
}

std::optional<Navigator::DoorWay> Navigator::pass_open_door(const Frame& f) const {
    if (!env_.door_in_way || !env_.door || follower_.next() >= follower_.points().size()) return std::nullopt;
    auto id = door_in_way(f);
    if (!id) return std::nullopt;
    const game::Door* d = env_.door(*id);
    if (!d || d->state != game::kSwitchOpen) return std::nullopt;
    glm::vec2 to = glm::vec2(follower_.points()[follower_.next()] - f.feet);
    if (glm::length(to) < 0.01f) return std::nullopt;
    const glm::vec2 dir = glm::normalize(to);
    const glm::vec2 right(dir.y, -dir.x);
    const glm::vec3 lift(0.0f, 0.0f, f.height * 0.5f);
    const glm::vec3 mid = f.feet + lift;
    // How far on the leaf is (the same sweep, a little at a time).
    float at = 0.0f;
    while (at < kDoorProbe && !env_.door_in_way(mid + glm::vec3(dir * at, 0.0f), mid + glm::vec3(dir * (at + 0.5f), 0.0f)))
        at += 0.5f;
    // Out to a door's width either way, the nearer first: a point beside the walk from which the way on is clear,
    // and one a little past the leaf. Neither behind a wall (the zone's, line of sight) nor the leaf.
    auto clear = [&](const glm::vec3& a, const glm::vec3& b) {
        return !env_.door_in_way(a, b) && (!env_.line_of_sight || env_.line_of_sight(a, b));
    };
    for (float off : {1.5f, 3.0f, 4.5f, 6.0f, 7.5f, 9.0f})
        for (int sign : {1, -1}) {
            glm::vec3 beside = mid + glm::vec3(right * (off * static_cast<float>(sign)), 0.0f);
            glm::vec3 past = beside + glm::vec3(dir * (at + 4.0f), 0.0f);
            if (clear(mid, beside) && clear(beside, past)) return DoorWay{d->id, beside - lift, past - lift};
        }
    return std::nullopt;
}

void Navigator::note_swing(std::uint8_t id, std::uint8_t state_before, double now) {
    swing_ = Swing{id, now, state_before};
}

std::optional<nav::SteerOutput> Navigator::clear_of_swing(const Frame& f) {
    if (!swing_) return std::nullopt;
    if (options_.pass_open_doors) { // a swinging leaf does not block: nothing to keep out of
        swing_.reset();
        return std::nullopt;
    }
    const game::Door* d = env_.door ? env_.door(swing_->id) : nullptr;
    const double since = f.now - swing_->at;
    const bool moved = d && d->state != swing_->from_state;
    const bool resting = d && (d->state == game::kSwitchOpen || d->state == game::kSwitchClosed);
    if (!d || since >= kDoorWaitSeconds || (moved && resting) || (!moved && since >= kDoorNoAnswerSeconds)) {
        swing_.reset();
        follower_.forgive(f.now); // the stall clock starts again from here
        return std::nullopt;
    }
    glm::vec2 away = glm::vec2(f.feet - door_position(*d));
    float dist = glm::length(away);
    const float clear = kDoorSwingClear * std::max(d->scale(), 0.1f);
    if (dist >= clear + 2.0f) return std::nullopt;     // well outside the swing: on
    if (dist >= clear) return nav::SteerOutput{};     // at its edge: hold
    // Inside it: back away from the door (from the way the walk came, when on top of its origin).
    nav::SteerOutput out;
    out.active = true;
    out.forward = true;
    if (dist > 0.5f) {
        out.yaw = std::atan2(away.y, away.x);
    } else if (follower_.next() < follower_.points().size()) {
        glm::vec2 to = glm::vec2(follower_.points()[follower_.next()] - f.feet);
        out.yaw = std::atan2(-to.y, -to.x);
    } else {
        return nav::SteerOutput{};
    }
    return out;
}

void Navigator::log_stuck(const Frame& f) const {
    const auto& pts = follower_.points();
    if (follower_.next() < pts.size()) {
        const glm::vec3& n = pts[follower_.next()];
        log::info("nav: stuck at ({:.1f}, {:.1f}, {:.1f}); next corner ({:.1f}, {:.1f}, {:.1f}), {:.1f} away", f.feet.x,
                  f.feet.y, f.feet.z, n.x, n.y, n.z, glm::length(glm::vec2(n - f.feet)));
    } else {
        log::info("nav: stuck at ({:.1f}, {:.1f}, {:.1f}); no corner left", f.feet.x, f.feet.y, f.feet.z);
    }
    if (!env_.doors) return;
    const glm::vec3 lift(0.0f, 0.0f, f.height * 0.5f);
    for (const game::Door* d : env_.doors()) {
        if (!d) continue;
        float away = glm::length(glm::vec2(door_position(*d) - f.feet));
        if (away > 50.0f) continue; // an origin can be well off its doorway (a hinge, a wide secret wall)
        // A body-sized sphere barely moved at the feet: a door model that overlaps the body.
        bool on_body = env_.door_in_way && env_.door_in_way(f.feet + lift, f.feet + lift + glm::vec3(0.0f, 0.0f, 0.05f)) == d->id;
        log::info("nav:   door {} ({}) {:.1f} away at ({:.1f}, {:.1f}, {:.1f}), heading {:.1f} (closed {:.1f}), swing "
                  "{:.1f}, state {}, type {}, scale {}{}{}{}",
                  d->id, d->name, away, d->y, d->x, d->z, d->heading, d->default_heading, d->door_angle, d->state,
                  d->type, d->scale_factor, on_body ? ", its model on the body" : "",
                  opened_lately(d->id, f.now) ? ", opened by a walk" : "",
                  recent_clicks(d->id, f.now) > 0
                      ? std::format(", {} recent shutting clicks", recent_clicks(d->id, f.now))
                      : "");
    }
    if (auto id = door_in_way(f)) log::info("nav:   the way on runs into door {}", *id);
}

bool Navigator::open_door_ahead(const Frame& f) {
    if (!doors_on() || !env_.doors || !env_.use_door || f.now - door_clicked_at_ < kDoorRetrySeconds) return false;
    if (follower_.next() >= follower_.points().size()) return false;
    glm::vec3 to = follower_.points()[follower_.next()] - f.feet;
    glm::vec2 dir = glm::length(glm::vec2(to)) > 0.01f ? glm::normalize(glm::vec2(to)) : glm::vec2(0.0f);
    auto shut = [this](std::uint8_t id) { return std::find(doors_shut_.begin(), doors_shut_.end(), id) != doors_shut_.end(); };
    const game::Door* best = nullptr;
    // The door the walk runs into, found by its model (door_in_way). A door's origin can be well off the doorway (a
    // hinge, a wide secret wall: Kedge Keep's), so this comes first.
    // Its model is in the way, so it is clicked whichever way it rests: some doors stand in the way while their
    // state reads open (inverted ones, a gate's other halves, Kedge Keep's KEDGRATE2 and KEDBOX). Not while it moves,
    // and not again soon after this walk clicked it (a second click would swing it back).
    auto clicked_lately = [&](std::uint8_t id) {
        for (const auto& [door, at] : doors_clicked_)
            if (door == id && f.now - at < kDoorReclickSeconds) return true;
        return false;
    };
    if (auto id = door_in_way(f); id && env_.door) {
        const game::Door* d = env_.door(*id);
        bool resting = d && (d->state == game::kSwitchClosed || d->state == game::kSwitchOpen);
        bool early = d && early_door_ && early_door_->id == d->id && f.now - early_door_->at < kDoorReclickSeconds;
        if (early && !resting) {
            // Clicked ahead of the walk and still swinging: hold for it as for a door clicked here.
            door_waiting_ = d->id;
            door_moved_ = true;
            door_start_state_ = game::kSwitchClosed;
            door_start_stamp_ = d->timestamp;
            door_answered_ = false;
            door_shutting_ = false;
            door_wait_until_ = f.now + kDoorWaitSeconds;
            return true;
        }
        // Clicked ahead and shut now (it never moved, or it has closed again since): clicked again here. One a walk
        // opened that is still in the way: not clicked shut while there may be a way round (a click would swing it
        // into the walk's face), but once the ways round have failed it is in the way open (a door that swings
        // across the passage being walked, not the one walked through), so it is shut; never more than
        // kDoorShutClicksPerSpell such clicks in kDoorOpenedSeconds (may_click), so a door that blocks both ways is
        // not swung for ever. Any other click opens the door and is always made. A door shut to give way and now
        // shut in a walk's way is one being walked through (an open leaf that lies across a passage as wide as the
        // door blocks the doorway from that side; opened from in front of it, the leaf swings past): it is opened
        // again, once, even soon after this walk shut it.
        bool ours_open = d && shutting_click(*d, f.now);
        bool give_way = ours_open && (detour_tries(d->id) >= kDoorDetours || !pass_open_door(f));
        bool usable = d && game::door_can_be_used(*d) && !shut(d->id);
        bool again = d && (!clicked_lately(d->id) || gave_way(*d, f.now));
        bool wanted =
            usable && ((early && d->state == game::kSwitchClosed) || (resting && (!ours_open || give_way) && again));
        if (wanted && may_click(*d, f.now)) best = d;
        else if (wanted) note_refused(*d, f.now); // the budget alone stops this click
    }
    float best_d = 15.0f;
    if (!best)
        for (const game::Door* d : env_.doors()) {
            // Only doors at rest shut: an opening click, which may_click does not limit.
            if (!d || d->state != game::kSwitchClosed || !game::door_blocks_movement(*d) || !game::door_can_be_used(*d) ||
                shut(d->id) || (clicked_lately(d->id) && !gave_way(*d, f.now)))
                continue;
            glm::vec3 p = door_position(*d) - f.feet;
            float dist = glm::length(glm::vec2(p));
            // In front, within reach of the walk.
            if (dist >= best_d || std::abs(p.z) > f.height + 4.0f) continue;
            if (dist > 1.0f && glm::dot(glm::normalize(glm::vec2(p)), dir) < 0.3f) continue;
            best = d;
            best_d = dist;
        }
    if (!best) return false;
    door_clicked_at_ = f.now;
    bool reopen = gave_way(*best, f.now);
    bool shutting = shutting_click(*best, f.now);
    if (reopen)
        log::info("nav: opening door {} ({}) again: shut to give way, it is the one being walked through", best->id,
                  best->name);
    else
        log::info("nav: {} door {} ({}) in the way", shutting ? "shutting" : "opening", best->id, best->name);
    const std::uint8_t before = best->state;
    const std::uint32_t stamp = best->timestamp; // before the click: an answer may come at once
    if (!env_.use_door(best->id)) return false;
    note_swing(best->id, before, f.now);
    if (shutting) doors_gave_way_.emplace_back(best->id, f.now);
    if (reopen) std::erase_if(doors_gave_way_, [&](const auto& e) { return e.first == best->id; });
    if (early_door_ && early_door_->id == best->id) early_door_.reset();
    doors_clicked_.emplace_back(best->id, f.now);
    if (shutting) doors_clicks_.emplace_back(best->id, f.now);
    door_waiting_ = best->id;
    door_moved_ = false;
    door_start_state_ = before;
    door_start_stamp_ = stamp;
    door_answered_ = false;
    door_shutting_ = shutting;
    door_wait_until_ = f.now + kDoorWaitSeconds;
    return true;
}

void Navigator::open_door_early(const Frame& f) {
    if (!doors_on() || !env_.door_in_way || !env_.door || !env_.use_door || !env_.door_reachable) return;
    if (early_door_)
        if (const game::Door* d = env_.door(early_door_->id); d && d->state != game::kSwitchClosed) {
            early_door_->moved = true;
            if (d->state == game::kSwitchOpen) note_opened(d->id, f.now);
        }
    if (f.now - early_checked_at_ < kDoorLookSeconds || f.now - door_clicked_at_ < kDoorRetrySeconds) return;
    early_checked_at_ = f.now;
    // The path ahead, at the body's middle, as far as kDoorLookAhead: the first door model a body-sized sphere along
    // it hits (the movement sweep against the doors, as door_in_way).
    const auto& points = follower_.points();
    glm::vec3 lift(0.0f, 0.0f, f.height * 0.5f);
    glm::vec3 from = f.feet + lift;
    float left = kDoorLookAhead;
    std::optional<std::uint8_t> hit;
    for (std::size_t i = follower_.next(); i < points.size() && left > 0.0f && !hit; ++i) {
        glm::vec3 to = points[i] + lift;
        float len = glm::length(to - from);
        if (len < 0.01f) continue;
        if (len > left) to = from + (to - from) * (left / len);
        hit = blocking_door(from, to);
        left -= glm::length(to - from);
        from = to;
    }
    if (!hit) return;
    const game::Door* d = env_.door(*hit);
    // Only a door at rest closed that blocks: one that reads open while in the way (an inverted door, a gate's
    // other half) is left to the stall, where a click is sure to be wanted.
    if (!d || d->state != game::kSwitchClosed || !game::door_blocks_movement(*d) || !game::door_can_be_used(*d)) return;
    if (std::find(doors_shut_.begin(), doors_shut_.end(), d->id) != doors_shut_.end()) return;
    for (const auto& [door, at] : doors_clicked_)
        if (door == d->id && f.now - at < kDoorReclickSeconds && !gave_way(*d, f.now)) return;
    if (!env_.door_reachable(d->id)) return; // not yet: looked at again as the walk comes nearer
    // (At rest shut: an opening click, which may_click does not limit.)
    door_clicked_at_ = f.now;
    bool reopen = gave_way(*d, f.now);
    log::info("nav: opening door {} ({}) ahead{}, {:.1f} away, from ({:.1f}, {:.1f}, {:.1f})", d->id, d->name,
              reopen ? " again: shut to give way, it is the one being walked through" : "",
              glm::length(glm::vec2(door_position(*d) - f.feet)), f.feet.x, f.feet.y, f.feet.z);
    const std::uint8_t before = d->state;
    if (!env_.use_door(d->id)) return;
    note_swing(d->id, before, f.now);
    doors_clicked_.emplace_back(d->id, f.now);
    if (reopen) std::erase_if(doors_gave_way_, [&](const auto& e) { return e.first == d->id; });
    early_door_ = EarlyDoor{d->id, f.now, false};
}

nav::SteerOutput Navigator::frame(const Frame& f) {
    feet_ = f.feet;
    now_ = f.now;
    follower_.set_levitating(f.levitating && !f.swimming); // (in water, the swim's own pitch takes it there)
    if (zone_) zone_->update(f.feet);
    nav::SteerOutput out = stick_ ? stick_frame(f) : afollow_ ? afollow_frame(f) : walk_frame(f);
    if (trace_) trace_frame(f, out);
    return out;
}

nav::SteerOutput Navigator::stand_up(const Frame& f) {
    nav::SteerOutput out;
    if (!f.sitting || f.now - stand_asked_at_ < 1.0) return out;
    stand_asked_at_ = f.now;
    out.stand = true;
    return out;
}

nav::SteerOutput Navigator::walk_frame(const Frame& f) {
    if (goal_.kind == GoalKind::None) return {};
    const auto revision = goal_revision_;
    if (!goal_allowed()) {
        finish("Find navigation stopped: this destination is no longer available.");
        return {};
    }
    if (revision != goal_revision_) return {};
    if (f.player_input) {
        finish("Navigation stopped.");
        return {};
    }
    if (paused_) return {};
    if (!f.can_move) return stand_up(f); // (a walk always has somewhere to go)

    // Waiting for the server's path (no mesh under the player when the walk began).
    if (server_asked_at_ >= 0.0) {
        std::optional<std::vector<glm::vec3>> reply = env_.server_path ? env_.server_path(server_lease_) : std::nullopt;
        if (revision != goal_revision_) return {};
        std::vector<glm::vec3> sp = reply ? std::move(*reply) : std::vector<glm::vec3>{};
        if (reply && sp.empty()) {
            server_asked_at_ = -1.0; // the server has no path: wait for the mesh alone
        } else if (!sp.empty()) {
            // The reply's order is the destination first; the walk wants the player first.
            std::reverse(sp.begin(), sp.end());
            sp.insert(sp.begin(), f.feet);
            // The server's points are at its own mesh's heights, not ours: reached by distance across alone.
            follower_.start(std::move(sp), goal_.distance, false);
            server_asked_at_ = -1.0;
            waiting_mesh_ = false;
        } else if (f.now - server_asked_at_ > kServerPathSeconds) {
            server_asked_at_ = -1.0; // no answer: wait for the mesh alone
        }
    }
    // Waiting for the mesh: try again as tiles arrive, and give up once it is all there.
    if (waiting_mesh_) {
        if (f.now < replan_at_) return {};
        replan_at_ = f.now + kRepathSeconds;
        const bool planned = plan(f.feet);
        if (revision != goal_revision_) return {};
        if (planned) {
            waiting_mesh_ = false;
        } else {
            const bool allowed = goal_allowed();
            if (revision != goal_revision_) return {};
            if (!allowed) {
                finish("Find navigation stopped: this destination is no longer available.");
                return {};
            }
            if (zone_ && zone_->complete() && server_asked_at_ < 0.0) finish("No path to " + goal_.label + ".");
            return {};
        }
    }

    // A goal that moves (a spawn): a new path when it has gone elsewhere.
    if (goal_.kind == GoalKind::Spawn) {
        auto at = goal_point();
        if (revision != goal_revision_) return {};
        if (!at) {
            finish(goal_.label + " is gone.");
            return {};
        }
        if (f.now >= replan_at_) {
            replan_at_ = f.now + kRepathSeconds;
            if (glm::distance(*at, goal_.point) > kRepathMoved) plan(f.feet);
        }
    }

    // A /moveto id: where the spawn is, again each second, so the walk turns after it and the look follows it up
    // or down. A spawn gone, or another in its id, leaves the last place; the walk goes on to it.
    if (goal_.track_spawn && f.now >= goal_.track_at) {
        goal_.track_at = f.now + kMoveToTrackSeconds;
        const game::Spawn* s = env_.spawn ? env_.spawn(goal_.spawn) : nullptr;
        if (revision != goal_revision_) return {};
        if (s && s->incarnation == goal_.incarnation) {
            goal_.point = s->display_valid ? s->display_position : s->position;
            follower_.set_end(goal_.point);
        }
    }

    if (revision != goal_revision_) return {};

    // Out of the swing of a door the walk clicked, until it has swung.
    if (auto s = clear_of_swing(f)) return *s;

    // A door clicked in the way: hold still until it is out of the way (open, or moved and no longer hit by the
    // walk's sweep: a gate's state can show it opening for a while, and it closes again on its own), then go on
    // with the stall clock and the counts started again. One that never moved is named if the walk gets stuck.
    if (door_waiting_) {
        const game::Door* d = env_.door ? env_.door(*door_waiting_) : nullptr;
        if (d && d->state != door_start_state_) door_moved_ = true;
        if (d && door_moved_ && d->state == game::kSwitchOpen) note_opened(d->id, f.now);
        // The server's answer left the door as it was (its timestamp moved, its state never did): the server had it
        // the other way. EQEmu shuts most doors after their close timer (5 s by default) without telling the
        // clients, while the client shows them open until its own repop time (10 or 20 s), so a click to shut one
        // in between opens it on the server, and the answer leaves it open here (the Plane of Hate's side doors,
        // shut to give way). The two agree now: clicked again, once.
        if (d && !door_moved_ && !door_answered_ && d->timestamp != door_start_stamp_ &&
            d->state == door_start_state_ && game::door_can_be_used(*d)) {
            door_answered_ = true;
            log::info("nav: door {} ({}) answered {}, as it was: clicked again", d->id, d->name,
                      d->state == game::kSwitchOpen ? "open" : "shut");
            const std::uint8_t before = d->state;
            const std::uint32_t stamp = d->timestamp;
            if (env_.use_door(d->id)) {
                note_swing(d->id, before, f.now);
                doors_clicked_.emplace_back(d->id, f.now);
                if (door_shutting_) doors_clicks_.emplace_back(d->id, f.now); // a shut clicked again
                door_clicked_at_ = f.now;
                door_start_stamp_ = stamp;
                door_wait_until_ = f.now + kDoorWaitSeconds;
                return {};
            }
        }
        std::optional<std::uint8_t> in_way = door_in_way(f);
        // Another door in the way once this one has moved (a gate's next half): clicked at once.
        if (d && door_moved_ && in_way && *in_way != d->id) {
            door_waiting_.reset();
            if (open_door_ahead(f)) return {};
        }
        bool clear = d && door_moved_ && !in_way;
        if (door_waiting_ && d && !clear && f.now < door_wait_until_) return {};
        if (door_waiting_ && d && !door_moved_) {
            door_failed_ = d->name;
            doors_shut_.push_back(d->id);
            log::info("nav: door {} ({}) did not open", d->id, d->name);
        } else {
            door_failed_.clear();
        }
        door_waiting_.reset();
        follower_.forgive(f.now);
    }
    nav::SteerOutput out = follower_.step(f.feet, f.now);
    if (out.active) open_door_early(f);
    // An open door's leaf in the way (doors swing into the passage, and the mesh runs through them): round it on
    // the side that is clear, rather than stalling against it and clicking it shut.
    // The way round goes into the path ahead of its next corner: beside the walk, then past the leaf.
    if (door_detour_) {
        // Still going round while the point past the leaf is the next corner or the one after it.
        const auto& pts = follower_.points();
        bool ahead = false;
        for (std::size_t i = follower_.next(); i < pts.size() && i <= follower_.next() + 1; ++i)
            if (glm::distance(pts[i], *door_detour_) < 0.01f) ahead = true;
        if (!ahead) door_detour_.reset(); // passed, or a new path
    }
    // A few tries per door and walk: each new way round starts the stall clock again, so one that keeps failing
    // (a leaf across the whole passage) would hold the walk for ever; past them it is a stall (open_door_ahead).
    if (out.active && doors_on() && !options_.pass_open_doors && !door_detour_)
        if (auto way = pass_open_door(f); way && detour_tries(way->door) < kDoorDetours) {
            auto it = std::find_if(detour_tries_.begin(), detour_tries_.end(), [&](const auto& e) { return e.first == way->door; });
            if (it == detour_tries_.end()) detour_tries_.emplace_back(way->door, 1);
            else ++it->second;
            std::vector<glm::vec3> pts{f.feet, way->beside, way->past};
            pts.insert(pts.end(), follower_.points().begin() + static_cast<std::ptrdiff_t>(follower_.next()),
                       follower_.points().end());
            follower_.replace(std::move(pts), follower_.checks_height());
            door_detour_ = way->past;
            log::info("nav: round the open door {} from ({:.1f}, {:.1f}) by ({:.1f}, {:.1f}) to ({:.1f}, {:.1f}), try {}",
                      way->door, f.feet.x, f.feet.y, way->beside.x, way->beside.y, way->past.x, way->past.y,
                      detour_tries(way->door));
            out = follower_.step(f.feet, f.now);
        }
    // The first sign of a stall (the follower's first jump): a closed door in the way is clicked before any
    // jumping and strafing.
    if (out.jump && open_door_ahead(f)) return {};
    out.strafe = safe_strafe(f, out);
    // Never into a zone line by accident: the step ahead (3 units, a body's middle) inside one ends the walk, unless
    // zone lines are allowed or the goal itself is in one.
    if (out.active && !options_.allow_zone_lines && !goal_.trail && regions_) {
        glm::vec3 ahead = f.feet + glm::vec3(std::cos(out.yaw), std::sin(out.yaw), 0.0f) * 3.0f + glm::vec3(0.0f, 0.0f, 2.0f);
        bool goal_in_line = regions_->lookup(goal_.point + glm::vec3(0.0f, 0.0f, 2.0f)).is_zone_line();
        if (!goal_in_line && regions_->lookup(ahead).is_zone_line()) {
            finish(std::format("[Nav] Stopped at a zone line on the way to {} (/nav option zonelines on goes through).",
                               goal_.label));
            return {};
        }
    }
    switch (follower_.state()) {
    case nav::FollowState::Arrived: {
        Goal done = goal_;
        float short_by = glm::length(glm::vec2(done.point - f.feet));
        float rise = done.point.z - f.feet.z;
        // A spawn that floats (flying or levitating) may hang up to kSpawnArriveHeight over the floor the path ends
        // on; one standing on a floor the mesh has no way to is on another floor at the 8 a point's walk keeps.
        const game::Spawn* sp = done.kind == GoalKind::Spawn && env_.spawn ? env_.spawn(done.spawn) : nullptr;
        const bool floats = sp && (sp->fly_mode == 1 || sp->fly_mode == 2 || sp->fly_mode == 5);
        const float other_floor = floats ? kSpawnArriveHeight : kOtherFloor;
        if (partial_ && std::abs(rise) > other_floor) {
            // On another floor than the goal's, with no way there over the mesh (a lift, a jump, a drop it lacks).
            finish(std::format("[Nav] Stopped {:.0f} {} {}: the mesh has no way {} there.", std::abs(rise),
                               rise > 0 ? "below" : "above", done.label, rise > 0 ? "up" : "down"));
            log::debug("nav: ended {:.1f} {} {}", std::abs(rise), rise > 0 ? "below" : "above", done.label);
            return {};
        }
        if (partial_ && short_by > done.distance) {
            finish(std::format("[Nav] Stopped {:.0f} short of {}: as near as the mesh goes.", short_by, done.label));
            log::debug("nav: ended {:.1f} short of {}", short_by, done.label);
            return {};
        }
        finish("");
        if (done.moveto) moveto_arrived_ = true;
        if (done.kind == GoalKind::Door && done.click && env_.use_door) env_.use_door(done.door);
        if (done.kind == GoalKind::Item && done.click && env_.click_object && env_.ground_object &&
            env_.ground_object(done.item))
            env_.click_object(done.item);
        log::debug("nav: arrived at {}", done.label);
        return {};
    }
    case nav::FollowState::NeedsPath: {
        if (open_door_ahead(f)) {
            // Give the door time to open, then carry on along the same path.
            follower_.replace(std::vector<glm::vec3>(follower_.points().begin() +
                                                         static_cast<std::ptrdiff_t>(follower_.next() > 0 ? follower_.next() - 1 : 0),
                                                     follower_.points().end()),
                                  follower_.checks_height());
            return out;
        }
        // Stuck on a ladder (one the movement does not climb, or not from where the link starts): the way up or
        // down it is left out, and the new path goes round if there is a way.
        nav::LadderLink stuck_ladder;
        if (zone_ && ladder_leg(f.feet, &stuck_ladder) != 0 &&
            zone_->mesh().disable_link(stuck_ladder.foot, stuck_ladder.top) > 0)
            log::info("nav: could not climb the ladder from ({:.1f}, {:.1f}, {:.1f}) to ({:.1f}, {:.1f}, {:.1f}); left out",
                      stuck_ladder.foot.x, stuck_ladder.foot.y, stuck_ladder.foot.z, stuck_ladder.top.x,
                      stuck_ladder.top.y, stuck_ladder.top.z);
        const bool planned = plan(f.feet);
        if (revision != goal_revision_) return {};
        if (!planned) {
            const bool allowed = goal_allowed();
            if (revision != goal_revision_) return {};
            if (!allowed) {
                finish("Find navigation stopped: this destination is no longer available.");
                return {};
            }
            // Off the mesh for the moment (falling, or swimming between a deep floor and the surface): no new path
            // from here, so carry on along this one; the follower gives up after a few of these (Failed).
            if (zone_ && !zone_->mesh().nearest(f.feet) && !follower_.points().empty()) {
                follower_.replace(std::vector<glm::vec3>(follower_.points().begin() +
                                                             static_cast<std::ptrdiff_t>(follower_.next() > 0 ? follower_.next() - 1 : 0),
                                                         follower_.points().end()),
                                  follower_.checks_height());
                return out;
            }
            // The mesh may only be unfinished there: wait for its tiles (and ask the server again for a spawn).
            if (zone_ && !zone_->complete()) {
                follower_.stop();
                waiting_mesh_ = true;
                replan_at_ = f.now + kRepathSeconds;
                if (goal_.kind == GoalKind::Spawn && env_.request_server_path && server_asked_at_ < 0.0) {
                    if (!server_owner_) server_owner_ = core::next_process_identity();
                    const auto lease = env_.request_server_path(goal_.spawn,
                        {server_owner_, goal_revision_, goal_.eligible ? game::ServerPathOrigin::Purpose::NpcFind : game::ServerPathOrigin::Purpose::ManualNavigation,
                         goal_.live, true});
                    if (revision != goal_revision_) {
                        if (lease && env_.cancel_server_path) env_.cancel_server_path(lease);
                        return {};
                    }
                    server_lease_ = lease;
                    if (server_lease_) server_asked_at_ = f.now;
                }
                return {};
            }
            finish("No path to " + goal_.label + ".");
            return {};
        }
        out = follower_.step(f.feet, f.now);
        out.strafe = safe_strafe(f, out);
        steer_body(f, out);
        steer_ladder(f, out);
        return out;
    }
    case nav::FollowState::Failed:
        log_stuck(f);
        finish("Navigation stuck going to " + goal_.label +
               (door_failed_.empty() ? std::string(".") : " (the door " + door_failed_ + " did not open)."));
        return {};
    default: break;
    }
    steer_body(f, out);
    steer_ladder(f, out);
    // A /moveto id out of the water looks at the spawn (its place as last taken), from the player's own height:
    // the pitch is only the view there, the walk keeps to the ground.
    if (out.active && goal_.track_spawn && !f.swimming) {
        const glm::vec3 to = goal_.point - (f.feet + glm::vec3(0.0f, 0.0f, f.height));
        out.pitch = std::clamp(std::atan2(to.z, std::max(glm::length(glm::vec2(to)), 0.5f)), -kMoveToLookSteepest,
                               kMoveToLookSteepest);
    }
    // Logged once the change has held for a second (at the surface the body bobs in and out of the water).
    if (f.swimming == swim_logged_) swim_changed_at_ = -1.0;
    else if (swim_changed_at_ < 0.0) swim_changed_at_ = f.now;
    if (out.active && f.swimming != swim_logged_ && f.now - swim_changed_at_ >= 1.0) {
        swim_logged_ = f.swimming;
        swim_changed_at_ = -1.0;
        log::debug("nav: {} (air {:.0f}%)", f.swimming ? "swimming" : "out of the water", f.air * 100.0f);
    }
    return out;
}

bool Navigator::shore_ahead(const nav::PathFollower& path, const glm::vec3& feet) const {
    if (!collision_ || !regions_ || path.next() >= path.points().size()) return false;
    // Along the path, not only its next corner: the mesh joins a water surface and a bank that is within a climb
    // of it into one stretch, so the path can cross the shore with no corner there. Ground the path is over is
    // the shore where its solid floor (water surfaces are passable, not floors) is out of the water.
    for (float d = 1.0f; d <= kShoreReach; d += 1.0f) {
        const glm::vec3 p = path.ahead(feet, d);
        const std::optional<float> floor = collision_->floor_below(p + glm::vec3(0.0f, 0.0f, kShoreProbeUp), 0.0f);
        if (floor && *floor > feet.z && !water_at(glm::vec3(p.x, p.y, *floor + 0.5f))) return true;
    }
    return false;
}

int Navigator::ladder_leg(const glm::vec3& feet, nav::LadderLink* which) const {
    if (ladder_links_.empty()) return 0;
    const auto& pts = follower_.points();
    const std::size_t next = follower_.next();
    if (next == 0 || next >= pts.size()) return 0;
    const glm::vec3& from = pts[next - 1];
    const glm::vec3& to = pts[next];
    // Detour moves a link's ends onto the mesh, up to kLadderSnap across and a climb in height.
    auto same = [](const glm::vec3& a, const glm::vec3& b) {
        return glm::length(glm::vec2(a - b)) <= nav::kLadderSnap + 0.1f && std::abs(a.z - b.z) <= 4.5f;
    };
    auto flat = [](const glm::vec3& a, const glm::vec3& b) { return glm::length(glm::vec2(a - b)); };
    for (const nav::LadderLink& l : ladder_links_) {
        // The leg from one end to the other; or, with a path found on the way (from where the walk stood), the
        // other end next and the walk still near the ladder.
        int leg = 0;
        if (same(to, l.top) && (same(from, l.foot) || (flat(feet, l.foot) < kLadderNear && feet.z < l.top.z - 1.0f)))
            leg = 1;
        else if (same(to, l.foot) && (same(from, l.top) || (flat(feet, l.top) < kLadderNear && feet.z > l.foot.z + 1.0f)))
            leg = -1;
        if (leg == 0) continue;
        if (which) *which = l;
        return leg;
    }
    return 0;
}

void Navigator::steer_ladder(const Frame& f, nav::SteerOutput& out) {
    if (!out.active) return;
    if (const int leg = ladder_leg(f.feet)) {
        out.pitch = static_cast<float>(leg) * kLadderPitch;
        // Into the rungs, whatever steer_body made of a top or foot straight over or under the feet: the movement
        // rules climb only while the walk presses forward into the ladder.
        out.forward = true;
        out.vertical_only = false;
        ladder_pitched_ = true;
        return;
    }
    // Off the ladder: the look levelled once (the swim pitch takes over in the water).
    if (ladder_pitched_ && !out.pitch) out.pitch = 0.0f;
    ladder_pitched_ = false;
}

void Navigator::steer_body(const Frame& f, nav::SteerOutput& out) const {
    if (!out.active || follower_.next() >= follower_.points().size()) return;
    const glm::vec3& target = follower_.points()[follower_.next()];
    out.pitch = swim_pitch(f, target, follower_.ahead(f.feet, kSwimAhead), f.swimming && shore_ahead(follower_, f.feet));
    // Levitating, the body floats on over a path that drops away: the move-down key takes it down to it. Only a
    // path at the mesh's heights (not the server's, a flat /moveto's or /afollow's trail, which has its own rule).
    if (f.levitating && !f.swimming && !goal_.trail && !goal_.flat && follower_.checks_height())
        out.move_down = follower_.ahead(f.feet, kNavSinkAhead).z < f.feet.z - kNavSink;
    if (!out.over_point || !f.swimming || !out.pitch) return;
    // Swimming straight over or under the next point (a column of water, a dive to a floor).
    if (*out.pitch > 0.0f && !f.head_under) {
        // At the surface under a point out of the water: the swim jump climbs out, and needs forward with the
        // heading aimed, as before the hold.
        out.yaw = std::atan2(target.y - f.feet.y, target.x - f.feet.x);
        out.forward = true;
        return;
    }
    // Up to the point's column by the pitch, then up or down on the spot: no forward to drift off it by (under a
    // ledge beside the column). Level at the surface there is nowhere to go: it holds.
    out.forward = !out.beside_point;
    if (out.beside_point && *out.pitch != 0.0f) out.vertical_only = true;
}

bool Navigator::water_at(const glm::vec3& p) const { return regions_ && regions_->lookup(p).is_water(); }

bool Navigator::wet_point(const glm::vec3& p) const {
    return water_at(p + glm::vec3(0.0f, 0.0f, 2.0f)) || water_at(p - glm::vec3(0.0f, 0.0f, 1.5f));
}

int Navigator::safe_strafe(const Frame& f, const nav::SteerOutput& out) const {
    // An unsticking strafe never steps off a ledge (a walkway over a pit): with a drop beside the walk on either
    // side, it only jumps. Both sides are tested, so it holds whichever way the strafe keys turn the heading.
    if (out.strafe == 0 || !collision_ || f.swimming) return out.strafe;
    const glm::vec3 side(-std::sin(out.yaw), std::cos(out.yaw), 0.0f);
    for (float s : {-1.0f, 1.0f}) {
        glm::vec3 p = f.feet + side * (s * kStrafeProbe);
        std::optional<float> floor = collision_->floor_below(p + glm::vec3(0.0f, 0.0f, kStrafeStepUp), 0.0f);
        if (!floor || f.feet.z - *floor > kStrafeDrop) return 0;
    }
    return out.strafe;
}

bool Navigator::swim_needs_air(const Frame& f) {
    constexpr float kAirLow = 0.35f;
    return f.head_under && f.air < kAirLow;
}

std::optional<float> Navigator::swim_pitch(const Frame& f, const glm::vec3& aim, std::optional<glm::vec3> along,
                                           bool shore) const {
    if (!f.swimming) return std::nullopt;
    // Our own numbers (docs/navigation.md "Water"): when to head for air, how steep.
    constexpr float kClimbOut = 0.7f, kUp = 1.0f, kSteepest = 1.1f, kSteepVertical = 1.4f;
    if (swim_needs_air(f)) return kUp;
    float d = glm::length(glm::vec2(aim - f.feet));
    float dz = aim.z - f.feet.z;
    bool aim_wet = wet_point(aim);
    if (regions_ && (shore || (!aim_wet && d < kShoreReach))) return kClimbOut;
    if (along) {
        d = glm::length(glm::vec2(*along - f.feet));
        dz = along->z - f.feet.z;
    }
    // At the surface (the head out, or no water a little over it: the swimmer cannot rise further) with the way
    // ahead no deeper: level, so forward goes across rather than pushing up against the surface for nothing.
    bool at_surface = !f.head_under || (regions_ && !water_at(f.feet + glm::vec3(0.0f, 0.0f, f.height + 1.5f)));
    if (at_surface && dz > -2.0f) return 0.0f;
    // Straight over or under (a link between a deep floor and the surface): steeper, so the swim stays on the column.
    float steepest = d < 3.0f ? kSteepVertical : kSteepest;
    return std::clamp(std::atan2(dz, std::max(d, 0.5f)), -steepest, steepest);
}

void Navigator::end_follow() {
    follow_path_.stop();
    follow_retry_at_ = 0.0;
}

Navigator::FollowAssist Navigator::assist_follow(const glm::vec3& feet, const glm::vec3& target_feet, bool clear_line,
                                                 double now) {
    FollowAssist out;
    if (!options_.assist_follow || now < follow_retry_at_) return out;
    ensure_zone();
    if (!zone_ || zone_->mesh().tile_count() == 0) return out;
    const nav::NavMesh& mesh = zone_->mesh();
    // Off the mesh (levitating, swimming, a ledge it left out): the original's step alone.
    if (!mesh.nearest(feet)) {
        follow_path_.stop();
        return out;
    }
    // A clear sight line that can be walked straight: the original's step, as it is.
    if (clear_line && mesh.walkable_line(feet, target_feet, options_)) {
        follow_path_.stop();
        return out;
    }
    bool moving = follow_path_.state() == nav::FollowState::Moving;
    bool replan = !moving || follow_path_.state() == nav::FollowState::NeedsPath ||
                  (now >= follow_replan_at_ && glm::distance(target_feet, follow_planned_to_) > kRepathMoved);
    if (replan) {
        follow_replan_at_ = now + kRepathSeconds;
        nav::PathResult r = mesh.find_path(feet, target_feet, options_);
        if (!r.found()) {
            follow_path_.stop();
            return out;
        }
        follow_planned_to_ = target_feet;
        if (follow_path_.state() == nav::FollowState::Moving || follow_path_.state() == nav::FollowState::NeedsPath)
            follow_path_.replace(std::move(r.points));
        else
            follow_path_.start(std::move(r.points), 1.0f);
    }
    out.steer = follow_path_.step(feet, now);
    if (follow_path_.state() == nav::FollowState::Failed) {
        // Stuck even with the mesh: the original's step for a while, then the mesh again.
        log::info("nav: /follow's detour is stuck; the plain follow for 5 s");
        follow_path_.stop();
        follow_retry_at_ = now + 5.0;
        return {};
    }
    if (!out.steer.active) return out; // arrived at the path's end (the spawn's last place): the original's step
    out.detour = true;
    const auto& pts = follow_path_.points();
    if (follow_path_.next() < pts.size()) {
        out.aim = pts[follow_path_.next()];
        out.along = follow_path_.ahead(feet, kSwimAhead);
        out.shore = shore_ahead(follow_path_, feet);
    }
    out.remaining = follow_path_.remaining(feet) + (pts.empty() ? 0.0f : glm::length(glm::vec2(target_feet - pts.back())));
    return out;
}

void Navigator::draw_overlay(ImDrawList* dl, const glm::mat4& view_proj, const glm::vec4& area) const {
    if (!overlay_ || !dl) return;
    auto project = [&](const glm::vec3& p, ImVec2& out) {
        glm::vec4 c = view_proj * glm::vec4(p, 1.0f);
        if (c.w <= 0.1f) return false;
        out = ImVec2(area.x + (c.x / c.w * 0.5f + 0.5f) * area.z, area.y + (0.5f - c.y / c.w * 0.5f) * area.w);
        return true;
    };
    dl->PushClipRect(ImVec2(area.x, area.y), ImVec2(area.x + area.z, area.y + area.w));
    constexpr float kRange = 150.0f;
    if (zone_) {
        zone_->mesh().for_each_polygon([&](std::span<const glm::vec3> outline, nav::Area a) {
            if (outline.empty() || glm::distance(outline[0], feet_) > kRange) return;
            ImU32 colour = a == nav::Area::Water      ? IM_COL32(60, 140, 255, 110)
                           : a == nav::Area::Lava     ? IM_COL32(255, 70, 40, 130)
                           : a == nav::Area::ZoneLine ? IM_COL32(220, 80, 255, 130)
                           : a == nav::Area::PvP      ? IM_COL32(255, 200, 40, 110)
                                                      : IM_COL32(60, 220, 120, 90);
            for (std::size_t i = 0; i < outline.size(); ++i) {
                ImVec2 a2, b2;
                const glm::vec3 lift(0.0f, 0.0f, 0.2f);
                if (project(outline[i] + lift, a2) && project(outline[(i + 1) % outline.size()] + lift, b2))
                    dl->AddLine(a2, b2, colour, 1.0f);
            }
        });
        // The links: drops in orange, swims (and drops it can climb back up) in light blue, ladders in green.
        zone_->mesh().for_each_link([&](const glm::vec3& a, const glm::vec3& b, bool both, nav::Area kind) {
            if (glm::distance(a, feet_) > kRange) return;
            ImVec2 a2, b2;
            const ImU32 colour = kind == nav::Area::Ladder ? IM_COL32(90, 230, 110, 220)
                                 : both                    ? IM_COL32(140, 200, 255, 200)
                                                           : IM_COL32(255, 150, 40, 200);
            if (project(a, a2) && project(b, b2)) dl->AddLine(a2, b2, colour, 2.0f);
        });
    }
    for (const nav::PathFollower* f : {&follower_, &follow_path_}) {
        const auto& pts = f->points();
        ImU32 colour = f == &follower_ ? IM_COL32(255, 230, 40, 230) : IM_COL32(80, 220, 255, 230);
        for (std::size_t i = f->next() > 0 ? f->next() - 1 : 0; i + 1 < pts.size(); ++i) {
            ImVec2 a2, b2;
            const glm::vec3 lift(0.0f, 0.0f, 0.5f);
            glm::vec3 from = i + 1 == f->next() ? feet_ : pts[i];
            if (project(from + lift, a2) && project(pts[i + 1] + lift, b2)) dl->AddLine(a2, b2, colour, 3.0f);
        }
    }
    dl->PopClipRect();
}

} // namespace hailstone::app
