#include "render/particle_geometry.h"

#include <cmath>

#include "game/particles.h"
#include "game/sine_table.h"
#include "render/culling.h"

namespace hailstone::render {

bool particle_corners(const game::Particle& p, std::uint32_t billboard, const glm::vec3& right, const glm::vec3& up,
                      std::array<glm::vec3, 4>& corners) {
    if (p.hidden) return false;
    const float c = game::cmath_cos(p.rotation), sn = game::cmath_sin(p.rotation);
    const glm::vec3& at = p.position;
    if (billboard == 1) {
        // A streak along the particle's axis (0x10074b48, corners 0x100750d2): its ends half its length either side,
        // widened on the screen's x only by the half width x (dy cos + dx sin) / the streak's screen length.
        const glm::vec3 half = p.axis * (0.5f * p.length);
        const float ar = glm::dot(p.axis, right), au = glm::dot(p.axis, up);
        const float len = std::sqrt(ar * ar + au * au) * std::max(p.ramp_width, 1e-3f);
        if (!(len > 1e-6f)) return false;
        const float hw = 0.5f * p.width * p.size_factor * p.ramp_height;
        const glm::vec3 o = right * (hw * (-au * c + ar * sn) / len);
        corners = {at + half - o, at + half + o, at - half + o, at - half - o};
        return true;
    }
    const float hw = 0.5f * p.width * p.size_factor * p.ramp_width, hh = 0.5f * p.height * p.size_factor * p.ramp_height;
    glm::vec3 ax, ay; // half extents towards the texture's right and top
    if (billboard == game::kWorldBasisBillboard) {
        const float across = glm::length(p.axes[0]), forward = glm::length(p.axes[1]);
        if (!(across > 1e-6f) || !(forward > 1e-6f) || !std::isfinite(across) || !std::isfinite(forward)) return false;
        ax = p.axes[0] * (hw / across);
        ay = p.axes[1] * (hh / forward);
    } else if (billboard == game::kTrailStrandBillboard || billboard == game::kTailBillboard) {
        const float forward = glm::length(p.axes[1]);
        if (!(forward > 1e-6f) || !std::isfinite(forward)) return false;
        const glm::vec3 tangent = p.axes[1] / forward;
        const glm::vec3 across = glm::cross(tangent, glm::cross(up, right));
        const float width = glm::length(across);
        if (!(width > 1e-6f) || !std::isfinite(width)) return false;
        ax = across * (hw / width);
        ay = tangent * hh;
    } else if (billboard == 2) {
        // Flat on the world's horizontal plane, turned by the rotation (0x10074d6b..0x100750cd).
        ay = glm::vec3(c, sn, 0.0f) * hh;
        ax = glm::vec3(sn, -c, 0.0f) * hw;
    } else {
        // Facing the camera; the rotation turns it clockwise on the screen (0x100751d8).
        ax = (right * c - up * sn) * hw;
        ay = (right * sn + up * c) * hh;
    }
    corners = {at - ax + ay, at + ax + ay, at + ax - ay, at - ax - ay};
    return true;
}

bool particle_in_view(const Frustum& view, const glm::vec3& position, float width, float height, float size_factor) {
    // The quad's corners lie within half its diagonal of its centre, however it turns or stands.
    float half = 0.5f * std::sqrt(width * width + height * height) * std::abs(size_factor);
    return box_in_frustum(view, sphere_box(position, half));
}

} // namespace hailstone::render
