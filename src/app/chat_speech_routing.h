#pragma once

#include "game/chat_speech_message.h"

#include <optional>
#include <string_view>

namespace hailstone::game { class ChatSpeech; }
namespace hailstone::platform { class ChatSpeech; }

namespace hailstone::net {
struct ChatEvent;
class GameConnection;
}

namespace hailstone::app {

bool set_chat_speech_option(game::ChatSpeech& settings, platform::ChatSpeech& output, std::string_view key, int value);

// Call once after shared text filters and before moving the line into the chat windows.
std::optional<game::SpeechMessage> incoming_chat_speech(const net::ChatEvent& event, const net::GameConnection& conn);

} // namespace hailstone::app
