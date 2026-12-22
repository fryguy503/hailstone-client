#include "app/client_app_internal.h"

namespace hailstone::app::client_internal {
namespace {

std::uint64_t bubble_time(Clock::time_point now) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
}

std::optional<ChatBubbleChannel> bubble_channel(net::ChatEvent::Kind kind) {
    using K = net::ChatEvent::Kind;
    switch (kind) {
    case K::Say: return ChatBubbleChannel::Say;
    case K::Group: return ChatBubbleChannel::Group;
    case K::Guild: return ChatBubbleChannel::Guild;
    case K::Raid: return ChatBubbleChannel::Raid;
    case K::Shout: return ChatBubbleChannel::Shout;
    case K::Tell: return ChatBubbleChannel::Tell;
    case K::Emote: return ChatBubbleChannel::Emote;
    case K::OOC: return ChatBubbleChannel::Ooc;
    default: return {};
    }
}

bool channel_selected(const ChatBubbleOptions& options, ChatBubbleChannel channel) {
    switch (channel) {
    case ChatBubbleChannel::Say: return options.channel_say;
    case ChatBubbleChannel::Group: return options.channel_group;
    case ChatBubbleChannel::Guild: return options.channel_guild;
    case ChatBubbleChannel::Raid: return options.channel_raid;
    case ChatBubbleChannel::Shout: return options.channel_shout;
    case ChatBubbleChannel::Tell: return options.channel_tell;
    case ChatBubbleChannel::Emote: return options.channel_emote;
    case ChatBubbleChannel::Ooc: return options.channel_ooc;
    }
    return false;
}

} // namespace

void ClientApp::receive_chat_bubble(const net::ChatEvent& event) {
    const auto& options = ui_host_.chat_bubble_settings.options();
    if (!options.enabled || !event.speech.speaker || !conn_->in_zone() || screen_ != Screen::InGame ||
        (options.combat && conn_->in_combat())) return;
    const auto channel = bubble_channel(event.speech.channel);
    if (!channel || !channel_selected(options, *channel)) return;
    const auto& world = conn_->world();
    const auto found = world.spawns.find(event.speech.speaker);
    if (found == world.spawns.end() || !chat_bubble_speaker_selected(options, *channel, found->second, world.player_id)) return;
    const auto& spawn = found->second;
    if (spawn.incarnation != event.speech.incarnation || conn_->spawn_invisible(spawn, viewer_see_invisible_rank())) return;
    const auto base = spawn.display_valid ? spawn.display_position : spawn.position;
    if (spawn.id != world.player_id && !(glm::distance(base, feet_) <= static_cast<float>(options.distance))) return;
    const auto& text = event.speech.use_line ? event.text : event.speech.body.empty() ? event.presentation.body : event.speech.body;
    const bool npc = spawn.is_npc && spawn.id != world.player_id;
    const auto level = npc && !option_value("qol_npc_level").value_or(0) ? 0u
        : event.presentation.level ? event.presentation.level : spawn.level;
    const auto class_id = npc && !option_value("qol_npc_class").value_or(0) ? 0u
        : event.presentation.class_id ? event.presentation.class_id : spawn.class_id;
    chat_bubbles_.receive(spawn.id, spawn.incarnation, *channel, game::display_name(spawn.name), text, level, class_id,
                          bubble_time(Clock::now()), options.stack == ChatBubbleOptions::Stack::Stack);
}

bool ClientApp::visible_head(OverlaySight& sight, const game::Spawn& spawn, glm::vec3 head, std::uint64_t time) const {
    const auto moved = [](glm::vec3 a, glm::vec3 b) { const auto delta = a - b; return glm::dot(delta, delta) > 0.0625f; };
    if (sight.incarnation != spawn.incarnation || sight.revision != world_collision_revision_ ||
        time < sight.checked_ms || time - sight.checked_ms >= 100 || moved(sight.camera, camera_.position) || moved(sight.head, head)) {
        sight = {spawn.incarnation, time, world_collision_revision_, camera_.position, head,
                 world_line_of_sight(camera_.position, head)};
    }
    return sight.visible;
}

void ClientApp::draw_chat_bubbles(const glm::mat4& view_proj, Clock::time_point now) {
    const auto& options = ui_host_.chat_bubble_settings.options();
    if (!options.enabled || !conn_) {
        clear_chat_bubbles();
        return;
    }
    const auto time = bubble_time(now);
    chat_bubbles_.expire(time, static_cast<std::uint64_t>(options.duration) * 1000 + static_cast<std::uint64_t>(options.fade * 1000.0f + 0.5f));
    if (chat_bubbles_.empty() || (options.combat && conn_->in_combat())) {
        chat_bubble_renderer_.clear();
        return;
    }
    static_assert(ChatBubbleFeed::capacity <= kChatBubbleRenderCandidates);
    std::array<ChatBubbleDrawCandidate, ChatBubbleFeed::capacity> candidates;
    std::size_t count = 0;
    const auto& world = conn_->world();
    const auto hidden = hidden_spawn();
    const float max_distance = static_cast<float>(options.distance);
    const float scale = ui_.scale();
    for (const auto& message : chat_bubbles_.messages()) {
        if (!message.sequence || message.speaker == hidden || market_hidden_.contains(message.speaker) ||
            !channel_selected(options, message.channel)) continue;
        const auto found = world.spawns.find(message.speaker);
        if (found == world.spawns.end()) continue;
        const auto& spawn = found->second;
        if (spawn.incarnation != message.incarnation || !chat_bubble_speaker_selected(options, message.channel, spawn, world.player_id)) continue;
        const auto base = spawn.display_valid ? spawn.display_position : spawn.position;
        const float distance = spawn.id == world.player_id ? 0.0f : glm::distance(base, feet_);
        if (!std::isfinite(distance) || distance > max_distance) continue;
        const auto head = actor_nameplate_head(spawn, base);
        const auto clip = view_proj * glm::vec4(head, 1.0f);
        if (!std::isfinite(clip.w) || clip.w <= 0.1f) continue;
        const glm::vec3 projected = glm::vec3(clip) / clip.w;
        if (!std::isfinite(projected.x) || !std::isfinite(projected.y) || !std::isfinite(projected.z) ||
            std::abs(projected.x) > 1.0f || std::abs(projected.y) > 1.0f || projected.z < 0.0f || projected.z > 1.0f) continue;
        if (options.los) {
            auto& sight = chat_bubble_sight_[spawn.id % chat_bubble_sight_.size()];
            if (!visible_head(sight, spawn, head, time)) continue;
        }
        const ImVec2 anchor{view_area_.x + (projected.x * 0.5f + 0.5f) * view_area_.w,
                            view_area_.y + (0.5f - projected.y * 0.5f) * view_area_.h - 17.0f * scale};
        candidates[count++] = {message.sequence, message.speaker, message.received_ms, message.text, message.name,
                               message.badge, chat_bubble_channel_color(message.channel),
                               ui_host_.class_colors.color(message.class_id), anchor, distance, true};
    }
    chat_bubble_renderer_.draw(*ui_.world_draw_list(), options, std::span(candidates).first(count),
                              {view_area_.x, view_area_.y, view_area_.w, view_area_.h}, ImGui::GetIO().MousePos,
                              time, scale, !ui_.wants_mouse() && !mouse_look_.active);
}

void ClientApp::clear_chat_bubbles() {
    chat_bubbles_.clear();
    chat_bubble_renderer_.clear();
    chat_bubble_sight_.fill({});
    chat_bubble_press_ = false;
}

} // namespace hailstone::app::client_internal
