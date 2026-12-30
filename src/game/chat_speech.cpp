#include "game/chat_speech.h"

#include "core/ascii_case.h"
#include "core/config.h"

#include <algorithm>
#include <utility>

namespace hailstone::game {

namespace {

std::string_view trim_spaces(std::string_view s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    return s;
}

bool valid_field(std::string_view s, std::size_t limit) {
    return s.size() <= limit && std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool valid_name(std::string_view name) {
    return !name.empty() && valid_field(name, 32) && name.find("##") == name.npos;
}

// Two clients can independently add a preset at the same list position. Key it by its
// case-insensitive name, encoding the bytes so even '=' stays inside the ini key.
std::string saved_id(std::string_view name) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string id = "saved.";
    for (char c : name) {
        const auto byte = static_cast<unsigned char>(ascii_lower(c));
        id += digits[byte >> 4];
        id += digits[byte & 15];
    }
    return id;
}

// Empty entries never match, including an empty list of named players or allowed UCS channels.
bool matches(std::string_view list, std::string_view value, bool substring = false) {
    while (!list.empty()) {
        const auto comma = list.find(',');
        const auto token = trim_spaces(list.substr(0, comma));
        if (!token.empty()) {
            if (!substring && iequals(value, token)) return true;
            if (substring && std::search(value.begin(), value.end(), token.begin(), token.end(),
                                         [](char a, char b) { return ascii_lower(a) == ascii_lower(b); }) != value.end())
                return true;
        }
        if (comma == list.npos) break;
        list.remove_prefix(comma + 1);
    }
    return false;
}

} // namespace

ChatSpeech::ChatSpeech() : profiles_(custom + 1) {
    auto& tells = profiles_[0];
    tells.name = "Tells only";
    tells.rules[Tell].from = Everyone;
    auto& raid = profiles_[1];
    raid.name = "Raid focus";
    raid.rules[Tell].from = Friends;
    raid.rules[Raid].from = Leaders;
    raid.rules[Custom].from = Everyone;
    raid.rules[Custom].include = "cure, heal";
    raid.channels = "Healers";
    auto& group = profiles_[2];
    group.name = "Group play";
    group.rules[Tell].from = Friends;
    group.rules[Group].from = Everyone;
    group.rules[Custom].from = Everyone;
    group.channels = "Healers";
    auto& social = profiles_[3];
    social.name = "Social";
    for (auto source : {Tell, Group, Guild, Custom}) social.rules[source].from = Everyone;
    social.channels = "General";
    profiles_[custom].name = "Custom";
    for (std::size_t i = 0; i < profiles_.size(); ++i) profiles_[i].id = std::to_string(i);
}

int ChatSpeech::voice_index(const std::vector<std::string>& voices) const {
    if (voices.empty()) return -1;
    const auto it = std::find(voices.begin(), voices.end(), voice);
    return it == voices.end() ? 0 : static_cast<int>(it - voices.begin());
}

std::optional<int> ChatSpeech::option(std::string_view key) const {
    if (key == "speech_enabled") return enabled;
    if (key == "speech_speed") return speed;
    if (key == "speech_volume") return volume;
    if (key == "speech_sender") return sender_;
    if (key == "speech_channel") return channel_;
    if (key == "speech_dedupe") return dedupe_;
    if (key == "speech_preset") return active_;
    if (key == "speech_test" || key == "speech_stop" || key == "speech_delete") return 0;
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (key == keys[i]) return current().rules[i].from;
    return std::nullopt;
}

std::vector<std::string> ChatSpeech::choices(std::string_view key) const {
    if (key == "speech_preset") {
        std::vector<std::string> names;
        for (const auto& p : profiles_) names.push_back(p.name);
        return names;
    }
    if (std::find(keys.begin(), keys.end(), key) != keys.end())
        return {"Off", "Everyone", "Friends only", "Raid leader or main assist", "Named players"};
    return {};
}

ChatSpeech::Profile& ChatSpeech::edit() {
    if (active_ != custom) {
        auto& p = profiles_[custom];
        p.rules = current().rules;
        p.channels = current().channels;
        active_ = custom;
    }
    return profiles_[custom];
}

bool ChatSpeech::set(std::string_view key, int value) {
    if (key == "speech_enabled") enabled = value != 0;
    else if (key == "speech_speed") speed = std::clamp(value, 50, 200);
    else if (key == "speech_volume") volume = std::clamp(value, 0, 100);
    else if (key == "speech_sender") sender_ = value != 0;
    else if (key == "speech_channel") channel_ = value != 0;
    else if (key == "speech_dedupe") dedupe_ = value != 0;
    else if (key == "speech_preset") {
        if (value < 0 || value >= static_cast<int>(profiles_.size())) return false;
        active_ = value;
    } else if (key == "speech_delete") {
        if (!value || active_ <= custom) return false;
        profiles_.erase(profiles_.begin() + active_);
        active_ = custom;
    } else {
        const auto it = std::find(keys.begin(), keys.end(), key);
        if (it == keys.end() || value < Off || value > Named) return false;
        edit().rules[static_cast<std::size_t>(it - keys.begin())].from = static_cast<Sender>(value);
    }
    clear();
    return true;
}

template<class P>
auto ChatSpeech::field(P& profile, std::string_view key) -> decltype(&profile.channels) {
    if (key == "speech_channels") return &profile.channels;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (!key.starts_with(keys[i])) continue;
        const auto suffix = key.substr(keys[i].size());
        auto& rule = profile.rules[i];
        if (suffix == "_names") return &rule.names;
        if (suffix == "_include") return &rule.include;
        if (suffix == "_exclude") return &rule.exclude;
    }
    return nullptr;
}

