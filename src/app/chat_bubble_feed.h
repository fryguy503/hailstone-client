#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace hailstone::game { struct Spawn; }

namespace hailstone::app {

struct ChatBubbleOptions;
enum class ChatBubbleChannel : std::uint8_t { Say, Group, Guild, Raid, Shout, Tell, Emote, Ooc };

bool chat_bubble_speaker_selected(const ChatBubbleOptions& options, ChatBubbleChannel channel,
                                  const game::Spawn& speaker, std::uint32_t self);

inline constexpr std::uint32_t chat_bubble_channel_color(ChatBubbleChannel channel) {
    constexpr std::array<std::uint32_t, 8> palette{
        0xd4e7f6, 0x87d7f0, 0xa8eaa2, 0xffc78e, 0xfda3b0, 0xc7b5ff, 0xf8da9b, 0xa3d5ff};
    return palette[static_cast<std::size_t>(channel)];
}

struct ChatBubbleMessage {
    std::uint64_t sequence = 0;
    std::uint32_t speaker = 0;
    std::uint64_t incarnation = 0;
    std::uint64_t received_ms = 0;
    ChatBubbleChannel channel = ChatBubbleChannel::Say;
    std::string name, text, badge;
    std::uint32_t class_color = 0;
};

class ChatBubbleFeed {
public:
    static constexpr std::size_t capacity = 32;
    void receive(std::uint32_t speaker, std::uint64_t incarnation, ChatBubbleChannel channel, std::string_view name,
                 std::string_view text, std::uint32_t level, std::uint32_t class_id, std::uint64_t now_ms, bool stack);
    void expire(std::uint64_t now_ms, std::uint64_t lifetime_ms);
    void clear();
    const std::array<ChatBubbleMessage, capacity>& messages() const { return messages_; }
    bool empty() const { return active_ == 0; }

private:
    std::array<ChatBubbleMessage, capacity> messages_{};
    std::size_t active_ = 0;
    std::uint64_t next_sequence_ = 0;
};

} // namespace hailstone::app
