#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/culling.h"
#include "render/clouds.h"
#include "render/rhi.h"
#include "render/shadows.h"
#include "render/zone_fog.h"

namespace hailstone::render {
struct FlyCamera;
struct SceneOptions;
struct SceneLighting;
struct Daylight;
struct ColorGrade;
struct HorizonSkyline;
struct HorizonBuild;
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
    bool edge_fog = false; // the fog past the zone's edge (outdoors, in the open air), where set_land gave a field
};

// Both the client and offline viewer submit the same immutable pass list. The
// storage is reused until the next frame. Append display-space UI afterwards.
class PortableEffects {
public:
    PortableEffects() { shadow_cache_.set_enabled(false); }
    void set_zone_post_effects(const std::array<float, 6>& levels, std::uint32_t tint);
    // The land round the zone (PortableZone::horizon_build; null: none), whose field the fog past the zone's edge lies
    // in (render/zone_fog.h). Each frame before compose: the field is made again only when the land is another.
    void set_land(const std::shared_ptr<const HorizonBuild>& land);
    // What stands in a kept cascade's view (render/shadows.h ShadowCasters): `motion` Busy when a caster there moves
    // this frame (a character, a swaying plant, an animated object), `still` a number that changes when what stands
    // there does (the placed objects, render/object_plan.h object_shadow_hash). After the characters are posed and the
    // objects placed, as the Vulkan renderer's SunShadows asks.
    using CasterQuery = std::function<ShadowCasters(const Frustum& view)>;
    // Before compose: keep the cascades between frames as the Vulkan renderer does (render/shadows.h
    // ShadowCascadeCache), for a module that keeps its atlas (Renderer::keeps_shadows). A kept cascade gets no casters
    // and no shadow view; rhi::Effects::shadow_keep names it. `contents`: what the atlas shows (the zone and
    // Renderer::shadow_epoch); a change draws every cascade. `casters`: what stands in each kept view, called during
    // compose only; without it every cascade counts as busy (drawn every kShadowCascadeInterval frames), and so does
    // every cascade on a frame whose posed instances (compose's draws past first_instance) include a solid one, whose
    // bounds compose does not know. A cascade whose objects changed counts as busy for kShadowSettleFrames. Off until
    // asked.
    void keep_shadows(bool on, std::uint64_t contents, CasterQuery casters = {});
    // An animated cut-out among the casters shows its next frame (PortableZone::set_shadow_time): every cascade is
    // drawn afresh next time.
    void redraw_shadows() { shadow_cache_.invalidate(); }
    // The posed instances (props, characters) begin at first_instance; the shadow
    // and reflection passes draw them again from their own viewpoints. Include the CPU path's
    // faded_casters (PortableActors): no other copy of their unfaded draws is present in the scene.
    const rhi::Effects* compose(std::vector<rhi::Draw>& scene, PortableZone& zone,
                                std::size_t first_instance, const FlyCamera& camera,
                                const glm::mat4& projection, int width, int height, double seconds,
                                const SceneOptions& options, const SceneLighting& light,
                                const ColorGrade& grade, const Daylight& sky, float storm,
                                PortableSkyFrame atmosphere = {}, bool actor_casters = false,
                                std::span<const rhi::Draw> faded_casters = {});
    // After compose: where it put the scene draw that was at `index` (Frame::count past the last), and where the
    // blended draws begin, after every solid one. The target rings' indices (rhi::Rings) follow the draws this way.
    std::uint32_t composed_index(std::size_t index) const {
        return index < order_.size() ? order_[index] : static_cast<std::uint32_t>(order_.size() + prefix());
    }
    std::uint32_t blended_begin() const { return blended_begin_; }
    // After compose: the scene's side in pixels for `n` of the view at this frame's render scale, rounded as the
    // module rounds it (d3d12 post_plan). The shaders' screen terms (render::set_screen) take this size, as Vulkan's
    // take its scaled scene extent: gl_FragCoord counts the scene's pixels.
    std::uint32_t scene_pixels(std::uint32_t n) const {
        return std::max(1u, static_cast<std::uint32_t>(static_cast<float>(n) * effects_.render_scale + 0.5f));
    }
    // After compose: where something drawn before the scene draw at `index` goes among the solid draws (after the
    // solid ones before it): the characters' opaque parts (rhi::Actors::opaque_at).
    std::uint32_t composed_before(std::size_t index) const;
    // After compose: the sun's cascades as this frame's shadow atlas holds them, for the shaders written for the
    // Vulkan renderer's array of maps (the flora's blade_shadow, render/portable_flora.h): each cascade's matrix lands
    // in its quarter of the atlas (q.xy * 0.5 + 0.5 its place there; conventional depth). None (shadow_params.x 0)
    // when no shadow was drawn.
    void atlas_shadows(SceneLighting& lighting) const;
    // After compose: the sun's cascades as the characters (rhi::ActorCascade) are drawn into the atlas, as the zone's
    // casters are: `view_proj` the cascade's matrix moved into its quarter, `cull` the cascade's own (what can reach
    // it), the scissor in atlas pixels. None when no shadow is drawn. `actor_casters` (compose) asks for the atlas
    // even when the draws cast nothing into it: the characters' and a zone the module draws (rhi::Zone) cast there.
    // A kept cascade (keep_shadows) has none, so `cascade` names the cascade each is (its layer, 0..3).
    struct ShadowView {
        glm::mat4 view_proj{1.0f}, cull{1.0f};
        std::uint32_t x = 0, y = 0, width = 0, height = 0;
        std::uint32_t cascade = 0;
    };
    std::span<const ShadowView> shadow_views() const {
        return atlas_shadows_ ? std::span<const ShadowView>(shadow_views_.data(), shadow_view_count_)
                              : std::span<const ShadowView>{};
    }
    // After compose: the reflection's view and the water's height, when the water reflects this frame (with or without
    // reflected draws: the characters and a zone the module draws reflect into it too).
    struct MirrorView {
        glm::mat4 view_proj{1.0f};
        float height = 0.0f;
    };
    const std::optional<MirrorView>& mirror_view() const { return mirror_view_; }
    // After compose: the zone lights' shadow map this frame (rhi::Effects::lamp_size, render/lamp_shadow_plan.h), 0
    // none, and the copies of caches into live cubes (rhi::Effects::lamp_copies; past kMaxLampCopies left out).
    void set_lamp_map(std::uint32_t size, std::uint32_t cubes, std::span<const rhi::LampCopy> copies = {}) {
        effects_.lamp_size = size;
        effects_.lamp_cubes = cubes;
        effects_.lamp_copy_count = 0;
        for (const auto& copy : copies)
            if (effects_.lamp_copy_count < rhi::Effects::kMaxLampCopies)
                effects_.lamp_copies[effects_.lamp_copy_count++] = copy;
    }

