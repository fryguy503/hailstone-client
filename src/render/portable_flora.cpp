#include "render/portable_flora.h"

#include <algorithm>
#include <cstring>
#include <span>

#include <glm/gtc/type_ptr.hpp>

#include "assets/texture.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "render/renderer.h"

namespace hailstone::render {

static_assert(rhi::Flora::kMaxDraws >= 1 + kLawnStepCount, "the pictured plants and the lawn's");

PortableFlora::PortableFlora(Renderer& renderer, const assets::Zone& zone)
    : renderer_(renderer), zone_(zone), selection_(zone) {
    if (zone_.flora.empty()) return;
    const std::uint32_t white = 0xffffffffu;
    textures_.push_back(renderer_.texture(1, 1, std::as_bytes(std::span(&white, 1))));
    selection_.set_definition_slots(FloraSelection::texture_slots(
        zone_, rhi::Flora::kMaxTextures, [&](const assets::Image& image) {
            const assets::Image rgba = image.format == assets::PixelFormat::RGBA8 ? image : assets::to_rgba8(image);
            textures_.push_back(renderer_.material_texture(rgba.width, rgba.height, rgba.mips.front()));
        }));
}

PortableFlora::~PortableFlora() {
    for (auto texture : textures_) renderer_.release(texture);
}

void PortableFlora::wait_idle() { selection_.wait_idle(); }

void PortableFlora::prewarm(const glm::mat4& view_proj, const glm::vec3& camera) {
    if (zone_.flora.empty() || !zone_.flora.grower) return;
    if (plants_.size() != FloraSelection::kMaxPlants) plants_.resize(FloraSelection::kMaxPlants);
    // Each selection queues the next few tiles nearest first; take them until none is left growing.
    for (;;) {
        selection_.select(view_proj, camera, false, true, plants_, false);
        if (!selection_.growing()) break;
        selection_.wait_idle();
    }
}

const rhi::Flora* PortableFlora::build(const glm::mat4& view_proj, const glm::vec3& camera, double seconds,
                                       const SceneLighting& lighting, bool modern, bool materials) {
    const auto draw_at = flora_.draw_at;
    flora_ = {};
    flora_.draw_at = draw_at;
    stats_ = {};
    if (zone_.flora.empty() || textures_.empty()) return nullptr;
    if (plants_.size() != FloraSelection::kMaxPlants) plants_.resize(FloraSelection::kMaxPlants);
    // The same plants as the Vulkan renderer's (FloraRenderer::draw), with no motion of their own (no motion target).
    const auto picked = selection_.select(view_proj, camera, materials, zone_.flora.grower != nullptr, plants_);
    const bool same_eye = glm::vec3(lighting.camera) == camera;
    if (!hide_covered_ || !selection_.counting()) tested_ = {};
    if (selection_.counting()) stats_ = selection_.stats(picked, same_eye, tested_);
    if (!picked.total) return nullptr;
    flora_.hide_covered = hide_covered_ ? 1u : 0u;
    flora_.counts = hide_covered_ && selection_.counting() ? &tested_ : nullptr;
    lighting_ = lighting;
    frame_ = selection_.frame(lighting_, modern, 0);
    const FloraPush push = selection_.push(view_proj, seconds, seconds);
    static_assert(sizeof(push) == sizeof(flora_.push));
    static_assert(sizeof(SceneLighting) <= 16384); // the OpenGL module reads it as a uniform block
    std::memcpy(flora_.push, &push, sizeof(push));
    flora_.lighting = &lighting_;
    flora_.lighting_bytes = sizeof(lighting_);
    flora_.frame = &frame_;
    flora_.frame_bytes = sizeof(frame_);
    flora_.coverage = materials ? 1u : 0u; // the module's sample count (FloraFrame::params.y)
    flora_.plants = plants_.data();
    flora_.plant_count = picked.total;
    flora_.texture_count = static_cast<std::uint32_t>(std::min<std::size_t>(textures_.size(), rhi::Flora::kMaxTextures));
    std::copy_n(textures_.begin(), flora_.texture_count, flora_.textures);
    if (picked.plants) flora_.draws[flora_.draw_count++] = {0, 12, 0, picked.plants, {}};
    const auto corners = lawn_tuft_corners();
    flora_.corners = corners.data();
    flora_.corner_count = static_cast<std::uint32_t>(corners.size());
    for (std::size_t k = 0; k < kLawnStepCount; ++k) {
        if (!picked.lawn_count[k]) continue;
        const LawnLod lod = selection_.lawn_draw_of(k, same_eye);
        auto& d = flora_.draws[flora_.draw_count++];
        d = {1, lod.vertices(), picked.lawn_first[k], picked.lawn_count[k], {}};
        const glm::vec4 push_lod = FloraSelection::lawn_push_lod(lod, selection_.blade_width());
        std::memcpy(d.lod, &push_lod, sizeof(d.lod));
        d.indexed = lod.shares_corners() ? 1u : 0u;
        d.wide = selection_.lawn_widest();
        d.number = static_cast<std::uint32_t>(k);
    }
    return &flora_;
}

} // namespace hailstone::render