std::optional<std::string_view> ChatSpeech::text(std::string_view key) const {
    if (const auto* value = field(current(), key)) return *value;
    return std::nullopt;
}

bool ChatSpeech::set_text(std::string_view key, std::string_view value) {
    if (key == "speech_save") {
        const auto name = trim_spaces(value);
        if (!valid_name(name)) return false;
        const auto it = std::find_if(profiles_.begin(), profiles_.end(), [&](const Profile& p) {
            return iequals(name, p.name);
        });
        const int slot = static_cast<int>(it - profiles_.begin());
        if (slot <= custom || slot >= max_profiles) return false;
        Profile copy = current();
        copy.name = name;
        copy.id = it == profiles_.end() ? saved_id(name) : it->id;
        if (it == profiles_.end()) profiles_.push_back(std::move(copy));
        else *it = std::move(copy);
        active_ = slot;
    } else {
        if (!field(current(), key) || !valid_field(value, 160)) return false;
        *field(edit(), key) = value;
    }
    clear();
    return true;
}

void ChatSpeech::load(const Config& config) {
    *this = ChatSpeech{};
    enabled = config.get_bool("accessibility.speech_enabled", false);
    speed = std::clamp(config.get_int("accessibility.speech_speed", 100), 50, 200);
    volume = std::clamp(config.get_int("accessibility.speech_volume", 75), 0, 100);
    sender_ = config.get_bool("accessibility.speech_sender", true);
    channel_ = config.get_bool("accessibility.speech_channel", false);
    dedupe_ = config.get_bool("accessibility.speech_dedupe", true);
    voice = config.get_string("accessibility.speech_voice");
    constexpr std::string_view root = "accessibility.speech.";
    for (const auto& [key, value] : config.entries()) {
        if (profiles_.size() >= max_profiles) break;
        std::string_view id = key;
        if (!id.starts_with(root)) continue;
        id.remove_prefix(root.size());
        if (!id.ends_with(".name") || !valid_name(value)) continue;
        id.remove_suffix(5);
        // Keep existing numbered presets readable, including gaps left by deletion.
        bool numbered = false;
        for (int i = custom + 1; i < max_profiles; ++i)
            if (id == std::to_string(i)) numbered = true;
        if (!numbered && id != saved_id(value)) continue;
        const std::string_view name = value;
        if (std::any_of(profiles_.begin(), profiles_.end(),
                        [&](const Profile& p) { return iequals(p.name, name); })) continue;
        auto& p = profiles_.emplace_back();
        p.id = id;
        p.name = name;
    }
    for (std::size_t i = custom; i < profiles_.size(); ++i) {
        auto& p = profiles_[i];
        const auto prefix = "accessibility.speech." + p.id + ".";
        p.channels = config.get_string(prefix + "channels");
        if (!valid_field(p.channels, 160)) p.channels.clear();
        for (std::size_t j = 0; j < keys.size(); ++j) {
            const auto base = prefix + std::string(keys[j].substr(7));
            auto& r = p.rules[j];
            const int from = config.get_int(base, Off);
            if (from >= Off && from <= Named) r.from = static_cast<Sender>(from);
            r.names = config.get_string(base + "_names");
            r.include = config.get_string(base + "_include");
            r.exclude = config.get_string(base + "_exclude");
            if (!valid_field(r.names, 160) || !valid_field(r.include, 160) || !valid_field(r.exclude, 160))
                r = {}; // a damaged filter must not open the channel to every sender
        }
    }
    const auto selected = config.get_string("accessibility.speech_preset", enabled ? "" : "1");
    const auto it = std::find_if(profiles_.begin(), profiles_.end(), [&](const Profile& p) { return p.id == selected; });
    if (it == profiles_.end()) enabled = false;
    else active_ = static_cast<int>(it - profiles_.begin());
    previous_ = settings();
    // If a missing preset disabled speech, selecting a valid one must not revive the old
    // enabled flag on restart. Persist that safety decision with the next edit.
    if (it == profiles_.end()) previous_.erase("accessibility.speech_enabled");
}

