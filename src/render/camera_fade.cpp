#include "render/camera_fade.h"

#include <cmath>

namespace hailstone::render {

void CameraFadeState::begin() {
    for (auto& pair : entries_) pair.second.seen = false;
}

void CameraFadeState::step(std::uint32_t id, std::uint64_t incarnation, const CameraFade& target, float dt) {
    if (target == CameraFade{} && !entries_.contains(id)) return;
    auto& entry = entries_[id];
    if (entry.incarnation != incarnation) entry = {incarnation, {}, false};
    entry.seen = true;
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    // With a fixed speed in each direction a turning camera can interrupt a fade without a pop.
    auto ease = [dt](float& current, float& floor, float goal) {
        if (goal < 1.0f) floor = goal;
        if (current > goal) current = std::max(goal, current - dt * (1.0f - floor) / 0.15f);
        else current = std::min(goal, current + dt * (1.0f - floor) / 0.30f);
    };
    ease(entry.value.body, entry.floor.body, target.body);
    ease(entry.value.primary, entry.floor.primary, target.primary);
    ease(entry.value.secondary, entry.floor.secondary, target.secondary);
    ease(entry.value.head, entry.floor.head, target.head);
}

CameraFadeView CameraFadeState::finish() {
    // Drop newly protected targets, despawns and lost roster membership immediately.
    std::erase_if(entries_, [](const auto& pair) { return !pair.second.seen || pair.second.value == CameraFade{}; });
    return view();
}

} // namespace hailstone::render
