#include "app/chat_speech_routing.h"

#include <algorithm>
#include <imgui_internal.h>
#include <string_view>

#include "core/ascii_case.h"
#include "game/chat_speech.h"
#include "game/item_links.h"
#include "net/game_connection.h"
#include "platform/chat_speech.h"

namespace hailstone::app {
namespace {

// Decode the same UTF-8 the chat renderer sees. Never change an identity into a different rule's
// sender or channel. In the body, preserve the remaining words around a bad byte or a control.
bool clean_text(std::string& text, bool identity) {
    char* at = text.data();
    const char* end = at + text.size();
    while (at < end) {
        unsigned int cp = 0;
        const int n = ImTextCharFromUtf8(&cp, at, end);
        if (n <= 0) return false;
        if (cp == IM_UNICODE_CODEPOINT_INVALID || cp < 32 || (cp >= 127 && cp <= 159)) {
            if (identity) return false;
            std::fill_n(at, n, ' ');
        }
        at += n;
    }
    return text.find_first_not_of(' ') != std::string::npos;
}

} // namespace

bool set_chat_speech_option(game::ChatSpeech& settings, platform::ChatSpeech& output, std::string_view key, int value) {
    if (key == "speech_voice") {
        const auto& voices = output.voices();
        if (value < 0 || value >= static_cast<int>(voices.size())) return false;
        settings.voice = voices[static_cast<std::size_t>(value)];
    } else if (!settings.set(key, value)) return false;

    // Edits apply to subsequent lines. Only an explicit disable or mute interrupts a tell.
    if (key == "speech_enabled") {
        if (settings.enabled) output.start();
        else output.stop();
    } else if (key == "speech_volume" && !settings.volume) output.stop();
    return true;
}

std::optional<game::SpeechMessage> incoming_chat_speech(const net::ChatEvent& event, const net::GameConnection& conn) {
    if (!event.speech.incoming || event.from_code || !event.group.empty()) return {};
    const auto& p = event.presentation;
    if (p.speaker.empty() || p.speaker.size() > 160 || iequals(p.speaker, conn.character_name())) return {};
    game::SpeechMessage result;
    using K = net::ChatEvent::Kind;
    switch (event.kind) {
    case K::Guild: result.channel = "Guild"; break;
    case K::Group: result.channel = "Group"; break;
    case K::Shout: result.channel = "Shout"; break;
    case K::Auction: result.channel = "Auction"; break;
    case K::OOC: result.channel = "OOC"; break;
    case K::Tell: result.channel = "Tell"; break;
    case K::Say: result.channel = "Say"; break;
    case K::Raid: result.channel = "Raid"; break;
    case K::Other:
        // UCS tells and joined channels share a kind. Never infer the source from a colour or a sentence.
        if (p.channel == 7) result.channel = "Tell";
        else if (p.channel == 20 && p.channel_number > 0 && !p.channel_name.empty() && p.channel_name.size() <= 160) {
            result.channel = p.channel_name;
            result.custom_channel = true;
        } else return {};
        break;
    default: return {};
    }
    result.sender = p.speaker;
    if (!clean_text(result.sender, true) || !clean_text(result.channel, true)) return {};
    const auto& body = p.body.empty() ? event.speech.body : p.body;
    // Bound link expansion and reject a truncated message rather than lose an exclusion at the end.
    if (body.empty() || body.size() > 4096) return {};
    result.text = body.find('\x12') == std::string::npos ? body : game::strip_links(body);
    if (!clean_text(result.text, false)) return {};

    const auto& friends = conn.social().friends;
    result.friend_sender = std::any_of(friends.begin(), friends.end(),
                                       [&](const std::string& name) { return iequals(name, result.sender); });
    if (const auto& raid = conn.raid(); raid.active) {
        result.raid_leader = iequals(raid.leader, result.sender);
        if (const auto* member = raid.find(result.sender)) result.main_assist = member->main_assist;
    }
    return result;
}

} // namespace hailstone::app
