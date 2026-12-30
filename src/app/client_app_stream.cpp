#include "app/client_app_internal.h"

#include "core/ui_revision.h"

namespace hailstone::app::client_internal {

void ClientApp::stop_stream_output(std::string_view problem) {
    stream_session_.update({});
    stream_window_.close();
    set_video_option("streamer_mode", 0);
    core::ui_revision::bump(core::ui_revision::Source::Ui);
    if (problem.empty()) return;
    const std::string message = std::format("Streamer Mode stopped. {}", problem);
    log::warn("{}", message);
    if (screen_ == Screen::Login) login_view_.status = {message, true};
    else game_view_.chat.add(ui::ChatChannel::Error, message);
}

void ClientApp::blank_stream_output() {
    if (stream_session_.update({}) && !stream_window_.blank()) stream_window_.close();
}

void ClientApp::update_stream_output(bool in_world, bool pre_game, bool minimized) {
    if (!stream_options_.enabled) {
        stream_session_.update({});
        stream_window_.close();
        return;
    }
    if (stream_window_.is_open() && stream_window_.close_requested()) {
        stop_stream_output({});
        return;
    }
    const bool opening = !stream_window_.is_open();
    const auto size = render::stream_extent(display_.swapchain_extent(), stream_options_.resolution);
    if (size.width && size.height &&
        !stream_window_.open(static_cast<int>(size.width), static_cast<int>(size.height))) {
        stop_stream_output("Could not open or resize Hailstone Stream Output.");
        return;
    }
    if (!stream_window_.is_open()) return; // no swapchain yet
    if (opening)
        log::info("Streamer Mode: opened Hailstone Stream Output (Vulkan, {}x{}, up to {} FPS)",
                  size.width, size.height, stream_options_.fps);
    // The loading screen can cover an otherwise playable scene. Do not even register a readback for it.
    const bool current = conn_ && conn_->state() == net::ConnectionState::InZone &&
        world_scene_.matches(conn_.get(), world_epoch_, conn_->zone_id(), conn_->zone_instance(),
                             conn_->world().zone_short_name);
    const bool clear = stream_session_.update({in_world, pre_game, zone_settling(), minimized || stream_window_.minimized(),
                                               current ? world_epoch_ : 0, stream_options_.vitals, stream_options_.resolution});
    if (clear || (!stream_session_.epoch() && stream_window_.needs_repaint())) {
        if (!stream_window_.blank()) stop_stream_output("Could not clear the output window.");
    } else if (!stream_window_.pump()) {
        stop_stream_output("Could not display a stream frame.");
    }
}

void ClientApp::record_stream_output(const render::FrameTarget& target, Clock::time_point tick) {
    if (!display_.stream_supported(stream_options_.resolution)) {
        stop_stream_output("Use Vulkan with Frame Generation off, a copyable 8-bit display and GPU scaling support.");
        return;
    }
    // Only a completed pre-overlay copy reaches this window. Never use the finished game frame as a fallback.
    bool shown = true;
    const bool capture = stream_session_.capture_due(tick, stream_options_.fps, stream_window_.can_capture());
    const bool accepted = display_.stream_frame(target, capture, stream_session_.epoch(),
        [this, &shown](std::span<const std::byte> pixels, std::uint32_t width, std::uint32_t height, bool bgra,
                       std::uint64_t epoch) {
            if (epoch != stream_session_.epoch() || !stream_window_.can_capture()) return;
            std::array<int, 3> bars{-1, -1, -1};
            if (stream_session_.show_vitals() && conn_) {
                const auto hp = conn_->own_hp();
                const auto& player = conn_->player_status();
                bars = {stream_percent(hp.cur, hp.max), stream_percent(player.mana, player.max_mana),
                        stream_percent(player.endurance, player.max_endurance)};
            }
            shown = stream_window_.present(pixels, static_cast<int>(width), static_cast<int>(height), bgra, bars);
        }, stream_options_.resolution);
    if (!accepted || !shown) stop_stream_output("Could not copy the world to the output window.");
}

} // namespace hailstone::app::client_internal
