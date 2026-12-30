#pragma once

#include <string>

namespace hailstone::game {

// Incoming chat after filtering, before the chat window formats it or copies it to tabs.
struct SpeechMessage {
    std::string channel, sender, text;
    bool friend_sender = false;
    bool raid_leader = false;
    bool main_assist = false;
    bool custom_channel = false; // a joined channel can have the same name as a built-in one
};

} // namespace hailstone::game