ChatSpeech::Settings ChatSpeech::settings() const {
    Settings out;
    out["accessibility.speech_enabled"] = std::to_string(enabled);
    out["accessibility.speech_speed"] = std::to_string(speed);
    out["accessibility.speech_volume"] = std::to_string(volume);
    out["accessibility.speech_sender"] = std::to_string(sender_);
    out["accessibility.speech_channel"] = std::to_string(channel_);
    out["accessibility.speech_dedupe"] = std::to_string(dedupe_);
    out["accessibility.speech_voice"] = voice;
    out["accessibility.speech_preset"] = current().id;
    for (std::size_t i = custom; i < profiles_.size(); ++i) {
        const auto& p = profiles_[i];
        const auto prefix = "accessibility.speech." + p.id + ".";
        if (i != custom) out[prefix + "name"] = p.name;
        if (!p.channels.empty()) out[prefix + "channels"] = p.channels;
        for (std::size_t j = 0; j < keys.size(); ++j) {
            const auto base = prefix + std::string(keys[j].substr(7));
            const auto& r = p.rules[j];
            if (r.from != Off) out[base] = std::to_string(r.from);
            if (!r.names.empty()) out[base + "_names"] = r.names;
            if (!r.include.empty()) out[base + "_include"] = r.include;
            if (!r.exclude.empty()) out[base + "_exclude"] = r.exclude;
        }
    }
    return out;
}

void ChatSpeech::store(Config& config) {
    // Config can adopt another client's changes on any save. Compare with this editor's
    // last state so an unrelated edit never writes stale rules back over those changes.
    auto next = settings();
    if (enabled && previous_["accessibility.speech_enabled"] != "1")
        previous_.erase("accessibility.speech_preset"); // enabling requires an explicit selection on disk
    for (const auto& [key, value] : next) {
        const auto it = previous_.find(key);
        if (it == previous_.end() || it->second != value) config.set(key, value);
    }
    for (const auto& entry : previous_)
        if (!next.contains(entry.first)) config.erase(entry.first);
    previous_ = std::move(next);
}

std::optional<std::string> ChatSpeech::read(const SpeechMessage& line, Time now) {
    if (!enabled || !volume || line.sender.empty() || trim_spaces(line.text).empty()) return std::nullopt;
    const auto& p = current();
    std::size_t index = Custom;
    if (line.custom_channel) {
        if (!matches(p.channels, line.channel)) return std::nullopt;
    } else {
        const auto it = std::find(labels.begin(), labels.end(), line.channel);
        index = static_cast<std::size_t>(it - labels.begin());
        if (index >= Custom) return std::nullopt;
    }
    const auto& rule = p.rules[index];
    if (rule.from == Off || (rule.from == Friends && !line.friend_sender) ||
        (rule.from == Leaders && !line.raid_leader && !line.main_assist) ||
        (rule.from == Named && !matches(rule.names, line.sender))) return std::nullopt;
    if (matches(rule.exclude, line.text, true) ||
        (!trim_spaces(rule.include).empty() && !matches(rule.include, line.text, true))) return std::nullopt;

    if (dedupe_) {
        using namespace std::chrono_literals;
        while (!recent_.empty() && now - recent_.front().when >= 30s) recent_.pop_front();
        for (const auto& last : recent_) {
            if (last.line.custom_channel == line.custom_channel && iequals(last.line.channel, line.channel) &&
                iequals(last.line.sender, line.sender) && iequals(last.line.text, line.text)) return std::nullopt;
        }
        if (recent_.size() >= 128) recent_.pop_front();
        recent_.push_back({now, line});
    }
    std::string spoken;
    if (channel_) spoken += line.channel + ". ";
    if (sender_) spoken += line.sender + ". ";
    spoken += line.text;
    return spoken;
}

} // namespace hailstone::game
