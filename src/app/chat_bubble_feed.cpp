#include "app/chat_bubble_feed.h"

#include "app/chat_bubbles_settings.h"
#include "game/eq_names.h"
#include "game/item_links.h"
#include "game/mq_colors.h"
#include "game/world_state.h"

#include <algorithm>

namespace hailstone::app {
namespace {

std::string plain_speech(std::string_view text) {
    // Keep a roomful of bubbles bounded even if a server sends unusually long dialogue.
    constexpr std::size_t limit = 1024;
    std::size_t end = std::min(text.size(), limit);
    while (end && end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    text = text.substr(0, end);
    auto plain = text.find('\x12') == std::string_view::npos ? std::string(text) : game::strip_links(text);
    if (plain.find(game::kMqColorCode) != std::string::npos) plain = game::strip_mq_colors(plain);
    for (char& ch : plain) if (static_cast<unsigned char>(ch) < 32u || ch == 127) ch = ' ';
    const auto first = plain.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    plain.erase(plain.find_last_not_of(' ') + 1);
    plain.erase(0, first);
    return plain;
}

} // namespace

bool chat_bubble_speaker_selected(const ChatBubbleOptions& options, ChatBubbleChannel channel,
                                  const game::Spawn& speaker, std::uint32_t self) {
    if (speaker.is_corpse) return false;
    if (speaker.id == self) return options.own;
    if (speaker.pet_owner_id) return options.pets;
    // The optional NPC source covers regular spoken dialogue. NPC emotes and shouts stay in chat.
    return speaker.is_npc ? options.npcs && channel == ChatBubbleChannel::Say : options.players;
}

void ChatBubbleFeed::receive(std::uint32_t speaker, std::uint64_t incarnation, ChatBubbleChannel channel,
                             std::string_view name, std::string_view text, std::uint32_t level,
                             std::uint32_t class_id, std::uint64_t now_ms, bool stack) {
    if (!speaker) return;
    const auto plain = plain_speech(text);
    if (plain.empty()) return;
    ChatBubbleMessage* oldest_for_speaker = nullptr;
    ChatBubbleMessage* oldest = &messages_.front();
    ChatBubbleMessage* vacant = nullptr;
    unsigned for_speaker = 0;
    for (auto& message : messages_) {
        if (!message.sequence) {
            if (!vacant) vacant = &message;
            continue;
        }
        if (message.sequence < oldest->sequence) oldest = &message;
        if (message.speaker != speaker) continue;
        if (message.incarnation != incarnation || !stack) {
            message.sequence = 0;
            --active_;
            if (!vacant) vacant = &message;
            continue;
        }
        ++for_speaker;
        if (!oldest_for_speaker || message.sequence < oldest_for_speaker->sequence) oldest_for_speaker = &message;
    }
    auto& entry = for_speaker >= 2 ? *oldest_for_speaker : vacant ? *vacant : *oldest;
    if (!entry.sequence) ++active_;
    entry.sequence = ++next_sequence_;
    if (!entry.sequence) entry.sequence = ++next_sequence_;
    entry.speaker = speaker;
    entry.incarnation = incarnation;
    entry.received_ms = now_ms;
    entry.channel = channel;
    entry.name = name;
    entry.text = plain;
    entry.badge = level ? std::to_string(level) : std::string();
    if (const auto rgb = game::chat_class_color(class_id)) {
        if (!entry.badge.empty()) entry.badge += ' ';
        entry.badge += game::class_short_name(class_id);
        entry.class_color = rgb;
    } else {
        entry.class_color = 0;
    }
}

void ChatBubbleFeed::expire(std::uint64_t now_ms, std::uint64_t lifetime_ms) {
    for (auto& message : messages_) {
        if (!message.sequence || now_ms < message.received_ms || now_ms - message.received_ms < lifetime_ms) continue;
        message.sequence = 0;
        --active_;
    }
}

void ChatBubbleFeed::clear() {
    for (auto& message : messages_) message.sequence = 0;
    active_ = 0;
}

} // namespace hailstone::app
