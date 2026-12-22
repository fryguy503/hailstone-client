#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/culling.h"
#include "render/clouds.h"
#include "render/rhi.h"
#include "render/shadows.h"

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
    // The posed instances (props, characters) begin at first_instance; the shadow
    // and reflection passes draw them again from their own viewpoints.
    const rhi::Effects* compose(std::vector<rhi::Draw>& scene, PortableZone& zone,
                                std::size_t first_instance, const FlyCamera& camera,
                                const glm::mat4& projection, int width, int height, double seconds,
                                const SceneOptions& options, const SceneLighting& light,
                                const ColorGrade& grade, const Daylight& sky, float storm,
                                PortableSkyFrame atmosphere = {});
    // After compose: where it put the scene draw that was at `index` (Frame::count past the last), and where the
    // blended draws begin, after every solid one. The target rings' indices (rhi::Rings) follow the draws this way.
    std::uint32_t composed_index(std::size_t index) const {
        return index < order_.size() ? order_[index] : static_cast<std::uint32_t>(order_.size() + prefix());
    }
    std::uint32_t blended_begin() const { return blended_begin_; }
    // After compose: the sun's cascades as this frame's shadow atlas holds them, for the shaders written for the
    // Vulkan renderer's array of maps (the flora's blade_shadow, render/portable_flora.h): each cascade's matrix lands
    // in its quarter of the atlas (q.xy * 0.5 + 0.5 its place there; conventional depth). None (shadow_params.x 0)
    // when no shadow was drawn.
    void atlas_shadows(SceneLighting& lighting) const;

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
    std::vector<std::uint32_t> order_; // compose's: each scene draw's new index, by its old one
    struct AtlasShadows {
        ShadowCascades cascades;
        std::uint32_t tile = 0;
        glm::vec3 camera{0.0f}, forward{0.0f};
    };
    std::optional<AtlasShadows> atlas_shadows_; // compose's, when it drew the sun's shadow
    std::uint32_t blended_begin_ = 0;
    std::uint32_t prefix() const { return effects_.shadow_count + effects_.reflection_count; }
};

} // namespace hailstone::render
