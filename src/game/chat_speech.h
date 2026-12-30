#pragma once

#include "game/chat_speech_message.h"

#include <array>
#include <chrono>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone { class Config; }

namespace hailstone::game {

// One rule per chat source. A named UCS channel remains distinct from a built-in of the same name.
class ChatSpeech {
public:
    using Time = std::chrono::steady_clock::time_point;
    ChatSpeech();
    void load(const Config& config);
    void store(Config& config);

    bool enabled = false;
    int speed = 100, volume = 75;
    std::string voice; // the label, so a different device order cannot silently select a different voice
    int voice_index(const std::vector<std::string>& voices) const;
    std::optional<int> option(std::string_view key) const;
    std::optional<std::string_view> text(std::string_view key) const;
    std::vector<std::string> choices(std::string_view key) const;
    bool set(std::string_view key, int value);
    bool set_text(std::string_view key, std::string_view value);

    // Called once per accepted incoming line, before the chat windows fan it out to tabs.
    std::optional<std::string> read(const SpeechMessage& line, Time now);
    void clear() { recent_.clear(); }

private:
    enum Source { Tell, Raid, Group, Guild, Say, Shout, Ooc, Auction, Custom, Count };
    enum Sender { Off, Everyone, Friends, Leaders, Named };
    struct Rule {
        Sender from = Off;
        std::string names, include, exclude;
    };
    struct Profile {
        std::string name, id;
        std::array<Rule, Count> rules;
        std::string channels;
    };
    static constexpr int custom = 4;
    static constexpr int max_profiles = custom + 1 + 8;
    static constexpr std::array<std::string_view, Count> keys = {
        "speech_tell", "speech_raid", "speech_group", "speech_guild", "speech_say",
        "speech_shout", "speech_ooc", "speech_auction", "speech_custom"};
    static constexpr std::array<std::string_view, Count> labels = {
        "Tell", "Raid", "Group", "Guild", "Say", "Shout", "OOC", "Auction", "Custom"};
    std::vector<Profile> profiles_;
    using Settings = std::map<std::string, std::string>;
    Settings settings() const;
    Settings previous_;
    int active_ = 1;
    bool sender_ = true, channel_ = false, dedupe_ = true;
    struct Recent {
        Time when;
        SpeechMessage line;
    };
    std::deque<Recent> recent_;

    const Profile& current() const { return profiles_[static_cast<std::size_t>(active_)]; }
    Profile& edit();
    template<class P> static auto field(P& profile, std::string_view key) -> decltype(&profile.channels);
};

} // namespace hailstone::game