    // After compose: what the zone in play no longer needs (rhi::Effects::let_go, render/sun_shadow_need.h
    // module_let_go).
    void set_let_go(std::uint32_t let_go) { effects_.let_go = let_go; }
    // Before compose: whether the camera lets the clouds be marched only where sky shows (not the isometric camera's,
    // as Vulkan's frame: render::cloud_mask_usable), rhi::CloudParams::extent's w with the scene's options.
    void set_cloud_mask(bool allowed) { cloud_mask_allowed_ = allowed; }
    // The largest sun atlas the module takes (render::Renderer::shadow_atlas_max), before compose: a cascade is
    // SceneOptions::shadow_size a side as Vulkan's (256 to 8192), at most half of it. 4096 until set.
    void set_atlas_max(std::uint32_t most) { atlas_max_ = std::max(most, 512u); }
    // A cascade's side in the atlas for `shadow_size` (0: none), and the atlas's (two a side).
    std::uint32_t atlas_tile(std::uint32_t shadow_size) const {
        if (!shadow_size) return 0;
        return std::min(std::clamp(shadow_size, 256u, 8192u), atlas_max_ / 2);
    }
    // After compose: what the module makes ahead (rhi::Effects::warm, render/sun_shadow_need.h module_warm), the sun's
    // atlas at the size compose gives it (atlas_tile's two a side), none without it.
    void set_warm(std::uint32_t warm, std::uint32_t shadow_size) {
        const std::uint32_t atlas = 2 * atlas_tile(shadow_size);
        if (!atlas) warm &= ~rhi::kWarmSunAtlas;
        effects_.warm = warm;
        effects_.warm_shadow_size = (warm & rhi::kWarmSunAtlas) ? atlas : 0u;
    }

private:
    void prepare_sky(const PortableSkyFrame& frame, const PortableZone& zone, const FlyCamera& camera,
                     int width, int height, double seconds, bool shade, bool mask, const glm::vec3& haze,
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
    bool cloud_mask_allowed_ = true;
    std::shared_ptr<const HorizonBuild> land_; // zone_fog_field_'s
    ZoneFogField zone_fog_field_;
    ZoneFogShape zone_fog_shape_;
    rhi::ZoneFog zone_fog_;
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
    std::array<ShadowView, kShadowCascades> shadow_views_{};
    std::size_t shadow_view_count_ = 0;
    std::uint32_t atlas_max_ = 4096; // set_atlas_max
    ShadowCascadeCache shadow_cache_;   // the far cascades kept between frames (keep_shadows)
    std::uint64_t shadow_contents_ = 0; // keep_shadows' contents, with the zone compose is given
    CasterQuery shadow_casters_;         // keep_shadows' casters
    std::array<ShadowSettle, kShadowCascades> shadow_settle_{}; // the placed objects in each kept view
    double shadow_seconds_ = -1.0; // compose's clock at its last sun shadow: the frame's seconds, for the sway pace
    std::optional<MirrorView> mirror_view_;
    std::uint32_t blended_begin_ = 0;
    std::uint32_t prefix() const { return effects_.shadow_count + effects_.reflection_count; }
};

} // namespace hailstone::render
