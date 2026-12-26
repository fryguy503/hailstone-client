#pragma once

// The login screen scene's camera: looks along -x at `pitch`, stock field of view, and frames the model's box in the
// free area the script leaves for it, the body's middle at `middle_x` (the area's middle by default) and the box
// sideways symmetric around it. The area is x0, y0, x1, y1 in 0..1 of the window (y down).

#include <span>

#include <glm/glm.hpp>

namespace hailstone::game {

// The look values hs.LoginSet("sceneArea", ..., middleX, minDistance, pitch) may pass: the same bounds as LS.LOOK in
// ui/modern/lib/login_scene.lua; C++ clamps to them too.
inline constexpr float kSceneMinDistanceMin = 1.0f;
inline constexpr float kSceneMinDistanceMax = 4.0f;
inline constexpr float kSceneMinDistanceDefault = 1.3f;
inline constexpr float kScenePitchMin = -30.0f;
inline constexpr float kScenePitchMax = 10.0f;
inline constexpr float kScenePitchDefault = -4.0f;
// Least share of the area's width kept each side of middleX, so place 0 and 1 still have room for the box.
inline constexpr float kSceneMiddleEdgeRoom = 0.05f;
// Free space the camera keeps around a flame or smoke emitter's cloud, in world units (LS.LOOK emitterGap).
inline constexpr float kSceneEmitterGapMin = 0.0f;
inline constexpr float kSceneEmitterGapMax = 10.0f;
inline constexpr float kSceneEmitterGapDefault = 2.0f;
// An obstacle whose sphere reaches this close in front of the lens and overlaps the image counts as in the way,
// even when it stands beside the sight line to the body.
inline constexpr float kSceneObstacleNear = 8.0f;

// A flame or smoke emitter's cloud the camera must stay out of: a sphere about `point` with `radius`.
struct SceneObstacle {
    glm::vec3 point{0.0f};
    float radius = 0.0f;
};

struct SceneArea {
    float x0, y0, x1, y1;
};
struct LoginCameraInput {
    glm::vec3 lo, hi;   // the model's box in the world
    glm::vec3 middle;   // the body's middle: the model root in x/y, the box's middle in z
    SceneArea area;
    float middle_x = -1.0f; // 0..1 of the window where middle stands; <0: the middle of the area; clamped within it,
                            // at least kSceneMiddleEdgeRoom of its width from each edge
    float pitch = kScenePitchDefault; // degrees: how high the camera stands and looks down
    int width, height;
    float min_distance, max_distance;
    float emitter_gap = kSceneEmitterGapDefault; // free space kept around an obstacle's radius
};
struct LoginCamera {
    glm::vec3 position;
    float yaw, pitch, fov_units, distance;
};

// The camera for `in`, kept out of the way of every obstacle sphere: when its place is too close to one, or one stands
// between it and the body in view, max_distance is limited to just before that obstacle and the field of view grows to
// fit the box still. Obstacles at or behind the body do not count.
LoginCamera login_scene_camera(const LoginCameraInput& in, std::span<const SceneObstacle> obstacles = {});

} // namespace hailstone::game
