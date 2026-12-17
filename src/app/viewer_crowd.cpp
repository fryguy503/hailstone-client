#include "app/viewer_crowd.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

#include <glm/trigonometric.hpp>

#include "app/light_tweaks.h"
#include "game/coords.h"
#include "game/spawn_animation.h"

namespace hailstone::app {

namespace {

// Player races 1-12, 128 and 130, each male then female.
constexpr std::array<CrowdRace, 44> kCrowdRaces{{
    {1, 0, true},   {1, 1, true},   {2, 0, true},   {2, 1, true},   {3, 0, true},   {3, 1, true},
    {4, 0, true},   {4, 1, true},   {5, 0, true},   {5, 1, true},   {6, 0, true},   {6, 1, true},
    {7, 0, true},   {7, 1, true},   {8, 0, true},   {8, 1, true},   {9, 0, true},   {9, 1, true},
    {10, 0, true},  {10, 1, true},  {11, 0, true},  {11, 1, true},  {12, 0, true},  {12, 1, true},
    {128, 0, true}, {128, 1, true}, {130, 0, true}, {130, 1, true},
    // Some NPC races, classic and Luclin.
    {15, 0, false}, {42, 0, false}, {44, 0, false}, {67, 0, false}, {71, 0, false}, {77, 0, false},
    {90, 0, false}, {13, 0, false}, {14, 0, false}, {28, 0, false}, {36, 0, false}, {46, 0, false},
    {60, 0, false}, {70, 0, false}, {75, 0, false}, {85, 0, false},
}};

// The turn off facing the camera: kCrowdTurns steps of kCrowdTurnDegrees, centred on straight at it.
constexpr std::size_t kCrowdTurns = 5;
constexpr float kCrowdTurnDegrees = 8.0f;
// Every kCrowdWalkEvery-th NPC (from index 1) walks in place: about a third. Of the rest, every kCrowdSitEvery-th
// (from index kCrowdSitAt, never a walker's) sits.
constexpr std::size_t kCrowdWalkEvery = 3;
constexpr std::size_t kCrowdSitEvery = 12;
constexpr std::size_t kCrowdSitAt = 5;
// Armour materials 0 (cloth) .. 3 (plate) and faces 0 .. 3, which every player race has.
constexpr std::size_t kCrowdArmorTiers = 4;
constexpr std::size_t kCrowdFaces = 4;
// The spawn record's walk and run speeds, and the walkers' speed (units per 50 ms tick): under the walk speed, so the
// clip is the walk, not the run (game/mechanics/anim_select.cpp).
constexpr float kCrowdWalkSpeed = 0.7f;
constexpr float kCrowdRunSpeed = 1.25f;
constexpr float kCrowdWalkVelocity = 0.5f;
// Appearance slots 1-6: chest, arms, wrists, hands, legs, feet (game::Appearance::material).
constexpr std::size_t kFirstArmorSlot = 1, kEndArmorSlot = 7;

} // namespace

std::span<const CrowdRace> crowd_races() { return kCrowdRaces; }

std::vector<glm::vec2> crowd_places(int count, glm::vec2 camera, float yaw) {
    std::vector<glm::vec2> out;
    if (count <= 0) return out;
    out.reserve(static_cast<std::size_t>(count));
    const glm::vec2 forward(std::cos(yaw), std::sin(yaw));
    const glm::vec2 left(-forward.y, forward.x);
    const float widen = std::tan(glm::radians(kCrowdHalfAngleDegrees));
    for (int row = 0; static_cast<int>(out.size()) < count; ++row) {
        const float distance = kCrowdFirstRow + static_cast<float>(row) * kCrowdSpacing;
        const int fits = 1 + static_cast<int>(2.0f * distance * widen / kCrowdSpacing);
        const int n = std::min(fits, count - static_cast<int>(out.size()));
        // On the full row's slots, filled from the middle one outward on alternate sides: a partial last row stays
        // about centred, and a bigger crowd's row starts as the smaller one's.
        const int middle = (fits - 1) / 2;
        for (int k = 0; k < n; ++k) {
            const int step = (k + 1) / 2;
            const int slot = k % 2 == 1 ? middle + step : middle - step;
            const float across = (static_cast<float>(slot) - static_cast<float>(fits - 1) * 0.5f) * kCrowdSpacing;
            out.push_back(camera + forward * distance + left * across);
        }
    }
    return out;
}

std::vector<CrowdMember> plan_crowd(int count, glm::vec2 camera, float yaw, std::span<const CrowdRace> races,
                                    int lights) {
    std::vector<CrowdMember> out;
    if (races.empty()) return out;
    const std::vector<glm::vec2> places = crowd_places(count, camera, yaw);
    out.reserve(places.size());
    for (std::size_t i = 0; i < places.size(); ++i) {
        CrowdMember m;
        m.id = kCrowdFirstId + static_cast<std::uint32_t>(i);
        m.place = places[i];
        m.race = races[i % races.size()];
        // Facing the camera, turned a little either way so the rows do not stand drilled.
        const glm::vec2 to_camera = camera - m.place;
        const float turn = (static_cast<float>(i % kCrowdTurns) - static_cast<float>(kCrowdTurns / 2)) *
                           glm::radians(kCrowdTurnDegrees);
        m.heading = game::yaw_to_heading(std::atan2(to_camera.y, to_camera.x) + turn);
        if (i % kCrowdWalkEvery == 1) m.pose = CrowdPose::Walk;
        else if (i % kCrowdSitEvery == kCrowdSitAt) m.pose = CrowdPose::Sit;
        // Each time the rotation comes round, the same race wears other armour and another face.
        const std::size_t round = i / races.size();
        m.armor = static_cast<std::uint8_t>((i + round) % kCrowdArmorTiers);
        m.face = static_cast<std::uint8_t>(round % kCrowdFaces);
        if (static_cast<int>(i) < lights) m.light = static_cast<std::uint8_t>(1 + i % kCrowdLastLightType);
        out.push_back(m);
    }
    return out;
}

game::Spawn crowd_spawn(const CrowdMember& m, float floor) {
    game::Spawn s;
    s.id = m.id;
    s.name = "crowd" + std::to_string(m.id);
    s.race = m.race.race;
    s.gender = m.race.gender;
    s.class_id = 1;
    s.level = 1;
    s.is_npc = true;
    s.position = glm::vec3(m.place, floor);
    s.heading = m.heading;
    s.walk_speed = kCrowdWalkSpeed;
    s.run_speed = kCrowdRunSpeed;
    if (m.pose == CrowdPose::Walk) {
        // Its velocity alone: nothing steps it (WorldState::smooth is not run), so it walks where it stands.
        const float yaw = game::heading_to_yaw(m.heading);
        s.velocity = glm::vec3(std::cos(yaw), std::sin(yaw), 0.0f) * kCrowdWalkVelocity;
        s.speed_run = kCrowdWalkVelocity;
    } else if (m.pose == CrowdPose::Sit) {
        s.stand_state = game::kStandStateSitting;
    }
    if (m.race.player) {
        for (std::size_t slot = kFirstArmorSlot; slot < kEndArmorSlot; ++slot) s.appearance.material[slot] = m.armor;
        s.appearance.face = m.face;
    } else {
        s.appearance.texture = 0; // the race's own body texture, as an NPC record sends it
    }
    s.light_type = m.light;
    s.display_position = s.position;
    s.display_heading = s.heading;
    s.display_valid = true;
    return s;
}

bool crowd_dressed(std::size_t instances, std::size_t undressed, std::size_t pending_lookups) {
    return instances > 0 && undressed == 0 && pending_lookups == 0;
}

std::vector<game::LightSource> crowd_carried_lights(const game::WorldState& world) {
    std::vector<const game::Spawn*> carriers;
    for (const auto& entry : world.spawns)
        if (entry.second.light_type != 0) carriers.push_back(&entry.second);
    std::sort(carriers.begin(), carriers.end(),
              [](const game::Spawn* a, const game::Spawn* b) { return a->id < b->id; });
    constexpr LightTweaks kDefaults{};
    constexpr float kPercent = 100.0f;
    std::vector<game::LightSource> out;
    out.reserve(carriers.size());
    for (const game::Spawn* s : carriers) {
        auto l = game::spawn_carried_light(*s);
        if (l) l = game::scaled_carried_light(*l, static_cast<float>(kDefaults.carried_light) / kPercent,
                                              static_cast<float>(kDefaults.carried_light_reach) / kPercent);
        if (l) out.push_back(*l);
    }
    return out;
}

std::size_t put_carried_first(std::vector<game::LightSource>& lights, std::span<const game::LightSource> carried,
                              std::size_t effects, const glm::vec3& center, float range, std::size_t budget) {
    effects = std::min(effects, lights.size());
    std::vector<game::LightSource> out = game::select_carried_lights(carried, std::nullopt, center, range, budget,
                                                                     effects, lights.size() - effects);
    const std::size_t count = out.size();
    out.insert(out.end(), lights.begin(),
               lights.begin() + static_cast<std::ptrdiff_t>(std::min(lights.size(), budget - count)));
    lights = std::move(out);
    return count;
}

} // namespace hailstone::app
