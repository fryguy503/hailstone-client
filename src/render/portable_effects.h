#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/culling.h"
#include "render/clouds.h"
#include "render/rhi.h"

namespace hailstone::render {
struct FlyCamera;
struct SceneOptions;
struct SceneLighting;
struct Daylight;
struct ColorGrade;
struct HorizonSkyline;
class PortableZone;

// An index of zero means the sky is hidden, painted or absent. The cloud
// march has its own switch independent of ground shadows and temporal AA.
struct PortableSkyFrame {
    int index = 0;
    bool volumetric_clouds = false;
    float hour = 12.0f, aurora = 0, flash = 0;
    float far_plane = 0, haze_length = 0;
    const HorizonSkyline* skyline = nullptr;
    bool shafts = false;
};

// Both the client and offline viewer submit the same immutable pass list. The
// storage is reused until the next frame. Append display-space UI afterwards.
class PortableEffects {
public:
    void set_zone_post_effects(const std::array<float, 6>& levels, std::uint32_t tint);
    // Foliage is the first group at first_instance. Draws beyond the supplied
    // bounds are never culled on the basis of another instance's mesh.
    const rhi::Effects* compose(std::vector<rhi::Draw>& scene, PortableZone& zone,
                                std::size_t first_instance, const FlyCamera& camera,
                                const glm::mat4& projection, int width, int height, double seconds,
                                const SceneOptions& options, const SceneLighting& light,
                                const ColorGrade& grade, const Daylight& sky, float storm,
                                std::span<const Box> foliage_bounds = {}, PortableSkyFrame atmosphere = {});

private:
    void prepare_sky(const PortableSkyFrame& frame, const PortableZone& zone, const FlyCamera& camera,
                     int width, int height, double seconds, bool shade, const glm::vec3& haze,
                     const Daylight& sky, float storm);

    struct CloudHistory {
        const PortableZone* zone = nullptr;
        int index = 0;
        double seconds = -1;
        std::uint64_t frame = 0;
        glm::uvec2 extent{0u};
        glm::mat4 view{1.0f}, sky_vp{1.0f};
        CloudHistoryKey key;
    } clouds_;
    float skyline_[788 * 4]{};
    glm::uvec4 zone_effects_{0};
    rhi::Effects effects_;
    glm::mat4 previous_view_{1.0f}, previous_projection_{1.0f};
    const PortableZone* previous_zone_ = nullptr;
    std::uint64_t phase_ = 0;
    std::vector<rhi::Draw> passes_;
};

} // namespace hailstone::render
