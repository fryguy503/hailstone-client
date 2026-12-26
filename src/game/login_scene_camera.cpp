#include "game/login_scene_camera.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>

#include "game/view_distance.h"

namespace hailstone::game {

namespace {

constexpr float kYaw = std::numbers::pi_v<float>; // 180 degrees: looks along -x
constexpr float kMaxFov = 160.0f;
constexpr double kMinDepth = 1e-6;
constexpr int kBisectSteps = 80;
constexpr int kFovBisectSteps = 60;
constexpr double kSearchLimit = 1e7;

struct CameraBasis {
    glm::dvec3 forward, right, up;
};

struct BoxCorners {
    std::array<double, 8> x, y, z; // relative to the box centre, in camera axes (right, up, forward)
};

struct AreaBounds {
    double ndc_x_lo, ndc_x_hi, ndc_y_lo, ndc_y_hi;
};

struct OffsetBounds {
    double lx = 0.0, ux = 0.0, ly = 0.0, uy = 0.0;
    bool depth_ok = true;
};

CameraBasis camera_basis(float pitch) {
    const glm::vec3 forward_f{std::cos(pitch) * std::cos(kYaw), std::cos(pitch) * std::sin(kYaw), std::sin(pitch)};
    const glm::vec3 right_f = glm::normalize(glm::cross(forward_f, glm::vec3(0.0f, 0.0f, 1.0f)));
    const glm::vec3 up_f = glm::cross(right_f, forward_f);
    return {glm::dvec3{forward_f}, glm::dvec3{right_f}, glm::dvec3{up_f}};
}

// The box's corners about `middle` in camera axes, sideways symmetric: the lateral offset is +-half, the larger of the
// box's two sides from middle, so a weapon on one side makes the camera go further away without moving the body.
BoxCorners box_corners(const LoginCameraInput& in, const CameraBasis& basis, const glm::dvec3& middle) {
    BoxCorners corners;
    double min_x = std::numeric_limits<double>::infinity(), max_x = -std::numeric_limits<double>::infinity();
    for (int i = 0; i < 8; ++i) {
        const glm::dvec3 p{(i & 1) ? in.hi.x : in.lo.x, (i & 2) ? in.hi.y : in.lo.y, (i & 4) ? in.hi.z : in.lo.z};
        const double x = glm::dot(p - middle, basis.right);
        min_x = std::min(min_x, x);
        max_x = std::max(max_x, x);
    }
    const double half = std::max(-min_x, max_x);
    for (int i = 0; i < 8; ++i) {
        const glm::dvec3 p{(i & 1) ? in.hi.x : in.lo.x, (i & 2) ? in.hi.y : in.lo.y, (i & 4) ? in.hi.z : in.lo.z};
        const glm::dvec3 q = p - middle;
        corners.x[static_cast<std::size_t>(i)] = (i & 1) ? half : -half;
        corners.y[static_cast<std::size_t>(i)] = glm::dot(q, basis.up);
        corners.z[static_cast<std::size_t>(i)] = glm::dot(q, basis.forward);
    }
    return corners;
}

// The area's bounds in NDC, sideways only the part symmetric about `middle_x`: the character fits in the area around
// its place, also at place 0.4 or 0.6.
AreaBounds area_bounds(const SceneArea& area, double middle_x) {
    const double left = std::max(static_cast<double>(area.x0), 2.0 * middle_x - area.x1);
    const double right = std::min(static_cast<double>(area.x1), 2.0 * middle_x - area.x0);
    return {2.0 * left - 1.0, 2.0 * right - 1.0, 1.0 - 2.0 * area.y1, 1.0 - 2.0 * area.y0};
}

OffsetBounds offset_bounds(const BoxCorners& corners, const AreaBounds& area, int width, int height, double d,
                           float fov) {
    OffsetBounds b;
    const CameraFov angles = camera_fov(fov, width, height);
    const double tan_x = angles.tan_half_x;
    const double tan_y = angles.tan_half_y;
    double lx = -std::numeric_limits<double>::infinity();
    double ux = std::numeric_limits<double>::infinity();
    double ly = -std::numeric_limits<double>::infinity();
    double uy = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < 8; ++i) {
        const double depth = corners.z[i] + d;
        if (!(depth > kMinDepth)) b.depth_ok = false;
        lx = std::max(lx, corners.x[i] - area.ndc_x_hi * tan_x * depth);
        ux = std::min(ux, corners.x[i] - area.ndc_x_lo * tan_x * depth);
        ly = std::max(ly, corners.y[i] - area.ndc_y_hi * tan_y * depth);
        uy = std::min(uy, corners.y[i] - area.ndc_y_lo * tan_y * depth);
    }
    b.lx = lx;
    b.ux = ux;
    b.ly = ly;
    b.uy = uy;
    return b;
}

// The camera's sideways offset for the body's middle at middle_x of the window.
double middle_offset(double middle_x, int width, int height, float fov, double distance) {
    const CameraFov angles = camera_fov(fov, width, height);
    return -(2.0 * middle_x - 1.0) * angles.tan_half_x * distance;
}

bool fits(const OffsetBounds& b, double ox) { return b.depth_ok && b.lx <= ox && ox <= b.ux && b.ly <= b.uy; }

double fitting_distance(const BoxCorners& corners, const AreaBounds& area, double middle_x, int width, int height,
                        double max_distance, double min_distance, float fov = kStockFovUnits) {
    const auto fits_at = [&](double d) {
        return fits(offset_bounds(corners, area, width, height, d, fov),
                    middle_offset(middle_x, width, height, fov, d));
    };
    double hi = std::max({1.0, max_distance, min_distance});
    while (!fits_at(hi) && hi < kSearchLimit) hi *= 2.0;
    if (fits_at(0.0)) return 0.0;
    double lo = 0.0;
    for (int i = 0; i < kBisectSteps; ++i) {
        const double mid = (lo + hi) * 0.5;
        if (fits_at(mid)) hi = mid;
        else lo = mid;
    }
    return hi;
}

float smallest_fitting_fov(const BoxCorners& corners, const AreaBounds& area, double middle_x, int width, int height,
                           double distance) {
    const auto fits_at = [&](double fov) {
        const auto f = static_cast<float>(fov);
        return fits(offset_bounds(corners, area, width, height, distance, f),
                    middle_offset(middle_x, width, height, f, distance));
    };
    if (!fits_at(kMaxFov)) return kMaxFov;
    double lo = static_cast<double>(kStockFovUnits);
    double hi = static_cast<double>(kMaxFov);
    for (int i = 0; i < kFovBisectSteps; ++i) {
        const double mid = (lo + hi) * 0.5;
        if (fits_at(mid)) hi = mid;
        else lo = mid;
    }
    return static_cast<float>(hi);
}

struct CameraGeometry {
    float pitch = 0.0f;
    CameraBasis basis;
    double middle_x = 0.5;
    BoxCorners corners;
    AreaBounds area;
};

CameraGeometry geometry_for(const LoginCameraInput& in) {
    CameraGeometry geom;
    const float pitch_deg = std::isfinite(in.pitch) ? std::clamp(in.pitch, kScenePitchMin, kScenePitchMax)
                                                    : kScenePitchDefault;
    geom.pitch = pitch_deg * std::numbers::pi_v<float> / 180.0f;
    geom.basis = camera_basis(geom.pitch);
    const double area_mid = (static_cast<double>(in.area.x0) + in.area.x1) * 0.5;
    const double area_width = static_cast<double>(in.area.x1) - in.area.x0;
    const double edge_room = static_cast<double>(kSceneMiddleEdgeRoom) * area_width;
    double middle_x = std::isfinite(in.middle_x) && in.middle_x >= 0.0f ? static_cast<double>(in.middle_x) : area_mid;
    geom.middle_x = std::clamp(middle_x, static_cast<double>(in.area.x0) + edge_room,
                               static_cast<double>(in.area.x1) - edge_room);
    const glm::dvec3 center{in.middle};
    geom.corners = box_corners(in, geom.basis, center);
    geom.area = area_bounds(in.area, geom.middle_x);
    return geom;
}

LoginCamera compute_camera(const LoginCameraInput& in, const CameraGeometry& geom, double max_distance) {
    const glm::dvec3 center{in.middle};
    const double fitting = fitting_distance(geom.corners, geom.area, geom.middle_x, in.width, in.height, max_distance,
                                            in.min_distance);
    float fov = kStockFovUnits;
    double distance = 0.0;
    if (fitting > max_distance) {
        distance = max_distance;
        fov = smallest_fitting_fov(geom.corners, geom.area, geom.middle_x, in.width, in.height, distance);
    } else {
        distance = std::max(fitting, std::min(static_cast<double>(in.min_distance), max_distance));
    }
    const OffsetBounds final = offset_bounds(geom.corners, geom.area, in.width, in.height, distance, fov);
    double ox = 0.0;
    double oy = 0.0;
    if (final.depth_ok) {
        // Sideways: the body's middle at middle_x of the window; the box is symmetric about it and fits the area.
        ox = middle_offset(geom.middle_x, in.width, in.height, fov, distance);
        oy = (final.ly + final.uy) * 0.5;
    }
    const glm::dvec3 position = center + geom.basis.right * ox + geom.basis.up * oy - geom.basis.forward * distance;
    LoginCamera out;
    out.position =
        glm::vec3(static_cast<float>(position.x), static_cast<float>(position.y), static_cast<float>(position.z));
    out.yaw = kYaw;
    out.pitch = geom.pitch;
    out.fov_units = fov;
    out.distance = static_cast<float>(distance);
    return out;
}

// The smallest max_distance cap among the obstacles in the camera's way, if any: each limits the camera to just before
// its sphere (along the approach from the body) when it is near the sight line to the body or right in front of the
// lens within the image. Obstacles that would push the camera below the distance at which the box fits at kMaxFov are
// left out, so fitting the model wins. nullopt when nothing blocks.
std::optional<double> blocking_cap(const LoginCameraInput& in, const CameraGeometry& geom, const LoginCamera& camera,
                                   std::span<const SceneObstacle> obstacles, double gap, double min_fit) {
    const glm::dvec3 middle{in.middle};
    const glm::dvec3 toward_camera = -geom.basis.forward;
    const glm::dvec3 eye{camera.position};
    const glm::dvec3 sight = middle - eye;
    const double sight_len2 = glm::dot(sight, sight);
    const CameraFov angles = camera_fov(camera.fov_units, in.width, in.height);
    std::optional<double> out;
    for (const SceneObstacle& o : obstacles) {
        if (!std::isfinite(o.point.x) || !std::isfinite(o.point.y) || !std::isfinite(o.point.z) ||
            !std::isfinite(o.radius))
            continue;
        const double r = std::max(0.0, static_cast<double>(o.radius)) + gap;
        const glm::dvec3 p{o.point};
        const double t = glm::dot(p - middle, toward_camera);
        if (t <= r) continue; // at or behind the body
        double u = 0.0;
        if (sight_len2 > 0.0) u = std::clamp(glm::dot(p - eye, sight) / sight_len2, 0.0, 1.0);
        const glm::dvec3 closest = eye + sight * u;
        const bool near_sight = glm::length(p - closest) <= r;
        const glm::dvec3 rel = p - eye;
        const double depth = glm::dot(rel, geom.basis.forward);
        const double side = glm::dot(rel, geom.basis.right);
        const double up = glm::dot(rel, geom.basis.up);
        const double plane_depth = std::max(0.0, depth);
        const bool near_lens = depth + r > 0.0 && depth - r <= kSceneObstacleNear &&
                               std::abs(side) <= angles.tan_half_x * plane_depth + r &&
                               std::abs(up) <= angles.tan_half_y * plane_depth + r;
        if (!near_sight && !near_lens) continue;
        const double cap = t - r;
        if (cap < min_fit - 1e-6) continue; // fitting the model wins over coming closer than the field of view allows
        if (!out || cap < *out) out = cap;
    }
    return out;
}

} // namespace

LoginCamera login_scene_camera(const LoginCameraInput& in, std::span<const SceneObstacle> obstacles) {
    const float gap = std::isfinite(in.emitter_gap)
                          ? std::clamp(in.emitter_gap, kSceneEmitterGapMin, kSceneEmitterGapMax)
                          : kSceneEmitterGapDefault;
    const CameraGeometry geom = geometry_for(in);
    double max_distance = static_cast<double>(in.max_distance);
    LoginCamera out = compute_camera(in, geom, max_distance);
    if (obstacles.empty()) return out;
    const double min_fit = fitting_distance(geom.corners, geom.area, geom.middle_x, in.width, in.height,
                                            in.max_distance, in.min_distance, kMaxFov);
    for (std::size_t pass = 0; pass <= obstacles.size(); ++pass) {
        const std::optional<double> cap = blocking_cap(in, geom, out, obstacles, gap, min_fit);
        if (!cap || *cap >= max_distance - 1e-6) break;
        max_distance = *cap;
        out = compute_camera(in, geom, max_distance);
    }
    return out;
}

} // namespace hailstone::game
