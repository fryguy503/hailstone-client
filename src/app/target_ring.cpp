// ClientApp: the 3D rings at the personal and raid assist targets' feet (game/target_indicator.h).

#include "app/client_app_internal.h"

#include <algorithm>
#include <cmath>

#include "core/ini_file.h"
#include "app/world_geometry_queries.h"
#include "game/coords.h"
#include "render/vk_util.h"

namespace hailstone::app::client_internal {

std::array<std::uint32_t, 3> ClientApp::raid_assist_ring_targets() const {
    if (!conn_->raid().active) return {};
    auto targets = game::raid_assist_ring_targets(conn_->world(), conn_->leadership().assist_targets);
    for (auto& id : targets)
        if (market_hidden_.contains(id)) id = 0;
    return targets;
}

bool ClientApp::target_rings_shown() const {
    if (!conn_ || !conn_->client_option(game::ClientOption::ShowTargetRing)) return false;
    const auto& world = conn_->world();
    if (world.target_id && world.spawns.contains(world.target_id)) return true;
    return std::ranges::any_of(raid_assist_ring_targets(), [](auto id) { return id != 0; });
}

void ClientApp::make_target_ring_renderer() {
    // Compile before recording starts. The first selection, hover or movement marker then uses the same pipeline.
    try {
        target_ring_renderer_ = display_.make_resource<render::TargetRingRenderer>(shader_dir_);
    } catch (const render::DeviceLost&) {
        throw;
    } catch (const std::exception& e) {
        log::warn("target and movement indicators unavailable: {}", e.what());
    }
}

void ClientApp::add_target_rings(render::TargetRingBatch& batch, double seconds) {
    const double dt = ring_last_seconds_ >= 0.0 ? std::clamp(seconds - ring_last_seconds_, 0.0, 0.25) : 0.0;
    ring_last_seconds_ = seconds;
    if (!conn_ || !conn_->client_option(game::ClientOption::ShowTargetRing)) {
        ring_target_ = 0;
        return;
    }

    const auto& world = conn_->world();
    auto ring_at = [&](const game::Spawn& spawn) {
        render::TargetRing ring;
        const DrawnActors* actors = drawn_actors();
        const bool has_actor = actors && actors->ready_model(spawn);
        ring.radius = game::cap_ring_radius(
            game::target_ring_radius(spawn.heights.avatar_height, spawn.heights.model_scale, has_actor), ring_max_size_);
        const glm::vec3 base = spawn.display_valid ? spawn.display_position : spawn.position;
        ring.feet = base - glm::vec3(0, 0, spawn.heights.avatar_height - spawn.debug_model_rise);
        ring.facing = game::heading_to_yaw(spawn.display_valid ? spawn.display_heading : spawn.heading);
        ring.xray = ring_xray_ ? 0.2f : 0.0f;
        ring.glow = game::target_ring_core_boost(ring_colors_.glow);
        return ring;
    };

    // TargetIndicator_UpdateTargetRing @0x5c5250 selects the con style of the personal target and hides on con 0.
    if (const auto target = world.spawns.find(world.target_id); world.target_id && target != world.spawns.end()) {
        const auto& spawn = target->second;
        if (const auto section = game::target_ring_section(
                game::con_level(spawn, conn_->player_status().level, conn_->pvp_rules()))) {
            auto ring = ring_at(spawn);
            const auto style = game::apply_ring_colors(target_indicator().styles[static_cast<std::size_t>(*section)],
                                                       *section, ring_colors_, game::accessibility());
            if (spawn.id != ring_target_) {
                ring_target_ = spawn.id;
                ring_target_since_ = seconds;
            }
            const bool attacking = conn_->auto_attack();
            ring_spin_ = static_cast<float>(std::fmod(ring_spin_ + game::target_ring_spin_rate(attacking, ring_cues_) * dt,
                                                     static_cast<double>(glm::two_pi<float>())));
            const auto look = game::target_ring_look(ring.radius, seconds, seconds - ring_target_since_, attacking,
                                                     ring_cues_);
            ring.color = glm::vec4(style.red, style.green, style.blue, style.alpha) / 255.0f;
            ring.pattern = style.pattern;
            ring.width = look.width;
            ring.spin = ring_spin_;
            ring.pulse = look.pulse;
            ring.flash = look.flash;
            batch.add(ring);
        }
    }
    if (batch.view().empty()) ring_target_ = 0;

    // RoF2's TargetIndicator_Update @0x5c5650 updates the assist marker separately from the personal selection.
    // Hailstone draws each distinct raid target, with a steady inner band that fits inside the personal con ring.
    for (const auto id : raid_assist_ring_targets()) {
        if (!id) continue;
        auto ring = ring_at(world.spawns.at(id));
        const float width = game::target_ring_width(ring.radius);
        ring.radius -= 4.0f * width;
        ring.width = 0.75f * width;
        ring.color = glm::vec4(0.18f, 0.95f, 1.0f, 0.9f);
        batch.add(ring);
    }
}

bool ClientApp::collect_target_rings(bool in_game, double seconds) {
    frame_rings_ = {};
    if (!(in_game && ui_.visible() && (target_rings_shown() || iso_marker_shown() || (iso() && iso_hover_.shown) ||
                                       pings_.preview || std::ranges::any_of(pings_.state.marks,
                                           [](const auto& mark) { return mark.until != 0; })))) {
        if (in_game && ui_.visible()) {
            ring_target_ = 0;
            ring_last_seconds_ = seconds;
        }
        return false;
    }
    add_target_rings(frame_rings_, seconds);
    add_iso_marker(frame_rings_, seconds);
    add_iso_hover(frame_rings_, seconds);
    add_ping_rings(frame_rings_);
    return !frame_rings_.view().empty();
}

bool ClientApp::ground_paints_rings(render::VkContext& vk) {
    static_assert(render::TargetRingBatch::kCapacity <= render::VkContext::kMaxGroundRings);
    if (!vk.draws_tile_part(render::tile_part::kMergedPasses) || !world_geometry_scene_current()) return false;
    std::array<render::rhi::Ring, render::TargetRingBatch::kCapacity> rings;
    std::size_t count = 0;
    const auto ground = [&](const glm::vec3& at) {
        return world_geometry_surface_floor(
            *world_visual_collision_, animated_objects_ ? &*animated_objects_ : nullptr,
            [this](const glm::vec3& query) { return world_objects_->visual_surface_below(query); }, at);
    };
    for (const auto& ring : frame_rings_.view()) {
        if (!render::ring_on_ground(ring, ground)) return false;
        rings[count++] = render::ring_instance(ring);
    }
    return vk.set_ground_rings({rings.data(), count});
}

void ClientApp::draw_target_ring(const render::FrameInfo& frame, const glm::mat4& view_proj, float far_plane,
                                 bool modern) {
    if (!target_ring_renderer_) return;
    render::TargetRingView view;
    view.view_proj = view_proj;
    view.camera = camera_.position;
    view.forward = camera_.forward();
    view.near_plane = camera_.near_plane;
    view.far_plane = far_plane;
    view.haze = modern ? frame_lighting_.haze : glm::vec4(0.0f);
    target_ring_renderer_->draw(frame, view, frame_rings_);
}

const render::rhi::Rings* ClientApp::portable_target_rings(bool in_game, const glm::mat4& view_proj, float far_plane,
                                                          const glm::vec4& haze, double seconds,
                                                          std::uint32_t world_end, std::uint32_t draw_at) {
    if (!collect_target_rings(in_game, seconds)) return nullptr;
    render::TargetRingView view;
    view.view_proj = view_proj;
    view.camera = camera_.position;
    view.forward = camera_.forward();
    view.near_plane = camera_.near_plane;
    view.far_plane = far_plane;
    view.haze = haze;
    render::fill_rings(view, frame_rings_, world_end, draw_at, portable_rings_);
    return &portable_rings_;
}

const game::TargetIndicatorSettings& ClientApp::target_indicator() const {
    if (!target_indicator_) {
        // TargetIndicator_LoadIni on the first update: the skin's TargetIndicator.ini; this client's skin is its
        // Lua UI, so the default UI's.
        IniFile ini;
        if (auto bytes = game_.read("uifiles/default/TargetIndicator.ini"))
            ini.parse(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
        target_indicator_ = game::TargetIndicatorSettings::parse(ini);
    }
    return *target_indicator_;
}

namespace {
std::string ring_color_key(int section) {
    return std::format("display.target_ring_color.{}", game::kTargetIndicatorSections[static_cast<std::size_t>(section)]);
}
// target_ring_color_<n>, n a con section (0 Trivial .. 6 Deadly).
std::optional<int> ring_color_option(std::string_view name) {
    constexpr std::string_view prefix = "target_ring_color_";
    if (!name.starts_with(prefix) || name.size() != prefix.size() + 1) return std::nullopt;
    int n = name.back() - '0';
    if (n < 0 || n >= game::kTargetRingConSections) return std::nullopt;
    return n;
}
} // namespace

void ClientApp::load_ring_colors() {
    for (int i = 0; i < game::kTargetRingConSections; ++i)
        ring_colors_.rgb[static_cast<std::size_t>(i)] = game::parse_ring_rgb(config_.get_string(ring_color_key(i), ""));
    ring_colors_.opacity = std::clamp(config_.get_int("display.target_ring_opacity", game::kTargetRingOpacityDefault),
                                      game::kTargetRingOpacityMin, game::kTargetRingOpacityMax);
    ring_colors_.glow = std::clamp(config_.get_int("display.target_ring_glow", game::kTargetRingGlowDefault), 0, 100);
    ring_max_size_ = game::clamp_ring_max_size(config_.get_int("display.target_ring_max_size", game::kTargetRingMaxSizeOff));
}

// The Options window's Target Ring rows: a section's colour (0xRRGGBB, the player's or the ini's; set -1 for the
// ini's again), the opacity, the glow and the max size (0 off).
std::optional<int> ClientApp::ring_option(std::string_view name) const {
    if (auto n = ring_color_option(name)) {
        auto i = static_cast<std::size_t>(*n);
        if (ring_colors_.rgb[i]) return static_cast<int>(*ring_colors_.rgb[i]);
        const game::TargetRingStyle& s = target_indicator().styles[i];
        return (s.red << 16) | (s.green << 8) | s.blue;
    }
    if (name == "target_ring_opacity") return ring_colors_.opacity;
    if (name == "target_ring_glow") return ring_colors_.glow;
    if (name == "target_ring_max_size") return ring_max_size_;
    return std::nullopt;
}

bool ClientApp::set_ring_option(std::string_view name, int value) {
    if (auto n = ring_color_option(name)) {
        auto i = static_cast<std::size_t>(*n);
        if (value < 0) {
            ring_colors_.rgb[i].reset();
            config_.erase(ring_color_key(*n));
        } else {
            ring_colors_.rgb[i] = static_cast<std::uint32_t>(value) & 0xffffffu;
            config_.set(ring_color_key(*n), game::format_ring_rgb(*ring_colors_.rgb[i]));
        }
    } else if (name == "target_ring_opacity") {
        ring_colors_.opacity = std::clamp(value, game::kTargetRingOpacityMin, game::kTargetRingOpacityMax);
        config_.set_int("display.target_ring_opacity", ring_colors_.opacity);
    } else if (name == "target_ring_glow") {
        ring_colors_.glow = std::clamp(value, 0, 100);
        config_.set_int("display.target_ring_glow", ring_colors_.glow);
    } else if (name == "target_ring_max_size") {
        ring_max_size_ = game::clamp_ring_max_size(value);
        config_.set_int("display.target_ring_max_size", ring_max_size_);
    } else {
        return false;
    }
    config_.save(config_path_);
    return true;
}

} // namespace hailstone::app::client_internal
