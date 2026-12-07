#pragma once

// Walking a path the way a player would: each step gives the heading to face and the movement keys to hold, never a
// position. The character still moves by the client's own movement rules (game/mechanics: speed, collision,
// gravity), so a navigating character moves exactly as fast and as far as one under a player's hands, and the
// server sees ordinary movement. The heading is set at once, as /follow's FollowPlayerAI sets it (game/follow.h).
//
// Getting unstuck: when the distance to the next corner stops shrinking, the follower jumps and strafes, one side
// then the other; when that does not help it asks for a new path (NeedsPath), and after a few new paths with no
// corner reached it gives up (Failed) rather than running into a wall for ever.

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::nav {

enum class FollowState { Idle, Moving, Arrived, NeedsPath, Failed };

struct SteerOutput {
    bool active = false; // false: leave the movement alone
    float yaw = 0.0f;    // world yaw (radians, counterclockwise from +X, game/coords.h)
    bool forward = false;
    bool jump = false;   // pressed this step
    int strafe = 0;      // -1 left, +1 right
    std::optional<float> pitch; // the look pitch (radians, up positive) while swimming; none: leave it
    // Hailstone: swimming, with `pitch`: only the up or down push, no forward (as /follow's held swim,
    // game::FollowSwimStep::vertical_only). /afollow near enough across, but not at the spawn's depth.
    bool vertical_only = false;
    // Hailstone: hold CMD_MOVE_DOWN (a levitating body sinks: the buoyancy ProcessControls gives it). Applied
    // whether or not `active` (/afollow holding near enough across sinks to a levitating spawn's height).
    bool move_down = false;
    // Hailstone: the player sits and the walk, /stick or /afollow needs to move: stand them up (the sit key's toggle,
    // GameConnection::sit_toggle). Nothing else is steered until they stand.
    bool stand = false;
    // Hailstone: the next point is straight over or under the feet (within the tuning's corner_reach across, out of
    // its reach in height), so no heading leads to it: `yaw` is the heading the walk had, not one aimed at it, and
    // `forward` ends once the point is over_point_past behind along that heading (PathFollower::step).
    bool over_point = false;
    // ... and it is no longer ahead along that heading (beside the feet, or behind them).
    bool beside_point = false;
};

struct FollowerTuning {
    float corner_reach = 2.0f;      // a corner counts as reached this close (flat)
    // ... and this close in height, as the end does: a corner on the floor over or under the character is not
    // reached by standing beneath or above it (a ramp that winds over itself, a balcony over a hall).
    float vertical_reach = 8.0f;
    // Levitating (set_levitating), a corner or the end this far below the feet still counts as reached across. Not
    // any depth: a floor under the one the player floats on (a lower level, a stair winding beneath) is not reached
    // by passing over it.
    float levitate_drop = 20.0f;
    float progress = 0.5f;          // the distance gained that counts as progress
    double stall_seconds = 1.0;     // no progress for this long: stuck
    double unstick_seconds = 0.6;   // how long a jump and strafe lasts
    int unsticks_per_path = 3;      // jumps and strafes before asking for a new path
    int paths_without_corner = 3;   // new paths with no corner reached before giving up
    // A frame longer than this (a hitch: a zone loading, a new model built) gives the character no more time to
    // move than this much; the rest is not counted toward a stall or against a jump and strafe.
    double max_frame_seconds = 0.25;
    // Hailstone: a point straight over or under the feet does not turn the walk (SteerOutput::over_point). Aimed at
    // each step, the heading turned about with every step the character took across the point: it spun on the spot
    // until the stall's new path. Off: the heading is aimed at the point whatever its height (/follow's detour, whose
    // forward is the original's own).
    bool hold_over_point = true;
    // ... and how far past the point the walk goes on before it stops pressing forward: a ledge's edge over a
    // landing is walked off, not stopped at. Our number; less than corner_reach, so the walk stops inside it.
    float over_point_past = 1.0f;
};

class PathFollower {
public:
    explicit PathFollower(FollowerTuning t = {}) : tune_(t) {}

    // A new goal: the path from the character (points[0]) to the end, finished within `arrive` (flat) of the end,
    // and within the tuning's vertical_reach in height. `check_height` false: flat only (a path whose heights are
    // not the mesh's, the server's).
    void start(std::vector<glm::vec3> points, float arrive, bool check_height = true);
    // A fresh path to the same goal (a moving target, or after NeedsPath): the unstick counters carry on.
    void replace(std::vector<glm::vec3> points, bool check_height = true);
    void stop();
    // A path that grows at its end as what it leads to moves on (/afollow's trail): more points after the last, and
    // how near its new end it finishes. The walk carries on as it is: its corner, stall clock and counters kept.
    void extend(const std::vector<glm::vec3>& more) { points_.insert(points_.end(), more.begin(), more.end()); }
    void set_arrive(float arrive) { arrive_ = arrive; }
    // How far above or below the end the walk may finish (its corners still use the tuning's vertical_reach); < 0,
    // as start() leaves it: vertical_reach. A spawn walk's is more, for a spawn that floats (Navigator).
    void set_arrive_height(float reach) { arrive_height_ = reach; }
    // Hailstone: the player levitates (fly mode 2 or 5): a corner or end below the feet, up to the tuning's
    // levitate_drop, counts as reached across alone, and progress toward it is measured across. Such a body drifts down slower than a downhill path drops,
    // so it floats over the path's corners: held to their height, the walk circled them and took the slow descent
    // for a stall (its unstick strafes and jumps). A point above still needs its height. Set each step.
    void set_levitating(bool levitating) { levitating_ = levitating; }
    // Hailstone: on a path walked flat (start's check_height false), the points this says yes to are still reached
    // only within the height allowances, as on a checked path (/afollow's points in water, so a swimmer goes to the
    // depth the spawn swam at). Kept across replace(); none (the default): flat is flat everywhere.
    void set_height_rule(std::function<bool(const glm::vec3&)> rule) { height_rule_ = std::move(rule); }
    // While `hold` answers true for the feet, the walk is not done, however near the end (partway up a ladder, the
    // end on the floor at its top: app/navigator.h). Kept across paths.
    void set_hold_arrival(std::function<bool(const glm::vec3&)> hold) { hold_arrival_ = std::move(hold); }
    // Moves the last point (a goal that is taken again as it moves, Navigator::moveto_spawn).
    void set_end(const glm::vec3& end) {
        if (!points_.empty()) points_.back() = end;
    }
    // Progress of another kind (a door clicked and opened): the stall clock and the unstick and new-path counts
    // start again, and a walk that asked for a new path carries on along this one.
    void forgive(double now);

    // One frame: where the character's feet are and the time in seconds.
    SteerOutput step(const glm::vec3& feet, double now);

    FollowState state() const { return state_; }
    const std::vector<glm::vec3>& points() const { return points_; }
    std::size_t next() const { return next_; }
    float arrive_distance() const { return arrive_; }
    bool checks_height() const { return check_height_; }
    // The point `distance` (flat) on along the path from where `feet` is level with on the leg being walked (the
    // previous corner to the next), with the path's height there; the next corner when that leg is straight up or
    // down. What a swimmer steers its pitch by, so it keeps to the path's height (a walked path's corners are on the
    // floor, and a straight line at one from above can run into the top of a low opening).
    glm::vec3 ahead(const glm::vec3& feet, float distance) const;
    // The flat length left: from `feet` through the corners still ahead.
    float remaining(const glm::vec3& feet) const;
    const std::string& failure() const { return failure_; }
    // Stuck (MQ2MoveUtils' MoveUtils.Stuck, for /moveto and /stick): a stall was found and the walk has made no
    // progress since (a corner reached, the gap to the next one shrunk by the tuning's `progress`, or forgive()).
    // Only while the walk goes on (Moving or NeedsPath).
    bool stuck() const { return stuck_ && (state_ == FollowState::Moving || state_ == FollowState::NeedsPath); }

private:
    void target_changed(double now);
    bool checks_height_at(const glm::vec3& p) const { return check_height_ || (height_rule_ && height_rule_(p)); }
    FollowerTuning tune_;
    std::function<bool(const glm::vec3&)> height_rule_; // set_height_rule's
    std::function<bool(const glm::vec3&)> hold_arrival_; // set_hold_arrival's
    FollowState state_ = FollowState::Idle;
    std::vector<glm::vec3> points_;
    std::size_t next_ = 0;
    float arrive_ = 1.0f;
    float arrive_height_ = -1.0f; // set_arrive_height's
    bool levitating_ = false;     // set_levitating's
    bool check_height_ = true;
    float best_ = 0.0f;           // nearest the current corner has been
    double progress_at_ = -1.0;   // when best_ last improved; < 0: set on the next step
    double unstick_until_ = -1.0;
    double last_step_ = -1.0;     // the time of the previous step; < 0: none since the walk started
    int unstick_side_ = 1;
    int unsticks_ = 0;
    int paths_ = 0;               // replacements since a corner was last reached
    bool stuck_ = false;          // a stall found, no progress since (stuck())
    float yaw_ = 0.0f;            // the heading last aimed (kept across replace(): a new path from the same place)
    bool have_yaw_ = false;
    std::string failure_;
};

} // namespace hailstone::nav
