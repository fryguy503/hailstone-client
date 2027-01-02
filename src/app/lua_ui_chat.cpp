// The chat functions of the hs table over the client's chat
// lines (ui::ChatView), in up to 32 chat windows (the chat manager below). Lines are given to the scripts as STML in the colour the
// original uses for their channel: the user colour of the channel (eqlib ChatFilters.h USERCOLOR_*: say 256, tell
// 257, ...) as eqclient.ini [TextColors] User_<n> sets it (n = colour - 255).

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <format>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/chat_context_menu.h"
#include "app/chat_tab_bar.h"
#include "app/chat_tabs.h"
#include "app/lua_ui.h"
#include "app/lua_ui_record.h"
#include "app/ui_input.h"
#include "core/ascii_case.h"
#include "core/file_writer.h"
#include "core/character_files.h"
#include "core/game_dir.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "ui/lua/paint_tracking.h"
#include "core/path_utf8.h"
#include "core/ui_revision.h"
#include "game/chat_windows.h"
#include "game/combat.h"
#include "game/eq_names.h"
#include "game/item_links.h"
#include "game/mq_colors.h"
#include "game/spells.h"
#include "mq/chat_text_filter.h"
#include "connection/game_connection.h"
#include "plugin/lua_keep.h"
#include "platform/local_time.h"
#include "ui/dev_screens.h"
#include "ui/lua/lua_host.h"
#include "ui/ui_ini.h"

namespace hailstone::app {

std::uint32_t chat_index_rgb(int index);
std::uint32_t user_color_rgb(int index);
ui::ChatLinkColors chat_link_colors();

namespace {

// The default user colours (0xac2c40, {r, g, b, pad} each; __SaveColors).
constexpr std::array<std::uint32_t, 99> kRoF2DefaultUserColors{
    0xffffff, 0xbe28be, 0x00ffff, 0x28f028, 0x008000, 0x008000, 0xff0000, 0x5a5aff,
    0x5a5aff, 0xffffff, 0xff0000, 0xffffff, 0xffffff, 0xffff00, 0x5a5aff, 0xffffff,
    0xffffff, 0xffffff, 0xffffff, 0xf0f000, 0xf0f000, 0xffffff, 0xffffff, 0xffffff,
    0xffffff, 0x800080, 0xffffff, 0x5a5aff, 0xf0f000, 0x008c00, 0x5a5aff, 0xff0000,
    0x5a5aff, 0xff0000, 0xd79a42, 0x6e8fb0, 0x6e8fb0, 0x6e8fb0, 0x6e8fb0, 0x6e8fb0,
    0x6e8fb0, 0x6e8fb0, 0x6e8fb0, 0x6e8fb0, 0x6e8fb0, 0xffffff, 0xffffff, 0xff0000,
    0xff0000, 0xff0000, 0xff0000, 0xffffff, 0xffffff, 0xffffff, 0xffffff, 0xffffff,
    0xffffff, 0xffffff, 0xffffff, 0xd79a42, 0xd79a42, 0xd79a42, 0xd79a42, 0xd79a42,
    0xd79a42, 0xd79a42, 0xd79a42, 0xd79a42, 0xd79a42, 0xffff00, 0xff00ff, 0x00c8c8,
    0xffffff, 0xffffff, 0x00ffff, 0xff0000, 0xffffff, 0x5a5aff, 0xffff00, 0xffff00,
    0xffffff, 0xffffff, 0xffffff, 0xffffff, 0xffffff, 0xff9b9b, 0x5a5aff, 0xffffff,
    0xffffff, 0xffffff, 0xffffff, 0xff7f00, 0xffffff, 0xffffff, 0xffffff, 0xc00000,
    0x00ff00, 0xffff00, 0xff0000};

// Hailstone (a deliberate difference, game/chat_windows.h): the user colours 99..152 for the extended colours
// 355..408, which only a server sends. Their defaults are Hailstone's own picks from related RoF2 colours (and the
// con colours for the seven consider colours), not a later client's palette.
const auto kDefaultUserColors = [] {
    std::array<std::uint32_t, game::kChatUserColorCount> colors{};
    colors.fill(kRoF2DefaultUserColors[17]);
    std::copy(kRoF2DefaultUserColors.begin(), kRoF2DefaultUserColors.end(), colors.begin());
    auto inherit = [&](std::initializer_list<int> destinations, int source) {
        for (int color : destinations)
            colors[static_cast<std::size_t>(color - 256)] = kRoF2DefaultUserColors[static_cast<std::size_t>(source - 256)];
    };
    inherit({355}, 326); // dialog links: item links
    inherit({356}, 305); // flurries
    inherit({357, 365}, 335); // diagnostic and event messages
    inherit({358}, 278); // NPC deaths
    inherit({359, 360}, 287); // random rolls
    inherit({361, 362, 374, 375, 379, 397, 402}, 283); // spell and environmental numbers
    inherit({363, 364}, 329); // damage shields
    inherit({366, 367}, 284); // overwritten buffs
    inherit({368, 369, 370, 406}, 289); // command and ability failures
    inherit({371}, 286); // destroyed items
    inherit({372, 378}, 264); // own auras and songs
    inherit({373, 380}, 288); // others' auras and spell emotes
    inherit({376, 377, 401}, 325); // damage over time
    inherit({381}, 274); // faction links
    inherit({382}, 270); // taunt
    inherit({383}, 271); // disciplines
    inherit({384, 386}, 259); // positive changes
    inherit({385}, 262); // negative changes
    inherit({388, 407}, 273); // general information
    inherit({389}, 327); // raid victories
    inherit({408}, 269); // alerts
    inherit({398, 399, 400, 403, 404}, 302); // critical spell and healing numbers
    inherit({405}, 301); // critical melee numbers
    colors[387 - 256] = 0x808080; // locked encounters
    // Routing a consider through the editable palette retains Hailstone's
    // existing difficulty colours until the player chooses replacements.
    constexpr std::array consider{game::Con::Red, game::Con::Yellow, game::Con::White,
                                  game::Con::DarkBlue, game::Con::LightBlue, game::Con::Green, game::Con::Gray};
    for (std::size_t index = 0; index < consider.size(); ++index)
        colors[390 - 256 + index] = game::con_rgb(consider[index]);
    return colors;
}();

constexpr std::array<std::string_view, game::kChatUserColorCount - 99> kExtendedColorNames{
    "Dialog links", "Your flurries", "Debug output", "NPC deaths", "Other players' rolls", "Group and raid rolls",
    "Your environmental damage", "Others' environmental damage", "Damage shields hitting you", "Other damage shields",
    "Event messages", "Detrimental buffs replaced", "Beneficial buffs replaced", "Unavailable commands",
    "Combat ability recovery", "Alternate ability recovery", "Destroyed items", "Your auras", "Other auras",
    "Your healing", "Other healing", "Your damage over time", "Other damage over time", "Bard songs",
    "Other direct spell damage", "Spell emotes", "Faction links", "Taunts", "Other combat abilities",
    "Item stat increases", "Item stat decreases", "Attackable encounters", "Locked encounters", "Food and drink",
    "Raid victories", "Consider: red", "Consider: yellow", "Consider: white", "Consider: blue", "Consider: light blue",
    "Consider: green", "Consider: gray", "Direct spell damage", "Other critical spell damage",
    "Your critical damage over time", "Other critical damage over time", "Damage over time received", "Healing received",
    "Your critical healing", "Other critical healing", "Other critical melee hits", "Other spell failures",
    "Client Messages", "Alerts"};

struct ChatState {
    UiHost* host = nullptr;
    std::array<std::uint32_t, game::kChatUserColorCount> user{}; // RGB of colours 256..408 (index colour - 256)
    bool colors_loaded = false;
    std::filesystem::path chat_ini; // the character's chat.ini (core/character_files.h); empty: shared defaults alone
    std::deque<std::string> history;       // newest last
    int history_at = -1;                   // -1: not browsing
    std::optional<std::string> take_focus; // what the chat keys put into the input (request_chat_focus)
    bool replace_focus = false;            // take_focus replaces what is typed (a tell menu's name)
    int focus_window = -1;                 // the window take_focus goes to instead of the active one (a name link's
                                           // tell window)
    std::filesystem::path history_file;    // Hailstone: the character's chat_history.txt (save_chat_history)
    // save_chat_history's appends: the file they go to (whole and with the current header), and the last line in it.
    std::filesystem::path history_appendable;
    std::uint64_t history_saved_seq = 0;
    bool history_restored = false;         // its lines are in the chat (until the session's end saves them)
    std::optional<std::vector<std::string>> link_all; // the loot window's Link All, for the active window's input
    int page = 0;                          // the PAGEUP (-1) / PAGEDOWN (1) key not yet taken (hs.ChatPage)
    int page_window = -1;                  // the window it pages
    std::uint64_t colors = 0;              // bumped by a user colour's change (set_user_color)

    void detach_history() {
        history_file.clear();
        history_appendable.clear();
        history_saved_seq = 0;
        history_restored = false;
    }
};

// Hailstone: the lines each chat window (a tab is one) keeps, Hailstone's own limit (not taken from the original), so
// a busy window (combat, spells) no longer pushes the lines out of a quiet one (tells, guild).
constexpr std::size_t kWindowLines = 1000;

// Hailstone's chat history (save_chat_history): how many lines it reads back, its file's first line, and the line
// put where the restored lines end. It keeps what the windows keep (sync_lines).
constexpr std::size_t kHistoryLines = 32000;
constexpr std::string_view kHistoryHeader = "# Hailstone chat history 2";
constexpr std::string_view kHistoryHeaderV1 = "# Hailstone chat history 1"; // no time column
constexpr std::string_view kHistoryMark = "-- the chat from before --";
constexpr std::string_view kHistoryGroup = "# Hailstone chat group\t";

ChatState& state() {
    static ChatState s;
    return s;
}

void load_colors() {
    ChatState& s = state();
    if (s.colors_loaded || !s.host || !s.host->game) return;
    s.colors_loaded = true;
    // eqclient.ini [TextColors] in the original; here the character's chat.ini over the shared defaults.
    IniFile ini = load_chat_settings(*s.host->game, s.chat_ini);
    // The loader @0x48a160: the three keys as strings ("*NULL*" when missing); any missing takes the default.
    for (int n = 1; n <= static_cast<int>(s.user.size()); ++n) {
        auto read = [&](const char* part) -> std::optional<int> {
            auto v = ini.get("TextColors", std::format("User_{}_{}", n, part));
            if (!v || (!v->empty() && (*v)[0] == '*')) return std::nullopt;
            return std::atoi(v->c_str());
        };
        auto r = read("Red"), g = read("Green"), b = read("Blue");
        std::size_t i = static_cast<std::size_t>(n - 1);
        if (r && g && b) s.user[i] = static_cast<std::uint32_t>((*r & 0xff) << 16 | (*g & 0xff) << 8 | (*b & 0xff));
        else s.user[i] = kDefaultUserColors[i];
    }
}

// The original's colour for a channel of this client's chat.
std::uint32_t channel_rgb(ui::ChatChannel c) {
    using C = ui::ChatChannel;
    int color = 273; // USERCOLOR_DEFAULT
    switch (c) {
    case C::Say: color = 256; break;
    case C::Tell: color = 257; break;
    case C::Group: color = 258; break;
    case C::Guild: color = 259; break;
    case C::OOC: color = 260; break;
    case C::Auction: color = 261; break;
    case C::Shout: color = 262; break;
    case C::Emote: color = 263; break;
    case C::Spell: color = 264; break;
    case C::Combat: color = 265; break; // the chat events do not keep which combat colour the line had
    case C::Raid: color = 327; break; // USERCOLOR_RAID
    default: break;
    }
    if (c == C::Error) return 0xf00000; // CONCOLOR_RED, the basic colour 13 the messages carry
    return user_color_rgb(color - 256);
}

std::string escape(std::string_view text) {
    std::string out;
    for (char ch : text) {
        if (ch == '<') out += "&lt;";
        else if (ch == '>') out += "&gt;";
        else if (ch == '&') out += "&amp;";
        else out += ch;
    }
    return out;
}

// Hailstone (the modern chat): a player's name in a line links as <a WndNotify="1001,name">; a click opens a tell
// to them (open_tell).
constexpr int kNameLink = 1001;
constexpr int kAchievementLink = 1002;
constexpr int kChatGroupLink = 1003;
void link_clicked(UiHost& h, int kind, std::string_view data); // (below)

// STML's attribute parser does not decode entities. Hex keeps the exact received
// metadata out of markup syntax, including quotes and literal entity-like text.
std::string achievement_link_data(std::string_view metadata) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(metadata.size() * 2);
    for (const unsigned char ch : metadata) {
        out.push_back(digits[ch >> 4]);
        out.push_back(digits[ch & 15]);
    }
    return out;
}

std::optional<std::string> achievement_link_metadata(std::string_view data) {
    if (data.empty() || data.size() > net::kMaxAchievementLinkBytes * 2 || data.size() % 2)
        return std::nullopt;
    const auto digit = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(data.size() / 2);
    for (std::size_t i = 0; i < data.size(); i += 2) {
        const int high = digit(data[i]), low = digit(data[i + 1]);
        if (high < 0 || low < 0) return std::nullopt;
        out.push_back(static_cast<char>((high << 4) | low));
    }
    return out;
}

bool iequal(std::string_view a, std::string_view b);

// The line's player when it can be told: one word of letters (an NPC's name has spaces), not ourselves.
std::string link_name(const ui::ChatLine& l) {
    if (l.peer.empty() || l.peer.size() > 0x3f ||
        !std::all_of(l.peer.begin(), l.peer.end(), [](char ch) { return std::isalpha(static_cast<unsigned char>(ch)) != 0; }))
        return {};
    UiHost* h = state().host;
    if (h && h->conn && iequal(l.peer, h->conn->character_name())) return {};
    return l.peer;
}

std::size_t name_position(std::string_view text, std::string_view name) {
    if (name.empty()) return std::string_view::npos;
    auto letter = [](char ch) { return std::isalpha(static_cast<unsigned char>(ch)) != 0; };
    for (std::size_t at = text.find(name); at != std::string_view::npos; at = text.find(name, at + 1)) {
        std::size_t end = at + name.size();
        if ((at > 0 && letter(text[at - 1])) || (end < text.size() && letter(text[end]))) continue;
        return at;
    }
    return std::string_view::npos;
}

struct SpeakerStyle {
    std::string_view name;
    std::string label;
    std::optional<std::uint32_t> rgb;
};

std::string styled_name(std::string_view name, bool link, std::optional<std::uint32_t> rgb) {
    if (link && rgb) return std::format("<a WndNotify=\"{},{}\" Color=\"#{:06x}\">{}</a>", kNameLink, name, *rgb, escape(name));
    if (link) return std::format("<a WndNotify=\"{},{}\">{}</a>", kNameLink, name, escape(name));
    if (rgb) return std::format("<c \"#{:06x}\">{}</c>", *rgb, escape(name));
    return escape(name);
}

// The first whole-word occurrence of the shown speaker and the existing tell link can share a name.
std::string escape_linking(std::string_view text, std::string& name, SpeakerStyle& speaker, std::string_view mention) {
    if (name.empty() && speaker.name.empty() && mention.empty()) return escape(text);
    std::string out;
    while (!name.empty() || !speaker.name.empty() || !mention.empty()) {
        const auto link_at = name_position(text, name);
        const auto speaker_at = name_position(text, speaker.name);
        const auto mention_at = chat_mention_position(text, mention);
        const auto at = std::min({link_at, speaker_at, mention_at});
        if (at == std::string_view::npos) break;
        const bool formatted = speaker_at == at;
        const bool link = link_at == at && (!formatted || speaker.name == name);
        out += escape(text.substr(0, at));
        if (formatted || link) {
            const auto entry = formatted ? speaker.name : std::string_view(name);
            if (formatted) out += speaker.label;
            out += styled_name(entry, link, formatted ? speaker.rgb : std::nullopt);
            text.remove_prefix(at + entry.size());
        } else {
            out += "<c \"#ffcf70\" Bg=\"#614721\">" + escape(text.substr(at, mention.size())) + "</c>";
            text.remove_prefix(at + mention.size());
        }
        if (link_at == at) name.clear();
        if (formatted) speaker.name = {};
    }
    out += escape(text);
    return out;
}

enum class TimestampFormat { Off, Hours12Seconds, Hours24Minutes, Hours24Seconds };

constexpr std::string_view kTimestampSetting = "chat.timestamps";
constexpr struct {
    TimestampFormat format;
    std::string_view value;
    const char* example;
} kTimestampOptions[] = {
    {TimestampFormat::Off, "off", "Off"},
    {TimestampFormat::Hours12Seconds, "12h-seconds", "[09:07:43 PM]"},
    {TimestampFormat::Hours24Minutes, "24h-minutes", "[21:07]"},
    {TimestampFormat::Hours24Seconds, "24h-seconds", "[21:07:43]"},
};

TimestampFormat timestamp_format(std::string_view value) {
    if (value == "1") return TimestampFormat::Hours24Seconds; // profiles saved by the old toggle
    for (const auto& option : kTimestampOptions)
        if (value == option.value) return option.format;
    return TimestampFormat::Off;
}

std::string_view timestamp_value(TimestampFormat format) {
    for (const auto& option : kTimestampOptions)
        if (option.format == format) return option.value;
    return "off";
}

// Hailstone: the local arrival time in grey before a line, nothing for a line of unknown time.
// hs.ChatText formats every line of a window again each time a line comes, and each local time read the time zone
// again (glibc stats /etc/localtime every call): the stamps were most of a chat window's frame in a fight. Time zones
// differ from UTC, and change, by whole minutes, so a minute's hour and minute are worked out once (the last 64 kept;
// a time zone changed while the client runs shows in the minutes after).
std::string formatted_stamp(TimestampFormat format, std::uint32_t rgb, int hour, int minute, int second) {
    if (format == TimestampFormat::Off) return {};
    if (format == TimestampFormat::Hours12Seconds)
        return std::format("<c \"#{:06x}\">[{:02d}:{:02d}:{:02d} {}] </c>", rgb,
                           hour % 12 == 0 ? 12 : hour % 12, minute, second, hour < 12 ? "AM" : "PM");
    if (format == TimestampFormat::Hours24Minutes)
        return std::format("<c \"#{:06x}\">[{:02d}:{:02d}] </c>", rgb, hour, minute);
    return std::format("<c \"#{:06x}\">[{:02d}:{:02d}:{:02d}] </c>", rgb, hour, minute, second);
}

struct Minute {
    std::int64_t minute = -1;
    int hour = 0, min = 0;
};

std::optional<Minute> local_minute(std::int64_t time) {
    if (time <= 0) return {};
    static std::array<Minute, 64> minutes; // (main thread: the Lua UI's)
    const std::int64_t minute = time / 60;
    Minute& m = minutes[static_cast<std::size_t>(minute % 64)];
    if (m.minute != minute) {
        auto tm = platform::local_time(static_cast<std::time_t>(minute * 60));
        if (!tm) return {};
        m = {minute, tm->tm_hour, tm->tm_min};
    }
    return m;
}

std::string timestamp_stml(std::int64_t time, TimestampFormat format, std::uint32_t rgb = 0x8a8a8a) {
    if (format == TimestampFormat::Off) return {};
    const auto m = local_minute(time);
    return m ? formatted_stamp(format, rgb, m->hour, m->min, static_cast<int>(time % 60)) : std::string();
}

// The text between a line's links: its MacroQuest colour codes (a plugin's or script's line: game/mq_colors.h) as
// <c "#rrggbb"> and </c>, as MacroQuest's MQToSTML gives them, the rest escaped (with the name link).
void add_colored(std::string& out, std::string_view text, std::string& name, SpeakerStyle& speaker,
                 std::string_view mention, game::MqColorState& colors) {
    if (text.find(game::kMqColorCode) == std::string_view::npos) {
        out += escape_linking(text, name, speaker, mention);
        return;
    }
    for (const game::MqColorPiece& p : game::parse_mq_colors(text, colors)) {
        switch (p.kind) {
        case game::MqColorPiece::Kind::Text: out += escape_linking(p.text, name, speaker, mention); break;
        case game::MqColorPiece::Kind::Open: out += std::format("<c \"#{:06x}\">", p.rgb); break;
        case game::MqColorPiece::Kind::Close: out += "</c>"; break;
        }
    }
}

std::string channel_tag(const ChatPresentation& presentation, chat_tabs::ChannelTags mode) {
    if (mode == chat_tabs::ChannelTags::Standard) return {};
    const bool short_tag = mode == chat_tabs::ChannelTags::Short;
    switch (presentation.channel) {
    case 0: case 17: return short_tag ? "G" : "Guild";
    case 2: return short_tag ? "P" : "Group";
    case 3: return short_tag ? "Sh" : "Shout";
    case 4: return short_tag ? "A" : "Auction";
    case 5: return "OOC";
    case 7: case 14: return short_tag ? "T" : "Tell";
    case 8: return short_tag ? "S" : "Say";
    case 15: return short_tag ? "R" : "Raid";
    case 20:
        if (presentation.channel_number > 0 && (short_tag || presentation.channel_name.empty()))
            return std::to_string(presentation.channel_number);
        return presentation.channel_name;
    case 21: return short_tag ? "F" : "Fellowship";
    case 22: return short_tag ? "E" : "Emote";
    default: return {};
    }
}

std::optional<std::uint32_t> class_text_color(std::uint32_t class_id) {
    const auto* host = state().host;
    return host ? host->class_colors.color(class_id) : ClassColors{}.color(class_id);
}

SpeakerStyle speaker_style(const ChatPresentation& speaker, const chat_tabs::Formatting& style) {
    const auto class_color = class_text_color(speaker.class_id);
    SpeakerStyle result;
    if (style.show_level && speaker.level) result.label = std::to_string(speaker.level);
    if (class_color && style.class_label != chat_tabs::ClassLabel::Off) {
        if (!result.label.empty()) result.label += ' ';
        result.label += style.class_label == chat_tabs::ClassLabel::Abbreviation
            ? game::class_short_name(speaker.class_id) : game::class_name(speaker.class_id);
    }
    if (!result.label.empty()) result.label = "[" + escape(result.label) + "] ";
    if (style.class_color) result.rgb = class_color;
    if (result.rgb || !result.label.empty()) result.name = speaker.speaker;
    return result;
}

std::uint32_t line_rgb(const ui::ChatLine& l, const ui::ChatVision::Style& cue) {
    if (cue.rgb) return cue.rgb;
    if (l.rgb) return l.rgb;
    return l.color ? chat_index_rgb(static_cast<int>(l.color)) : channel_rgb(l.channel);
}

// One line as STML: its colour, item links as <a WndNotify="27,data"> (the tag between the two \x12, encoded by
// game::stml_link_data), and with `names`, a link on its player's name. A colour code's colour lasts across the
// links, which keep their own link colour; any still open close at the end of the line.
std::string line_stml(const ui::ChatLine& l, std::string_view text, bool names, TimestampFormat stamps,
                      const ui::ChatVision& vision, const chat_tabs::Formatting& style = {}, int sample_seconds = -1) {
    const auto cue = vision.style(l, style.tags == chat_tabs::ChannelTags::Short);
    const auto rgb = line_rgb(l, cue);
    const std::uint32_t stamp_rgb = style.stamp_color.value_or(0x8a8a8a);
    std::string out = sample_seconds >= 0
        ? formatted_stamp(stamps, stamp_rgb, sample_seconds / 3600, sample_seconds / 60 % 60, sample_seconds % 60)
        : timestamp_stml(l.time, stamps, stamp_rgb);
    out += std::format("<c \"#{:06x}\">", rgb & 0xffffff);
    if (const auto& klass = l.presentation.who_class;
        klass && klass->offset <= text.size() && klass->length <= text.size() - klass->offset) {
        if (const auto color = class_text_color(klass->class_id)) {
            out += escape(text.substr(0, klass->offset));
            out += styled_name(text.substr(klass->offset, klass->length), false, color);
            out += escape(text.substr(klass->offset + klass->length));
            out += "</c>";
            return out;
        }
    }
    std::string name = names ? link_name(l) : std::string();
    auto speaker = speaker_style(l.presentation, style);
    const std::string_view mention = style.mentions ? std::string_view(l.presentation.mention) : std::string_view();
    const auto channel = channel_tag(l.presentation, style.tags);
    // A symbol replaces the tag only. Keep the tab's choice of full sentence or compact speaker and body.
    if (!cue.tag.empty()) out += cue.tag;
    else if (!channel.empty()) out += "[" + escape(channel) + "] ";
    if (!channel.empty() && !l.presentation.body.empty() && !l.presentation.speaker.empty()) {
        const bool link = name == l.presentation.speaker;
        out += speaker.label + styled_name(l.presentation.speaker, link, speaker.rgb) + ": ";
        speaker.name = {};
        if (link) name.clear();
        text = l.presentation.body;
    } else if (l.presentation.speaker.empty()) {
        out += speaker.label;
    }
    game::MqColorState colors(rgb & 0xffffff);
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t a = text.find('\x12', at);
        std::size_t b = a == std::string::npos ? std::string::npos : text.find('\x12', a + 1);
        if (b == std::string::npos) {
            add_colored(out, text.substr(at), name, speaker, mention, colors);
            break;
        }
        add_colored(out, text.substr(at, a - at), name, speaker, mention, colors);
        std::string tag(text.substr(a + 1, b - a - 1));
        if (!tag.empty() && tag.front() == '3') {
            const auto achievement = game::parse_achievement_chat_link(tag);
            std::string shown = achievement ? achievement->text : "Achievement";
            UiHost* h = state().host;
            const auto* catalog = h && h->conn && h->conn->achievements().catalog()
                ? &*h->conn->achievements().catalog() : nullptr;
            const auto parsed = achievement && catalog
                ? net::parse_achievement_link(achievement->metadata, *catalog) : std::nullopt;
            const auto* definition = parsed ? catalog->find(parsed->achievement_id) : nullptr;
            if (definition) {
                shown = definition->name;
                out += std::format("<a WndNotify=\"{},{}\" Color=\"#{:06x}\">{}</a>", kAchievementLink,
                    achievement_link_data(parsed->metadata), chat_link_colors().achievement, escape(shown));
            } else out += escape(shown);
            at = b + 1;
            continue;
        }
        auto link = game::parse_item_link(tag);
        if (link)
            out += std::format("<a WndNotify=\"27,{}\" Color=\"#{:06x}\">{}</a>", game::stml_link_data(tag),
                               chat_link_colors().item, escape(link->text));
        else
            out += std::format("<a WndNotify=\"27,{}\">{}</a>", game::stml_link_data(tag), escape(tag));
        at = b + 1;
    }
    for (std::size_t i = game::finish_mq_colors(colors).size(); i > 0; --i) out += "</c>";
    return out + "</c>";
}

std::string group_stml(const ui::ChatLine& l, TimestampFormat stamps, const ui::ChatVision& vision,
                       const chat_tabs::Formatting& style) {
    std::string out = timestamp_stml(l.time, stamps, style.stamp_color.value_or(0x8a8a8a)) +
        std::format("<c \"#{:06x}\"><a WndNotify=\"{},{}\">{}</a></c>",
                    ui::kChatGroupRgb, kChatGroupLink, l.seq, escape(l.group_label()));
    if (l.group_expanded)
        for (const auto& message : l.group_messages)
            out += "\n  " + line_stml(l, message, false, TimestampFormat::Off, vision);
    return out;
}

UiHost& host(lua_State* L) { return *static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1))); }

} // namespace

std::uint32_t user_color_rgb(int index) {
    load_colors(); // CDisplay::GetUserDefinedColor: an index outside 0..98 (here 0..152) reads colour 0
    return state().user[static_cast<std::size_t>(index >= 0 && index < game::kChatUserColorCount ? index : 0)];
}

std::uint32_t default_user_color_rgb(int index) {
    return kDefaultUserColors[static_cast<std::size_t>(index >= 0 && index < game::kChatUserColorCount ? index : 0)];
}

ui::ChatLinkColors chat_link_colors() {
    // COptionsWnd's Item Tags (eqstr 6270) and Achievement Tags (7506), independent of the message colour.
    if (!state().host || !state().host->game) return {};
    return {user_color_rgb(70), user_color_rgb(91)};
}

std::string_view extended_chat_color_name(int index) {
    return index >= 99 && index < game::kChatUserColorCount ?
        kExtendedColorNames[static_cast<std::size_t>(index - 99)] : std::string_view{};
}

void set_user_color(UiHost& host, int index, std::uint32_t rgb) {
    if (index < 0 || index >= game::kChatUserColorCount) return; // SetUserDefinedColor ignores the rest (0..98 there)
    load_colors();
    state().user[static_cast<std::size_t>(index)] = rgb & 0xffffff;
    ++state().colors; // (the chat windows' lines in the new colour: hs.ChatText's versions change)
    core::ui_revision::bump(core::ui_revision::Source::Chat);
    (void)host;
    // COptionsWnd::SaveColors: eqclient.ini [TextColors] User_<n>_Red / _Green / _Blue, here into the character's
    // chat.ini (the asset folder is only read).
    const std::filesystem::path& chat_ini = state().chat_ini;
    if (chat_ini.empty()) return;
    std::string base = std::format("User_{}_", index + 1);
    std::string red = base + "Red", green = base + "Green", blue = base + "Blue";
    save_chat_settings(chat_ini, "TextColors",
                       {{red, std::to_string((rgb >> 16) & 0xff)},
                        {green, std::to_string((rgb >> 8) & 0xff)},
                        {blue, std::to_string(rgb & 0xff)}});
}

// CChatWindowManager::GetRGBAFromIndex @0x6508a0: the basic colours below 256, the eqclient.ini user colours from 256
// (CDisplay::GetUserDefinedColor). Index 22 returns a code address in the original (not a colour); it is taken as
// the default here.
std::uint32_t chat_index_rgb(int index) {
    if (index > 0xff) return user_color_rgb(index - 256);
    switch (index) {
    case 0:
    case 10: return 0xf0f0f0;
    case 2: return 0x008000;
    case 4: return 0x0040ff;
    case 5: return 0xf000f0;
    case 6: return 0x808080;
    case 7: return 0xe0e0e0;
    case 12: return 0xa0a0a0;
    case 13: return 0xf00000;
    case 14: return 0x00f000;
    case 15: return 0xf0f000;
    case 16: return 0x0000f0;
    case 17: return 0x0000af;
    case 18: return 0x00f0f0;
    case 20: return 0x000000;
    case 21: return 0xf0a000;
    default: return 0x606060;
    }
}

std::string stml_escape(std::string_view text) { return escape(text); }

namespace {

// ---------------------------------------------------------------- the chat windows (CChatWindowManager)
//
// Up to 32 chat windows (CChatWindowManager::ChatWnd, NumWindows +0x80), window 0 the main one. Every line goes by
// its colour to one of the 57 chat channels (game/chat_windows.h; Hailstone's extended channels 57..107 after them)
// and from there to the one window ChannelMap gives it (the main window unless its Filters menu moved it); a line a
// window wrote itself (CChatWindow::AddOutputText: the menus' answers) shows only there. Each window keeps its name, the channel its plain typed text
// goes to (ChatChannel, with the tell target or the chat channel's index), its language, scrollbar and font.
//
// Hailstone's frames group chat windows as tabs. Routing and history use the logical windows, independent of
// which frame shows them. Temporary tell tabs normally share their own frame (Use Tell Windows).
//
// Kept in the character's UI ini as the original keeps them ([ChatManager] NumWindows, ChatWindow<n>_Name /
// _DefaultChannel / _ChatChannel / _TellTarget / _Scrollbar / _FontStyle / _LanguageId, LockedActiveWindow,
// ChannelMap<n>, HitMode<n>). ChatWindow<n>_Group and _TabOrder place tabs, and ChatGroup<n>_Selected and _Name
// describe the frame. Earlier profiles describe grouping and selection with ChatWindow<n>_Dock and _Up.

constexpr int kMaxChatWindows = chat_tabs::kMaxSlots;

struct ChatWnd {
    bool used = false;
    std::uint32_t serial = 0;   // the lines it wrote itself carry it (a later window in the slot has another)
    std::uint32_t destination = 0; // separate from the tab serial once the default channel or recipient changes
    std::uint32_t draft_serial() const { return destination ? destination : serial; }
    std::string name;           // its title (_Name)
    int channel = 8;            // +0x22c ChatChannel (8 say, 7 tell, 2 group, 0 guild, 5 OOC, 4 auction, 0xf raid,
                                // 0x14 a chat channel)
    int chat_index = 0;         // +0x230: the chat channel's index in the joined list
    std::string tell_target;    // +0x234 (a tell window's player; the chat channel's name /channel gave)
    bool scrollbar = true;      // the output's WindowStyle bit 0
    int font = 3;               // CChatWindow::SetChatFont's index
    // Hailstone: the tab's timestamp format (a kTimestampOptions value, _Timestamps). Empty: none of its own yet, so
    // the UI pack's old shared setting (chat.timestamps), which kept one format for every tab.
    std::string timestamps;
    chat_tabs::Formatting formatting;
    // Hailstone: the tab's own font face, a family of the UI font list (_FontFace). Empty: the UI's face.
    std::string face;
    int language = 0;           // +0x274
    bool tell = false;          // bIsTellWnd
    int group = 0;              // visible frame slot (1-based)
    bool flash = true;
    bool unread = false;
    std::optional<std::uint32_t> flash_color;
    std::optional<double> unread_at;
    std::uint64_t cleared = 0;  // ChatView::revision when cleared
    std::uint64_t tells_in = 0; // Hailstone: the tells from others routed to it (the modern tell window flashes)
    // What hs.ChatText shows of it (scan_windows): the first and last line's seq and the count, and a generation
    // that changes whenever its lines change in another way than lines added at the end or leaving from the front.
    std::uint64_t gen = 0, first = 0, last = 0;
    std::size_t count = 0, raw_count = 0;
};

struct ChatGroup {
    std::vector<int> tabs;      // stable logical slots in display order (1-based)
    std::string name;           // an explicit frame title, independent of tab labels
    int selected = 0;           // logical slot (1-based)
    bool select = false;
    std::uint32_t serial = 0;   // guards dialogs targeting a reused frame slot
    std::uint64_t last_message = 0; // newest live arrival in any tab, independent of unread flashes
    std::uint64_t last_visible_message = 0; // newest arrival in the tab selected when the line was routed
};

// Keep positions, never pointers into lines that can expire between draws. One search is shared by
// the chat frames. Its matching entries stay in arrival order, like the log and each tab's index.
struct ChatSearchView {
    struct Match {
        std::uint64_t seq;
        std::size_t part, start;
        int window;
    };
    std::vector<Match> matches;
    std::string query;
    const ui::ChatView* source = nullptr;
    std::uint64_t revision = 0, serial = 0, settings = 0, colors = 0, catalog = 0;
    std::size_t size = 0;
    lua_Integer first = 0, limit = 0;
    ui::ChatVision vision;
};

struct ChatManager {
    std::array<ChatWnd, kMaxChatWindows> wnd{};
    std::array<ChatGroup, kMaxChatWindows> groups{};
    int num_windows = 1;        // NumWindows: the slots below it are in use or freed
    int active = 0;             // CurrentActive
    int locked = 0;             // LockedActive (Always Chat Here; -1: none); the main window by default (set_locked)
    std::array<int, game::kChatChannelCount> channel_map{}; // the window of each channel
    std::array<int, game::kChatHitModeCount> hit_modes{};
    game::SpellHitModes spell_hit_modes{};
    int default_channel = 8;    // eqclient.ini [Defaults] DefaultChannel
    bool tell_windows = false;
    bool full_context_menus = false; // Modern's right-click menu, when the pack offers the manager
    bool show_search_button = true;
    std::uint64_t serial = 1;   // bumped by every change (every window's hs.ChatText version changes)
    std::uint64_t settings_revision = 1; // ManagerState reads the layout without caching or walking chat lines
    std::uint32_t next_serial = 1;
    ChatSearchView search;
    std::uint64_t search_version = 0;
    const ui::ChatView* scanned = nullptr; // what scan_windows last looked at
    std::uint64_t scanned_revision = 0, scanned_serial = 0, scanned_colors = 0, scanned_class_colors = 0,
                  scanned_achievement_catalog = 0;
    std::uint64_t scanned_groups = 0;
    ui::ChatVision scanned_vision;
    std::size_t scanned_size = 0;
    std::uint64_t next_gen = 1;                             // ChatWnd::gen's source (never reset)
    ui::UiIni* ini = nullptr;

    ChatManager() { reset(); }
    void reset() {
        search = {};
        wnd = {};
        groups = {};
        wnd[0].used = true;
        wnd[0].serial = next_serial++;
        wnd[0].group = 1;
        groups[0].tabs = {1};
        groups[0].selected = 1;
        groups[0].serial = next_serial++;
        num_windows = 1;
        active = 0;
        locked = 0;
        channel_map.fill(0);
        hit_modes.fill(0);
        spell_hit_modes.fill(0);
        tell_windows = false;
        full_context_menus = false;
        show_search_button = true;
        ++serial;
        ++settings_revision;
    }
};

ChatManager& manager() {
    static ChatManager m;
    return m;
}

ChatWnd& wnd(int w) { return manager().wnd[static_cast<std::size_t>(w)]; }
bool used(int w) { return w >= 0 && w < kMaxChatWindows && wnd(w).used; }

bool valid_slot(int slot) { return slot >= 1 && slot <= kMaxChatWindows; }
ChatGroup& group_at(int slot) { return manager().groups[static_cast<std::size_t>(slot - 1)]; }
bool group_used(int slot) { return valid_slot(slot) && !group_at(slot).tabs.empty(); }

UiHost* chat_host() { return state().host; }

std::string eqstr(std::uint32_t id, std::vector<std::string> args = {}) {
    UiHost* h = chat_host();
    return h && h->conn ? h->conn->strings().format(id, args) : std::string();
}

// Tells in their own windows: UI [Main] UseTellWindows (0xde0d58, CDisplay's ReadUIINIBool, off by default), the
// Options window's box, which msg_new_text @0x4c0080 reads before CEverQuest::DoTellWindow. The character's option
// once a character is chosen; the layout's [ChatManager] TellWindows before.
net::GameConnection* character_conn() {
    UiHost* h = chat_host();
    return h && h->conn && !h->conn->character_name().empty() ? h->conn : nullptr;
}
bool tell_windows_on() {
    if (net::GameConnection* c = character_conn()) return c->client_option(game::ClientOption::UseTellWindows);
    return manager().tell_windows;
}

bool iequal(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

// The tab's timestamp format: its own, else the UI pack's old shared one (chat.timestamps), else none.
TimestampFormat tab_timestamps(int w) {
    if (!wnd(w).timestamps.empty()) return timestamp_format(wnd(w).timestamps);
    const UiHost* h = chat_host();
    return h && h->layout_setting ? timestamp_format(h->layout_setting(kTimestampSetting)) : TimestampFormat::Off;
}

// The window's settings under ChatWindow<n>_ (CChatWindow_SaveSettings @0x655d10) and the tabs' keys.
void save_window(ui::UiIni& ini, int w) {
    const ChatWnd& c = wnd(w);
    std::string k = std::format("ChatWindow{}_", w);
    auto put = [&](const std::string& key, const std::string& v) { ini.put("ChatManager", k + key, v); };
    put("LanguageId", std::to_string(c.language));
    put("DefaultChannel", std::to_string(c.channel));
    put("ChatChannel", std::to_string(c.chat_index));
    put("TellTarget", c.tell_target);
    put("Scrollbar", c.scrollbar ? "1" : "0");
    put("FontStyle", std::to_string(c.font));
    put("Name", c.name);
    put("Group", std::to_string(c.group));
    const auto& tabs = group_at(c.group).tabs;
    put("TabOrder", std::to_string(std::find(tabs.begin(), tabs.end(), w + 1) - tabs.begin()));
    put("Highlight", c.flash ? "1" : "0");
    if (c.flash_color) put("HighlightColor", std::to_string(*c.flash_color));
    else ini.erase("ChatManager", k + "HighlightColor");
    if (!c.timestamps.empty()) put("Timestamps", c.timestamps);
    else ini.erase("ChatManager", k + "Timestamps");
    const auto& style = c.formatting;
    const auto format_option = [&](const std::string& name, int value) {
        if (value) put(name, std::to_string(value));
        else ini.erase("ChatManager", k + name);
    };
    format_option("ShowLevel", style.show_level);
    format_option("ClassLabel", static_cast<int>(style.class_label));
    format_option("ClassColor", style.class_color);
    format_option("HighlightMentions", style.mentions);
    format_option("ChannelTags", static_cast<int>(style.tags));
    if (style.stamp_color) put("StampColor", std::to_string(*style.stamp_color));
    else ini.erase("ChatManager", k + "StampColor");
    if (!c.face.empty()) put("FontFace", c.face);
    else ini.erase("ChatManager", k + "FontFace");
}

// CChatWindowManager::SaveChatSettings @0x64fe40. The original counts NumWindows less its tell windows, which then
// load in the place of the windows after them; tell windows are not kept here, and an unused slot's keys go.
void save_manager(ui::UiIni& ini) {
    ChatManager& m = manager();
    ini.put("ChatManager", "TellWindows", tell_windows_on() ? "1" : "0");
    ini.put("ChatManager", "FullContextMenus", m.full_context_menus ? "1" : "0");
    ini.put("ChatManager", "ShowSearchButton", m.show_search_button ? "1" : "0");
    int last = 0;
    for (int w = 1; w < m.num_windows; ++w)
        if (used(w) && !wnd(w).tell) last = w;
    ini.put("ChatManager", "NumWindows", std::to_string(last));
    ini.put("ChatManager", "LockedActiveWindow", std::to_string(used(m.locked) && !wnd(m.locked).tell ? m.locked : -1));
    for (int w = 0; w < kMaxChatWindows; ++w) {
        if (used(w) && !wnd(w).tell) {
            save_window(ini, w);
            continue;
        }
        if (w == 0) continue;
        ini.erase("ChatManager", std::format("ChatWindow{}_Language", w));
        ini.erase("ChatManager", std::format("ChatWindow{}_LanguageId", w));
        ini.erase("ChatManager", std::format("ChatWindow{}_Group", w));
        ini.erase("ChatManager", std::format("ChatWindow{}_TabOrder", w));
        ini.erase("ChatManager", std::format("ChatWindow{}_Highlight", w));
        ini.erase("ChatManager", std::format("ChatWindow{}_HighlightColor", w));
        ini.erase("ChatManager", std::format("ChatWindow{}_Timestamps", w));
        for (const auto* option : {"ShowLevel", "ClassLabel", "ClassColor", "HighlightMentions", "ChannelTags", "StampColor"})
            ini.erase("ChatManager", std::format("ChatWindow{}_{}", w, option));
        ini.erase("ChatManager", std::format("ChatWindow{}_FontFace", w));
    }
    for (int g = 1; g <= kMaxChatWindows; ++g) {
        const auto& group = group_at(g);
        const std::string key = std::format("ChatGroup{}_", g);
        const auto first = std::find_if(group.tabs.begin(), group.tabs.end(), [](int slot) { return !wnd(slot - 1).tell; });
        if (first == group.tabs.end()) {
            ini.erase("ChatManager", key + "Selected");
            ini.erase("ChatManager", key + "Name");
            continue;
        }
        const int selected = wnd(group.selected - 1).tell ? *first : group.selected;
        ini.put("ChatManager", key + "Selected", std::to_string(selected));
        if (group.name.empty()) ini.erase("ChatManager", key + "Name");
        else ini.put("ChatManager", key + "Name", group.name);
    }
    for (int ch = 0; ch < game::kChatChannelCount; ++ch) {
        int w = m.channel_map[static_cast<std::size_t>(ch)];
        ini.put("ChatManager", std::format("ChannelMap{}", ch), std::to_string(used(w) && !wnd(w).tell ? w : 0));
    }
    for (int i = 0; i < game::kChatHitModeCount; ++i)
        ini.put("ChatManager", std::format("HitMode{}", i), std::to_string(m.hit_modes[static_cast<std::size_t>(i)]));
    for (std::size_t i = 0; i < m.spell_hit_modes.size(); ++i)
        ini.put("ChatManager", std::format("SpellHitMode{}", i), std::to_string(m.spell_hit_modes[i]));
}

void save_manager() {
    if (auto* ini = manager().ini) save_manager(*ini);
    chat_tabs::settings_changed();
}

// The faces the tabs use, each once, to the client when they differ from the last told (UiHost::chat_font_faces).
void sync_font_faces(bool always = false) {
    static std::vector<std::string> told;
    std::vector<std::string> faces;
    for (int w = 0; w < kMaxChatWindows; ++w) {
        const ChatWnd& c = wnd(w);
        if (!c.used || c.face.empty()) continue;
        if (std::find_if(faces.begin(), faces.end(), [&c](const std::string& f) { return iequals(f, c.face); }) ==
            faces.end())
            faces.push_back(c.face);
    }
    if (!always && faces == told) return;
    told = faces;
    if (UiHost* h = chat_host(); h && h->chat_font_faces) h->chat_font_faces(faces);
}

void changed() {
    ++manager().serial;
    save_manager();
    sync_font_faces();
}

// A face name as hs.ChatSetFontFace and the ini take it: at most 128 bytes, no control characters; else none.
std::string font_face_name(std::string_view face) {
    if (face.size() > 128) return {};
    for (char ch : face)
        if (static_cast<unsigned char>(ch) < 32) return {};
    return std::string(face);
}

void set_tab_timestamps(int w, TimestampFormat format) {
    wnd(w).timestamps = std::string(timestamp_value(format));
    changed();
    core::ui_revision::bump(core::ui_revision::Source::Chat);
}

// The categories ReportHit_* reads (the first six native modes) and the separate spell modes go to the connection.
void push_hit_modes() {
    UiHost* h = chat_host();
    if (!h || !h->conn) return;
    game::HitModes modes{};
    for (std::size_t i = 0; i < modes.size(); ++i) modes[i] = manager().hit_modes[i];
    h->conn->set_hit_modes(modes);
    h->conn->set_spell_hit_modes(manager().spell_hit_modes);
}

// Keep Lua's existing category 7 = ALL; Hailstone's spell categories start at 8.
std::string hit_category_name(int category) {
    if (category < 6) return eqstr(game::hit_category_eqstr(category));
    if (category == 6) return eqstr(game::kStrAll);
    return std::string(game::spell_hit_category_name(category - 7));
}

int hit_mode_value(int category) {
    const auto& m = manager();
    if (category < 6) return m.hit_modes[static_cast<std::size_t>(category)];
    if (category > 6) return m.spell_hit_modes[static_cast<std::size_t>(category - 7)];
    const int mode = m.hit_modes[0];
    for (std::size_t i = 1; i < game::HitModes{}.size(); ++i)
        if (m.hit_modes[i] != mode) return -1;
    for (auto spell_mode : m.spell_hit_modes)
        if (spell_mode != mode) return -1;
    return mode;
}

void set_hit_mode(int category, int mode) {
    auto& m = manager();
    if (category < 6) m.hit_modes[static_cast<std::size_t>(category)] = mode;
    else if (category > 6) m.spell_hit_modes[static_cast<std::size_t>(category - 7)] = mode;
    else {
        m.hit_modes.fill(mode);
        m.spell_hit_modes.fill(mode);
    }
    push_hit_modes();
    changed();
}

// The colour a line goes by: its own, else its channel's user colour.
std::uint32_t color_of(const ui::ChatLine& l) {
    if (l.color) return l.color;
    using C = ui::ChatChannel;
    switch (l.channel) {
    case C::Say: return 256;
    case C::Tell: return 257;
    case C::Group: return 258;
    case C::Guild: return 259;
    case C::OOC: return 260;
    case C::Auction: return 261;
    case C::Shout: return 262;
    case C::Emote: return 263;
    case C::Spell: return 264;
    case C::Combat: return 265;
    case C::Raid: return 327;
    case C::Error: return 13;
    default: return 273;
    }
}

int routed_window(const ui::ChatLine& line) {
    // Hailstone: a plugin's or script's own line goes by its own channel, whatever colour it was written in.
    // Hailstone: a line with a route of its own (a stock server's DoT ticks, game::chat_channel_of_message) by that.
    // While the player has left that channel on the main window (where every channel starts), the line goes where
    // its colour's channel goes, so a stock server's DoT ticks stay with Other Messages until their own channels are
    // moved (docs/mechanics.md "Extended chat routing").
    const auto& map = manager().channel_map;
    const auto by_color = game::chat_channel_of_color(static_cast<std::int32_t>(color_of(line)));
    const auto channel = line.from_code ? game::kChatChannelCode : line.route >= 0 ? line.route : by_color;
    int window = map[static_cast<std::size_t>(channel)];
    if (!line.from_code && line.route >= 0 && window == 0) window = map[static_cast<std::size_t>(by_color)];
    return used(window) ? window : 0;
}

int tell_window_of(const std::string& peer) {
    for (int w = 1; w < kMaxChatWindows; ++w)
        if (used(w) && wnd(w).tell && iequal(wnd(w).tell_target, peer)) return w;
    return -1;
}

bool is_tell_line(const ui::ChatLine& l) {
    return !l.peer.empty() && game::chat_channel_of_color(static_cast<std::int32_t>(color_of(l))) == 1;
}

// A tell from another player: not our own tell's echo, "You told %1, '%2'" in colour 308 (0x134;
// GameConnection::handle_channel_message).
bool is_incoming_tell(const ui::ChatLine& l) { return is_tell_line(l) && color_of(l) != 308; }

// The window a line went to (its serial, sync_lines); the lines from before the layout, the main window. -1: its
// window was closed.
int window_of_line(const ui::ChatLine& l) {
    if (!l.window) return 0;
    for (int w = 0; w < kMaxChatWindows; ++w)
        if (used(w) && wnd(w).serial == l.window) return w;
    return -1;
}

// Each tab's entries stay in sequence order through trimming, even when other tabs' lines are interleaved.
auto after_seq(const ui::ChatLines::Tab& rows, std::uint64_t seq) {
    if (rows.empty() || rows.front().line->seq > seq) return rows.begin();
    return std::upper_bound(rows.begin(), rows.end(), seq, [](std::uint64_t key, const auto& entry) {
        return key < entry.line->seq;
    });
}

void note_tab_update(int w, std::uint64_t seq, double now) {
    ChatWnd& c = wnd(w);
    if (seq <= c.cleared) return;
    auto& group = group_at(c.group);
    group.last_message = std::max(group.last_message, seq);
    if (group.selected == w + 1) {
        group.last_visible_message = std::max(group.last_visible_message, seq);
        return;
    }
    c.unread = true;
    if (!c.flash) return;
    // The first unread message starts the pulse; later ones leave it alone, during it and after it, while the tab
    // stays highlighted. A busy tab would otherwise blink again with every line and never settle. Selecting the
    // tab (or clearing it) ends it, and the next message after that pulses again.
    if (!c.unread_at) c.unread_at = now;
}

double tab_clock() { return ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0; }

// CChatWindow::AddOutputText: a line in this window alone.
void window_text(int w, const std::string& text, std::uint32_t color) {
    UiHost* h = chat_host();
    if (!h || !h->chat || !h->chat->max_lines || !used(w)) return;
    h->chat->add(ui::ChatChannel::System, text, 0, color);
    h->chat->lines.back().window = wnd(w).serial;
    note_tab_update(w, h->chat->lines.back().seq, tab_clock());
}

// CEverQuest::dsp_chat: a routed line.
void dsp_chat(const std::string& text, std::uint32_t color) {
    UiHost* h = chat_host();
    if (h && h->chat) h->chat->add(ui::ChatChannel::System, text, 0, color);
}

int conn_language() {
    UiHost* h = chat_host();
    return h && h->conn ? static_cast<int>(h->conn->chat_language()) : 0;
}

// CChatWindowManager_CreateNewChatWindow @0x6546f0: the first free slot, else a new one up to 32 (else eqstr 6648 in
// the main window, colour 13, unless `quiet`); "Chat <n>", the manager's default channel and the language in use.
// -1 when full.
int create_window(bool quiet = false) {
    ChatManager& m = manager();
    int w = -1;
    for (int i = 1; i < m.num_windows; ++i)
        if (!used(i)) {
            w = i;
            break;
        }
    if (w < 0) {
        if (m.num_windows >= kMaxChatWindows) {
            if (!quiet) window_text(0, eqstr(game::kStrNoMoreChatWindows), 13);
            return -1;
        }
        w = m.num_windows++;
    }
    ChatWnd& c = wnd(w);
    c = {};
    c.used = true;
    c.serial = m.next_serial++;
    c.name = std::format("{} {}", eqstr(game::kStrChat), w);
    c.channel = m.default_channel;
    c.language = conn_language();
    return w;
}

// A logical window's visible group (1-based), and the group's selected logical window (0-based).
int host_of(int w) { return used(w) ? wnd(w).group : 0; }
int up_of(int host) { return group_used(host) ? group_at(host).selected - 1 : -1; }
bool tell_group(int host) {
    return group_used(host) && std::all_of(group_at(host).tabs.begin(), group_at(host).tabs.end(),
                                          [](int tab) { return wnd(tab - 1).tell; });
}

// Prefer the old frame number where possible, so unchanged layouts keep their positions.
int vacant_group(int preferred) {
    if (valid_slot(preferred) && !group_used(preferred)) return preferred;
    for (int g = 1; g <= kMaxChatWindows; ++g)
        if (!group_used(g)) return g;
    return 0;
}

void select_tab(int host, int tab) {
    ChatGroup& group = group_at(host);
    group.select = group.select || group.selected != tab;
    group.selected = tab;
    auto& c = wnd(tab - 1);
    c.unread = false;
    c.unread_at.reset();
}

void insert_tab(int host, int tab) {
    ChatGroup& group = group_at(host);
    if (group.tabs.empty()) {
        group.serial = manager().next_serial++;
        group.name = wnd(tab - 1).tell ? "Tells" : wnd(tab - 1).name;
    }
    group.tabs.push_back(tab);
    wnd(tab - 1).group = host;
    if (group.selected == 0) select_tab(host, tab);
}

void remove_tab(int host, int tab) {
    auto& group = group_at(host);
    const auto pos = std::find(group.tabs.begin(), group.tabs.end(), tab);
    const auto next = group.tabs.erase(pos);
    if (group.tabs.empty()) group = {};
    else if (group.selected == tab) select_tab(host, next == group.tabs.end() ? group.tabs.back() : *next);
}

// CChatWindow::Deactivate @0x655780: channels from closed tabs return to Main Chat, and its logical slot is freed.
void free_tab(int w) {
    ChatManager& m = manager();
    for (int& c : m.channel_map)
        if (c == w) c = 0;
    if (m.locked == w) m.locked = 0; // (the original: -1; Hailstone's default lock, set_locked)
    const int host = wnd(w).group;
    remove_tab(host, w + 1);
    wnd(w) = {};
    if (m.active == w) m.active = group_used(host) ? up_of(host) : 0;
}

// GetActiveChatWindow @0x650460: the locked one, else the current one.
int active_window() {
    ChatManager& m = manager();
    int w = m.locked >= 0 ? m.locked : m.active;
    return used(w) ? w : 0;
}

// SetActiveChatWindow (OnSetFocus, the input's focus).
void set_active(int w) {
    if (used(w)) manager().active = w;
}

// Always Chat Here (menu id 0x2b) ticked: the window is the locked one, GetActiveChatWindow's first choice, so Enter
// and the chat keys start a line there whichever window was clicked last (a click into another window's input still
// types there). Toggling says eqstr 15011 / 15010 in the window (colour 10).
// A Hailstone difference: the original has no lock until one is ticked (LockedActiveWindow -1), and unticking drops
// it. Here the main window is the locked one by default (a character with no LockedActiveWindow key, a freed locked
// window, another window unticked), so Enter goes to the main window until another is picked; unticking the main
// window itself drops the lock, which leaves the original's last-clicked window.
void set_locked(int w, bool on) {
    ChatManager& m = manager();
    if (!used(w) || (m.locked == w) == on) return;
    m.locked = on ? w : (w == 0 ? -1 : 0);
    window_text(w, eqstr(on ? game::kStrChatHereOn : game::kStrChatHereOff), 10);
    changed();
}

// The player's tell window, made when missing as a tab of the first one (the tab that is up stays; this one shows it
// has lines). -1 when no window is free.
int tell_window(const std::string& peer) {
    int w = tell_window_of(peer);
    if (w >= 0 || (w = create_window(true)) < 0) return w;
    int host = 1;
    while (host <= kMaxChatWindows && !tell_group(host)) ++host;
    ChatWnd& c = wnd(w);
    c.tell = true;
    c.name = peer;
    c.channel = 7;
    c.tell_target = peer;
    if (host > kMaxChatWindows) host = vacant_group(w + 1);
    insert_tab(host, w + 1);
    ++manager().serial; // tell tabs live only for the session
    chat_tabs::settings_changed();
    return w;
}

// The lines that came since the last look go to their windows (CChatWindowManager::AddText: ChannelMap
// [GetChannelFromColor(colour)]); with tell windows on, a tell goes to its player's tell window instead (CEverQuest::
// DoTellWindow), made when missing as a tab of the first one. A line keeps its window.
void sync_lines(ui::ChatView& v, bool before_layout = false) {
    auto& lines = v.lines;
    if (!lines.pending() && lines.size() <= v.max_lines) return;
    if (!v.max_lines) return lines.clear();
    const double now = tab_clock();
    while (lines.pending()) {
        auto& l = lines.next();
        if (!l.window) {
            // Pre-layout lines belonged to Main before tabs loaded. Restored and direct output already have a serial.
            int w = -1;
            if (before_layout) w = 0;
            else if (tell_windows_on() && is_tell_line(l)) {
                w = tell_window(l.peer);
                if (w >= 0 && is_incoming_tell(l)) ++wnd(w).tells_in;
            }
            if (w < 0) w = routed_window(l);
            l.window = wnd(w).serial;
            if (!before_layout) note_tab_update(w, l.seq, now);
        }
        lines.commit(kWindowLines);
    }
    // Closed tabs can still be in the log. If they fill the space a new tab needs, retire their oldest
    // lines first. With the normal limit, 32 full active tabs fit exactly after per-tab trimming.
    if (lines.size() > v.max_lines) {
        for (auto it = lines.begin(); it != lines.end() && lines.size() > v.max_lines;) {
            const auto& line = *it++;
            if (window_of_line(line) < 0) lines.drop_oldest(line.window);
        }
        while (lines.size() > v.max_lines) lines.drop_oldest(lines.front().window);
    }
}

void sync_current_chat() {
    if (UiHost* h = chat_host(); h && h->chat) sync_lines(*h->chat);
}

void set_tell_windows(bool on) {
    sync_current_chat(); // apply the change from the next tell on
    manager().tell_windows = on;
    // The Options window's Use Tell Windows box shares this setting.
    if (net::GameConnection* c = character_conn())
        c->change_client_option(game::ClientOption::UseTellWindows, on ? 1 : 0);
    changed();
}

// Existing calls take the displayed frame slot. A docked logical slot was also accepted as an alias.
int group_arg(lua_State* L, int arg) {
    const lua_Integer value = luaL_checkinteger(L, arg);
    if (value < 1 || value > kMaxChatWindows) return 0;
    const int slot = static_cast<int>(value);
    return group_used(slot) ? slot : host_of(slot - 1);
}

int tab_arg(lua_State* L, int arg, int host, bool optional = false) {
    if (optional && lua_isnoneornil(L, arg)) return up_of(host) + 1;
    const lua_Integer pos = luaL_checkinteger(L, arg);
    if (!group_used(host)) return 0;
    const auto& tabs = group_at(host).tabs;
    if (pos < 1 || pos > static_cast<lua_Integer>(tabs.size())) return 0;
    return tabs[static_cast<std::size_t>(pos - 1)];
}

// The tab that is up in the window of a slot (its own window for a slot that is not a tab), or -1.
int up_window(lua_State* L, int arg) {
    return up_of(group_arg(L, arg));
}

// The first and last visible sequence and counts come from each tab's index. Losing rows without an
// append needs a new generation, as do changes to settings, colours and the content of existing groups.
void scan_windows(const ui::ChatView& v, int w_asked) {
    ChatManager& m = manager();
    const auto* h = state().host;
    const auto catalog = h && h->conn ? h->conn->achievements().catalog_token() : 0;
    const auto class_colors = h ? h->class_colors.revision() : 0;
    const auto vision = ui::chat_vision();
    bool fresh = m.scanned != &v || m.scanned_serial != m.serial || m.scanned_colors != state().colors ||
        m.scanned_class_colors != class_colors || m.scanned_achievement_catalog != catalog || m.scanned_vision != vision;
    const bool groups_changed = m.scanned_groups != v.group_revision;
    if (!fresh && !groups_changed && m.scanned_revision == v.revision &&
        m.scanned_size == v.lines.size() && wnd(w_asked).gen) return;
    for (auto& c : m.wnd) {
        if (!c.used) continue;
        const auto& rows = v.lines.tab(c.serial);
        const auto begin = after_seq(rows, c.cleared);
        const auto count = static_cast<std::size_t>(rows.end() - begin);
        const auto first = count ? begin->line->seq : 0;
        const auto last = count ? rows.back().line->seq : 0;
        const bool changed_group = groups_changed && std::any_of(begin, rows.end(), [](const auto& row) {
            return !row.line->group_messages.empty();
        });
        if (fresh || changed_group || !c.gen || last < c.last ||
            (last == c.last && (first != c.first || count != c.count)))
            c.gen = m.next_gen++;
        c.first = first;
        c.last = last;
        c.count = count;
        c.raw_count = count ? rows.back().raw_end() - begin->raw_before : 0;
    }
    m.scanned = &v;
    m.scanned_revision = v.revision;
    m.scanned_serial = m.serial;
    m.scanned_colors = state().colors;
    m.scanned_vision = vision;
    m.scanned_class_colors = class_colors;
    m.scanned_achievement_catalog = catalog; // existing links revalidate after catalog replacement/retirement
    m.scanned_groups = v.group_revision;
    m.scanned_size = v.lines.size();
}

// ---------------------------------------------------------------- the menus (CChatWindowManager::InitContextMenu)

using Row = UiHost::MenuRow;

Row separator() {
    Row r;
    r.separator = true;
    return r;
}

Row disabled(Row r) {
    r.enabled = false;
    r.rgb = UiHost::kMenuDisabledRgb;
    return r;
}

// A menu row acts on window `w` only while that window is still the one it was opened for.
std::function<void()> on_window(int w, std::function<void(int)> fn) {
    std::uint32_t serial = wnd(w).serial;
    return [w, serial, fn = std::move(fn)] {
        if (used(w) && wnd(w).serial == serial) fn(w);
    };
}

std::function<void()> on_group(int host, std::function<void(int)> fn) {
    const std::uint32_t serial = group_at(host).serial;
    return [host, serial, fn = std::move(fn)] {
        if (group_used(host) && group_at(host).serial == serial) fn(host);
    };
}

Row action(std::string text, std::function<void()> act, bool enabled = true, bool check = false) {
    Row row;
    row.text = std::move(text);
    row.act = std::move(act);
    row.check = check;
    return enabled ? std::move(row) : disabled(std::move(row));
}

Row submenu_row(std::string text, std::function<std::vector<Row>()> children, bool enabled = true) {
    Row row;
    row.text = std::move(text);
    row.submenu = std::move(children);
    return enabled ? std::move(row) : disabled(std::move(row));
}

std::vector<std::string> joined_channels() {
    UiHost* h = chat_host();
    std::vector<std::string> out = h && h->conn ? h->conn->chat_channels() : std::vector<std::string>{};
    if (out.size() > 10) out.resize(10);
    return out;
}

std::string filter_label(std::uint32_t id, std::string_view fallback) {
    UiHost* h = chat_host();
    if (id && h && h->conn && h->conn->strings().has(id)) return eqstr(id);
    return fallback.empty() ? eqstr(id) : std::string(fallback);
}

std::string filter_group_text(game::ChatFilterMenu menu) {
    if (menu == game::ChatFilterMenu::Filters) return filter_label(game::kStrFilters, "Filters");
    for (const auto& group : game::chat_filter_groups())
        if (group.menu == menu) return filter_label(group.eqstr, group.label);
    return {};
}

game::ChatFilterMenu filter_group_parent(game::ChatFilterMenu menu) {
    for (const auto& group : game::chat_filter_groups())
        if (group.menu == menu) return group.parent;
    return game::ChatFilterMenu::Filters;
}

// An item's localized or native label, or the joined chat channel's name.
std::string filter_text(const game::ChatFilterItem& it, const std::vector<std::string>& joined) {
    if (it.eqstr || !it.label.empty()) return filter_label(it.eqstr, it.label);
    std::size_t k = static_cast<std::size_t>(it.channel - game::kChatChannelFirstServer);
    return k < joined.size() ? joined[k] : eqstr(game::kStrFilterNumbered, {std::to_string(it.channel)});
}

// WndNotification ids 100..0x9c: the channel moves to the window, or back to the main window when it is there;
// "<item> will go to this window." / "... the main window." in the window.
void toggle_channel(int w, int channel, const std::string& text) {
    ChatManager& m = manager();
    int& c = m.channel_map[static_cast<std::size_t>(channel)];
    bool here = c == w;
    c = here ? 0 : w;
    window_text(w, text + " " + eqstr(here ? game::kStrFilterMain : game::kStrFilterHere), 10);
    changed();
}

// ALL (0x9d..0xa0): every channel of the menu to the window.
void all_channels(int w, game::ChatFilterMenu menu) {
    ChatManager& m = manager();
    std::size_t joined = joined_channels().size();
    for (const auto& it : game::chat_filter_items()) {
        if (it.menu != menu) continue;
        if (menu == game::ChatFilterMenu::ChatChannel &&
            static_cast<std::size_t>(it.channel - game::kChatChannelFirstServer) >= joined)
            continue;
        m.channel_map[it.channel] = w;
    }
    std::uint32_t message = game::chat_filter_all_eqstr(menu);
    window_text(w, message ? eqstr(message) :
        std::format("{} channels will now filter to this window.", filter_group_text(menu)), 10);
    changed();
}

void hide_channels(int w, game::ChatFilterMenu menu) {
    auto& channels = manager().channel_map;
    for (const auto& it : game::chat_filter_items())
        if (it.menu == menu && channels[it.channel] == w) channels[it.channel] = 0;
    changed();
}

std::vector<Row> filter_menu(int w, game::ChatFilterMenu menu) {
    std::vector<Row> rows;
    auto joined = joined_channels();
    const ChatManager& m = manager();
    auto add_items = [&](auto pred) {
        for (const auto& it : game::chat_filter_items()) {
            if (it.menu != menu || !pred(it)) continue;
            if (menu == game::ChatFilterMenu::ChatChannel &&
                static_cast<std::size_t>(it.channel - game::kChatChannelFirstServer) >= joined.size())
                continue;
            Row r;
            r.text = filter_text(it, joined);
            r.check = m.channel_map[it.channel] == w;
            int channel = it.channel;
            std::string text = r.text;
            r.act = on_window(w, [channel, text](int win) { toggle_channel(win, channel, text); });
            rows.push_back(std::move(r));
        }
    };
    auto submenu = [&](game::ChatFilterMenu sub, bool enabled) {
        Row r;
        r.text = filter_group_text(sub);
        if (!enabled) return disabled(std::move(r));
        r.submenu = [w, sub, serial = wnd(w).serial] {
            return used(w) && wnd(w).serial == serial ? filter_menu(w, sub) : std::vector<Row>{};
        };
        return r;
    };
    auto add_submenus = [&](game::ChatFilterMenu parent) {
        for (const auto& group : game::chat_filter_groups())
            if (group.parent == parent && group.menu != game::ChatFilterMenu::Extended)
                rows.push_back(submenu(group.menu, group.menu != game::ChatFilterMenu::ChatChannel || !joined.empty()));
    };
    if (menu == game::ChatFilterMenu::Filters) {
        // (Hailstone's Plugins and Scripts item after System Messages, before the submenus)
        auto first = [](const game::ChatFilterItem& it) {
            return it.channel <= 8 || it.channel == 49 || it.channel == game::kChatChannelCode;
        };
        add_items(first);
        add_submenus(menu); // Chat Channel, Melee, Spells
        add_items([first](const game::ChatFilterItem& it) { return !first(it); });
    } else {
        add_submenus(menu); // (Hailstone's extended submenus)
        add_items([](const game::ChatFilterItem&) { return true; });
    }
    // ALL (0x9d..0xa0): the menu's last row, as InitContextMenu @0x6513c0 adds it.
    rows.push_back(action(filter_label(game::kStrAll, "ALL"), on_window(w, [menu](int win) { all_channels(win, menu); })));
    // Hailstone: Hide All, the menu's channels that are in this window back to the main window (the original has
    // only ALL). Then the extended channels' submenu after the original menu, so the rows above are InitContextMenu's.
    rows.push_back(action("Hide All", on_window(w, [menu](int win) { hide_channels(win, menu); })));
    if (menu == game::ChatFilterMenu::Filters) rows.push_back(submenu(game::ChatFilterMenu::Extended, true));
    return rows;
}

// Changing the default must invalidate pending drafts without orphaning the tab's history.
void set_destination(ChatWnd& c, int channel, int index, const std::string& target) {
    const bool named = channel == 7 || channel == 0x14;
    if (c.channel != channel || (named && c.tell_target != target)) c.destination = manager().next_serial++;
    c.channel = channel;
    if (named) c.tell_target = target;
    if (channel == 0x14) c.chat_index = index;
}

// Ids 200..0xd9: the window's channel; "<item> is now the default channel for this window."
void set_default(int w, int channel, int index, const std::string& text) {
    std::string target;
    if (channel == 0x14) {
        auto joined = joined_channels();
        if (index >= 0 && static_cast<std::size_t>(index) < joined.size()) target = joined[static_cast<std::size_t>(index)];
    }
    if (channel == 7) target = "a"; // as the original sets it (the item is disabled)
    set_destination(wnd(w), channel, index, target);
    window_text(w, text + eqstr(game::kStrDefaultChannelSet), 10);
    changed();
}

std::vector<Row> channel_menu(int w) {
    std::vector<Row> rows;
    const ChatWnd& c = wnd(w);
    bool checked = false;
    for (const auto& it : game::chat_default_items()) {
        Row r;
        r.text = eqstr(it.eqstr);
        // CheckKind: the item of the window's channel (the first match)
        r.check = !checked && c.channel == it.channel;
        checked = checked || r.check;
        int channel = it.channel;
        std::string text = r.text;
        r.act = on_window(w, [channel, text](int win) { set_default(win, channel, 0, text); });
        rows.push_back(it.enabled ? std::move(r) : disabled(std::move(r)));
    }
    auto joined = joined_channels();
    Row sub;
    sub.text = eqstr(game::kStrFilterChatChannel);
    if (joined.empty()) {
        rows.push_back(disabled(std::move(sub)));
        return rows;
    }
    sub.submenu = [w, serial = c.serial] {
        std::vector<Row> out;
        if (!used(w) || wnd(w).serial != serial) return out;
        auto names = joined_channels();
        for (std::size_t k = 0; k < names.size(); ++k) {
            Row r;
            r.text = names[k];
            r.check = wnd(w).channel == 0x14 && wnd(w).chat_index == static_cast<int>(k);
            std::string text = r.text;
            int index = static_cast<int>(k);
            r.act = on_window(w, [index, text](int win) { set_default(win, 0x14, index, text); });
            out.push_back(std::move(r));
        }
        return out;
    };
    rows.push_back(std::move(sub));
    return rows;
}

// CChatWindow_SetLanguage(language, save, announce) from the menu: eqstr 3133 in the window.
void set_language(int w, int language) {
    wnd(w).language = language;
    window_text(w, eqstr(3133, {eqstr(game::language_eqstr(static_cast<std::uint32_t>(language)))}), 10);
    changed();
}

std::vector<Row> language_menu(int w) {
    std::vector<Row> rows;
    UiHost* h = chat_host();
    if (!h || !h->conn || !h->conn->profile()) return rows;
    const auto& langs = h->conn->profile()->languages;
    for (std::size_t i = 0; i < langs.size() && i < 32; ++i) {
        if (langs[i] == 0) continue;
        Row r;
        r.text = eqstr(game::language_eqstr(static_cast<std::uint32_t>(i)));
        r.check = wnd(w).language == static_cast<int>(i);
        int language = static_cast<int>(i);
        r.act = on_window(w, [language](int win) { set_language(win, language); });
        rows.push_back(std::move(r));
    }
    return rows;
}

std::vector<Row> hit_modes_menu(int w) {
    std::vector<Row> rows;
    // ALL stays last in the menu while retaining its public API index (7).
    for (int cat : {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 6}) {
        Row r;
        r.text = hit_category_name(cat);
        r.submenu = [w, cat, serial = wnd(w).serial] {
            std::vector<Row> out;
            if (!used(w) || wnd(w).serial != serial) return out;
            for (int mode = 0; mode < 3; ++mode) {
                Row m;
                m.text = eqstr(game::hit_mode_eqstr(cat, mode));
                m.check = hit_mode_value(cat) == mode;
                if (cat != 6) {
                    // The original categories use ids 0x190 + 10 cat + mode; spell categories use Hailstone's labels.
                    m.act = on_window(w, [cat, mode](int) {
                        set_hit_mode(cat, mode);
                        dsp_chat(std::format("{} {}", hit_category_name(cat),
                                             eqstr(game::hit_mode_eqstr(cat, mode))), 0x111);
                    });
                } else {
                    // 0x1cc..0x1ce: all eight native modes, plus Hailstone's spell modes.
                    m.act = on_window(w, [mode](int win) {
                        set_hit_mode(6, mode);
                        window_text(win, eqstr(game::hit_mode_all_eqstr(mode)), 10);
                    });
                }
                out.push_back(std::move(m));
            }
            return out;
        };
        rows.push_back(std::move(r));
    }
    return rows;
}

// The tell menus (UpdateTellMenus @0x6509e0): the names put "/tell <name> " into the active window's input.
Row tell_names_row(std::uint32_t text, std::string_view fallback, std::vector<std::string> names) {
    Row r;
    r.text = filter_label(text, fallback);
    if (names.empty()) return disabled(std::move(r));
    r.submenu = [names] {
        std::vector<Row> out;
        for (const auto& n : names) {
            Row x;
            x.text = n;
            x.act = [n] {
                std::string word = eqstr(13974); // /tell
                if (!word.empty() && word[0] == '/') word.erase(0, 1);
                ChatState& s = state();
                s.take_focus = game::tell_menu_text(n, word);
                core::ui_revision::bump(core::ui_revision::Source::Chat); // (a request hs.ChatTakeFocus takes)
                s.replace_focus = true;
                s.focus_window = -1;
                set_active(active_window());
            };
            out.push_back(std::move(x));
        }
        return out;
    };
    return r;
}

// Hailstone: a name link clicked (the modern chat). With tell windows on, the player's tell window comes up with the
// keys (made when missing); else the active window's input holds "/tell <name> ", as a Reply to... menu's name.
void open_tell(const std::string& name) {
    ChatState& s = state();
    s.replace_focus = true;
    s.focus_window = -1;
    if (tell_windows_on()) {
        if (int w = tell_window(name); w >= 0) {
            int host = host_of(w);
            if (up_of(host) != w) {
                select_tab(host, w + 1);
                save_manager();
            }
            s.take_focus = std::string();
            core::ui_revision::bump(core::ui_revision::Source::Chat); // (a request hs.ChatTakeFocus takes)
            s.focus_window = w;
            return;
        }
    }
    std::string word = eqstr(13974); // /tell
    if (!word.empty() && word[0] == '/') word.erase(0, 1);
    s.take_focus = game::tell_menu_text(name, word);
    core::ui_revision::bump(core::ui_revision::Source::Chat); // (a request hs.ChatTakeFocus takes)
}

constexpr std::string_view kChatManagerScreen = "ChatWindowManagerWindow";

bool chat_manager_presented(const UiHost* host) {
    return host && host->show_window && host->window_presented && host->window_presented(kChatManagerScreen);
}

std::vector<Row> chat_menu(int w, ChatMenuStyle style) {
    std::vector<Row> rows;
    UiHost* h = chat_host();
    const int host = host_of(w);
    const int tab = w + 1;
    const auto group = chat_tabs::group(host);
    const auto position = std::find(group.tabs.begin(), group.tabs.end(), tab);
    if (position == group.tabs.end()) return rows;
    const bool show_manager = style == ChatMenuStyle::Shortcuts && chat_manager_presented(h);
    const bool shortcuts = show_manager && !manager().full_context_menus;
    const bool multiple_tabs = group.tabs.size() > 1;
    bool other_windows = false;
    if (!shortcuts) {
        for (int slot = 1; slot <= kMaxChatWindows; ++slot)
            other_windows = other_windows || (slot != host && group_used(slot));
    }
    auto logical = [&](std::string text, std::function<void(int)> fn, bool enabled = true, bool check = false) {
        rows.push_back(action(std::move(text), on_window(w, std::move(fn)), enabled, check));
    };
    auto frame = [&](std::string text, std::function<void(int)> fn, bool enabled = true) {
        rows.push_back(action(std::move(text), on_group(host, std::move(fn)), enabled));
    };
    auto sub = [&](std::string text, std::function<std::vector<Row>(int)> fn, bool enabled = true) {
        rows.push_back(submenu_row(std::move(text), [w, serial = wnd(w).serial, fn = std::move(fn)] {
            return used(w) && wnd(w).serial == serial ? fn(w) : std::vector<Row>{};
        }, enabled));
    };
    const auto window_label = [](const chat_tabs::Group& target) {
        return std::format("{} [{}]", target.title.empty() ? "Chat Window" : target.title, target.slot);
    };
    const auto tab_rows = [](int slot) {
        std::vector<Row> out;
        const auto target = chat_tabs::group(slot);
        for (int page : target.tabs) {
            const auto info = chat_tabs::tab(page);
            out.push_back(action(info.title.empty() ? std::format("Chat Tab {}", page) : std::string(info.title),
                on_window(page - 1, [slot](int win) { chat_tabs::select(slot, win + 1); }), true, page == target.selected));
        }
        return out;
    };

    if (show_manager) {
        rows.push_back(action("Chat Window Manager", [] {
            if (UiHost* hh = chat_host(); chat_manager_presented(hh)) {
                hh->show_window(kChatManagerScreen);
                core::ui_revision::bump(core::ui_revision::Source::Ui);
            }
        }));
        rows.back().rgb = 0x47b6ff;
        rows.push_back(separator());
    }
    frame(filter_label(game::kStrWindow, "Window"), [](int slot) {
        if (UiHost* hh = chat_host()) hh->window_menu = std::format("Chat{}", slot);
    });
    if (!shortcuts) {
        logical(filter_label(game::kStrScrollbar, "Scroll bar"), [](int win) {
            chat_tabs::set_scrollbar(win + 1, !wnd(win).scrollbar);
        }, true, wnd(w).scrollbar);
        rows.push_back(separator());
        rows.push_back(action(filter_label(game::kStrNewChatWindow, "New Chat Window"), [] { chat_tabs::new_window(); }));
        frame(filter_label(game::kStrRenameWindow, "Rename Window"), [](int slot) { chat_tabs::prompt_rename_group(slot); });
    }
    logical(filter_label(game::kStrAlwaysChatHere, "Always Chat Here"), [](int win) {
        set_locked(win, manager().locked != win);
    }, true, manager().locked == w);
    rows.push_back(separator());
    const net::GameConnection* conn = h ? h->conn : nullptr;
    const std::vector<std::string> empty;
    rows.push_back(tell_names_row(game::kStrReplyTo, "Reply to...", conn ? conn->social().last_tells : empty));
    rows.push_back(tell_names_row(game::kStrTellFriend, "Tell a friend...", conn ? conn->social().friends : empty));
    std::vector<std::string> raid;
    if (conn) {
        for (const auto& mem : conn->raid().members)
            if (!mem.name.empty() && raid.size() < 0x48) raid.push_back(mem.name);
    }
    rows.push_back(tell_names_row(game::kStrTellRaidMember, "Tell a raidmember...", std::move(raid)));
    rows.push_back(separator());
    if (!shortcuts)
        sub(filter_label(game::kStrFilters, "Filters"), [](int win) { return filter_menu(win, game::ChatFilterMenu::Filters); });
    sub(filter_label(game::kStrChannel, "Channel"), channel_menu, !wnd(w).tell);
    sub(filter_label(game::kStrLanguage, "Language"), language_menu);
    if (!shortcuts) sub(filter_label(game::kStrHitModes, "Hit Modes"), hit_modes_menu);

    // The full menu keeps InitContextMenu @0x6513c0's rows before Hailstone's tab actions.
    if (!shortcuts) {
        rows.push_back(separator());
        frame("New Tab", [](int slot) { chat_tabs::new_tab(slot); });
        logical("Close Tab", [](int win) { chat_tabs::close(win + 1); }, tab != 1);
        logical("Rename Tab", [](int win) { chat_tabs::prompt_rename_tab(win + 1); });
        logical("Move Tab Left", [](int win) { chat_tabs::reorder(win + 1, -1); }, position != group.tabs.begin());
        logical("Move Tab Right", [](int win) { chat_tabs::reorder(win + 1, 1); }, position + 1 != group.tabs.end());
        sub("Move Tab to Window", [window_label](int win) {
            std::vector<Row> out;
            for (int slot = 1; slot <= kMaxChatWindows; ++slot) {
                const auto target = chat_tabs::group(slot);
                if (!target.slot || target.slot == host_of(win)) continue;
                auto move = on_window(win, [slot, serial = group_at(slot).serial](int page) {
                    if (group_used(slot) && group_at(slot).serial == serial) chat_tabs::move(page + 1, slot);
                });
                out.push_back(action(window_label(target), std::move(move)));
            }
            return out;
        }, other_windows);
        logical("Detach Tab", [](int win) { chat_tabs::detach(win + 1); }, multiple_tabs);
        logical("Clear Tab Text", [](int win) { chat_tabs::clear(win + 1); });
    }
    rows.push_back(separator());
    logical("Highlight New Messages", [](int win) {
        chat_tabs::set_highlight(win + 1, !wnd(win).flash);
    }, true, wnd(w).flash);
    logical("Tab Highlight Color", [](int win) {
        if (UiHost* hh = chat_host()) {
            const auto& c = wnd(win);
            hh->pick_color(c.flash_color.value_or(chat_tabs::kDefaultHighlightColor), [win, serial = c.serial](std::uint32_t argb) {
                if (used(win) && wnd(win).serial == serial) chat_tabs::set_color(win + 1, argb & 0xffffffu);
            });
        }
    });
    logical("Reset Tab Highlight Color", [](int win) { chat_tabs::set_color(win + 1, std::nullopt); },
            wnd(w).flash_color.has_value());

    if (shortcuts) {
        rows.push_back(action("Use Tell Windows", [] { set_tell_windows(!tell_windows_on()); }, true, tell_windows_on()));
        rows.push_back(separator());
        logical("Clear Tab Text", [](int win) { chat_tabs::clear(win + 1); });
        logical("Close Tab", [](int win) { chat_tabs::close(win + 1); }, tab != 1);
        frame("Close Window", [](int slot) { chat_tabs::close_group(slot); }, !group.main);
        return rows;
    }

    rows.push_back(separator());
    sub("Switch Tab", [tab_rows](int win) {
        const int slot = host_of(win);
        const bool can_cycle = group_at(slot).tabs.size() > 1;
        auto cycle = [slot](int delta) {
            return on_group(slot, [delta](int target) {
                const auto current = chat_tabs::group(target);
                const auto at = std::find(current.tabs.begin(), current.tabs.end(), current.selected);
                const auto index = static_cast<std::size_t>(at - current.tabs.begin());
                const auto count = current.tabs.size();
                const auto step = delta > 0 ? 1 : count - 1;
                chat_tabs::select(target, current.tabs[(index + step) % count]);
            });
        };
        std::vector<Row> out;
        out.push_back(action("Next Tab", cycle(1), can_cycle));
        out.push_back(action("Previous Tab", cycle(-1), can_cycle));
        out.push_back(separator());
        auto pages = tab_rows(slot);
        for (auto& page : pages) out.push_back(std::move(page));
        return out;
    });
    sub("Chat Windows", [window_label, tab_rows](int) {
        std::vector<Row> out;
        for (int slot = 1; slot <= kMaxChatWindows; ++slot) {
            const auto target = chat_tabs::group(slot);
            if (!target.slot) continue;
            out.push_back(submenu_row(window_label(target), [slot, serial = group_at(slot).serial, tab_rows] {
                return group_used(slot) && group_at(slot).serial == serial ? tab_rows(slot) : std::vector<Row>{};
            }));
        }
        return out;
    });
    frame("Combine Chat Windows", [](int slot) { chat_tabs::combine(slot); }, other_windows);
    frame("Close Window", [](int slot) { chat_tabs::close_group(slot); }, !group.main);

    rows.push_back(separator());
    // Hailstone: the chat font list, 0..10, as Cmd_chatfontsize @0x4e9a10 takes it (the original menu has no Font Size).
    sub("Font Size", [](int win) {
        std::vector<Row> out;
        for (int font = 0; font <= 10; ++font) {
            out.push_back(action(std::format("{} ({:.0f} px)", font, ui::chat_font_size(font)), on_window(win, [font](int page) {
                wnd(page).font = font;
                changed();
            }), true, wnd(win).font == font));
        }
        return out;
    });
    // Hailstone: the tab's own font face (the menu's tab), from the UI font list; "Same as UI" its face.
    sub("Font", [](int win) {
        std::vector<Row> out;
        out.push_back(action("Same as UI", on_window(win, [](int page) {
            wnd(page).face.clear();
            changed();
        }), true, wnd(win).face.empty()));
        const UiHost* ui_host = chat_host();
        std::vector<std::string> families = ui_host && ui_host->option_choices ? ui_host->option_choices("font_face")
                                                                               : std::vector<std::string>{};
        if (!families.empty()) families.erase(families.begin()); // ("Default", the UI's: Same as UI)
        for (const std::string& family : families) {
            out.push_back(action(family, on_window(win, [family](int page) {
                wnd(page).face = family;
                changed();
            }), true, iequals(wnd(win).face, family)));
        }
        return out;
    });
    // Hailstone: the size of the window's tab and window names (the frame's, as the strip is).
    sub("Tab Font Size", [](int win) {
        std::vector<Row> out;
        UiHost* hh = chat_host();
        const int slot = host_of(win);
        const int current = hh ? chat_tab_font(*hh, slot) : kChatTabFontDefault;
        for (const int px : kChatTabFontSizes) {
            out.push_back(action(std::format("{} px{}", px, px == kChatTabFontDefault ? " (default)" : ""),
                                 on_group(slot, [px](int target) {
                                     if (UiHost* setter = chat_host()) set_chat_tab_font(*setter, target, px);
                                 }), true, current == px));
        }
        return out;
    }, h && h->layout_setting && h->set_layout_setting);
    rows.push_back(action("Use Tell Windows", [] { set_tell_windows(!tell_windows_on()); }, true, tell_windows_on()));
    const bool can_set_timestamps = h && h->layout_setting && h->set_layout_setting;
    // Hailstone: the tab's own format (the menu's tab); the other tabs keep theirs.
    sub("Timestamps", [](int win) {
        std::vector<Row> out;
        const auto selected = tab_timestamps(win);
        for (const auto& option : kTimestampOptions) {
            out.push_back(action(option.example, on_window(win, [format = option.format](int page) {
                set_tab_timestamps(page, format);
            }), true, option.format == selected));
        }
        return out;
    }, can_set_timestamps);
    return rows;
}

// ---------------------------------------------------------------- the hs functions

template <class F> void push_text(lua_State* L, F&& make);

// The manager's independent selection must not take focus, mark tells read, or consume a tab strip's selection.
// This view keys on settings, not incoming chat. Lists are filled only when the caller's revision is out of date.
struct ChatManagerView {
    UiHost* host = nullptr;
    net::GameConnection* conn = nullptr;
    const mq::ChatTextFilters* text_filters = nullptr;
    std::uint64_t settings = 0, text = 0, revision = 0;
    std::uint32_t languages = 0;
    bool tells = false;
    bool in_game = false;
    std::vector<std::string> joined;
};

std::span<const std::string> manager_channels(const UiHost& host) {
    if (!host.conn) return {};
    const auto channels = host.conn->chat_channel_names();
    return channels.first(std::min<std::size_t>(channels.size(), 10));
}

std::uint32_t manager_languages(const UiHost& host) {
    if (!host.conn || !host.conn->profile()) return 1; // Common Tongue
    const auto& skills = host.conn->profile()->languages;
    std::uint32_t known = 0;
    for (std::size_t i = 0; i < std::min<std::size_t>(skills.size(), 32); ++i)
        if (skills[i] != 0) known |= std::uint32_t{1} << i;
    return known;
}

const ChatManagerView& manager_view(UiHost& host) {
    static ChatManagerView view;
    const bool live = host.in_game && host.chat;
    const auto joined = live ? manager_channels(host) : std::span<const std::string>{};
    const std::uint32_t languages = live ? manager_languages(host) : 0;
    const bool tells = live && tell_windows_on();
    const auto text = host.chat_text_filters ? host.chat_text_filters->revision() : 0;
    const bool new_channels = !std::equal(view.joined.begin(), view.joined.end(), joined.begin(), joined.end());
    if (new_channels || view.host != &host || view.conn != host.conn || view.in_game != live ||
        view.settings != manager().settings_revision || view.text_filters != host.chat_text_filters ||
        view.text != text || view.languages != languages || view.tells != tells) {
        view.host = &host;
        view.conn = host.conn;
        view.text_filters = host.chat_text_filters;
        view.settings = manager().settings_revision;
        view.text = text;
        view.languages = languages;
        view.tells = tells;
        view.in_game = live;
        if (new_channels) view.joined.assign(joined.begin(), joined.end());
        ++view.revision;
    }
    return view;
}

const ChatManagerView& manager_lua_view(lua_State* L, UiHost& host) {
    const ChatManagerView* result = nullptr;
    plugin::cxx_guard(L, [&] { result = &manager_view(host); });
    return *result;
}

bool manager_group_matches(lua_Integer slot, lua_Integer serial) {
    return slot >= 1 && slot <= chat_tabs::kMaxSlots && group_used(static_cast<int>(slot)) &&
        serial == static_cast<lua_Integer>(group_at(static_cast<int>(slot)).serial);
}

bool manager_tab_matches(lua_Integer slot, lua_Integer serial) {
    return slot >= 1 && slot <= chat_tabs::kMaxSlots && used(static_cast<int>(slot) - 1) &&
        serial == static_cast<lua_Integer>(wnd(static_cast<int>(slot) - 1).serial);
}

void manager_integer(lua_State* L, const char* field, lua_Integer number) {
    lua_pushinteger(L, number);
    lua_setfield(L, -2, field);
}

void manager_boolean(lua_State* L, const char* field, bool on) {
    lua_pushboolean(L, on);
    lua_setfield(L, -2, field);
}

void manager_color(lua_State* L, const char* field, std::optional<std::uint32_t> color) {
    if (color) manager_integer(L, field, *color);
    else record::clear(L, field);
}

constexpr std::array<std::string_view, 3> kManagerClassLabels{"Off", "Abbreviation", "Full name"};
constexpr std::array<std::string_view, 3> kManagerChannelTags{"Standard", "Full tags", "Short tags"};

void manager_tab(lua_State* L, int slot) {
    const auto& tab = wnd(slot - 1);
    const auto formatting = chat_tabs::formatting(slot);
    manager_integer(L, "slot", slot);
    manager_integer(L, "serial", tab.serial);
    record::text(L, "name", tab.name);
    manager_integer(L, "window", tab.group);
    manager_boolean(L, "main", slot == 1);
    manager_boolean(L, "tell", tab.tell);
    manager_boolean(L, "always", manager().locked == slot - 1);
    manager_integer(L, "channel", tab.channel);
    manager_integer(L, "channelIndex", tab.chat_index);
    manager_integer(L, "language", tab.language);
    manager_integer(L, "font", tab.font);
    record::text(L, "face", tab.face);
    manager_boolean(L, "scrollbar", tab.scrollbar);
    manager_boolean(L, "highlight", tab.flash);
    manager_color(L, "color", tab.flash_color);
    manager_boolean(L, "showLevel", formatting.show_level);
    record::text(L, "classLabel", kManagerClassLabels[static_cast<std::size_t>(formatting.class_label)]);
    manager_boolean(L, "classColor", formatting.class_color);
    manager_boolean(L, "mentions", formatting.mentions);
    record::text(L, "tags", kManagerChannelTags[static_cast<std::size_t>(formatting.tags)]);
    record::text(L, "time", chat_tabs::timestamps(slot));
    manager_color(L, "stampColor", formatting.stamp_color);
}

// A missing value means the tabs disagree. Recompute these only with the manager snapshot.
void manager_window_appearance(lua_State* L, std::span<const int> tabs) {
    const auto& first = wnd(tabs.front() - 1);
    const auto time = chat_tabs::timestamps(tabs.front());
    const auto color = first.flash_color.value_or(chat_tabs::kDefaultHighlightColor);
    bool font_same = true, face_same = true, scrollbar_same = true, highlight_same = true, color_same = true, time_same = true;
    for (int slot : tabs.subspan(1)) {
        const auto& tab = wnd(slot - 1);
        font_same &= first.font == tab.font;
        face_same &= first.face == tab.face;
        scrollbar_same &= first.scrollbar == tab.scrollbar;
        highlight_same &= first.flash == tab.flash;
        color_same &= color == tab.flash_color.value_or(chat_tabs::kDefaultHighlightColor);
        time_same &= time == chat_tabs::timestamps(slot);
    }
    if (font_same) manager_integer(L, "font", first.font);
    else record::clear(L, "font");
    if (face_same) record::text(L, "face", first.face);
    else record::clear(L, "face");
    if (scrollbar_same) manager_boolean(L, "scrollbar", first.scrollbar);
    else record::clear(L, "scrollbar");
    if (highlight_same) manager_boolean(L, "highlight", first.flash);
    else record::clear(L, "highlight");
    if (color_same) manager_integer(L, "color", color);
    else record::clear(L, "color");
    if (time_same) record::text(L, "time", time);
    else record::clear(L, "time");
}

void manager_windows(lua_State* L, UiHost& host, bool live) {
    record::subrecord(L, "windows", 0);
    int row = 0;
    if (live) for (int slot = 1; slot <= chat_tabs::kMaxSlots; ++slot) {
        const auto group = chat_tabs::group(slot);
        if (!group.slot) continue;
        record::element(L, ++row, 14);
        manager_integer(L, "slot", slot);
        manager_integer(L, "serial", group_at(slot).serial);
        record::text(L, "name", group.title);
        manager_integer(L, "selected", group.selected);
        manager_boolean(L, "main", group.main);
        manager_integer(L, "size", chat_tab_font(host, slot));
        manager_window_appearance(L, group.tabs);
        push_text(L, [slot] { return std::format("hud.lock.Chat{}", slot); });
        lua_setfield(L, -2, "lockKey");
        record::subrecord(L, "tabs", 0);
        lua_Integer i = 0;
        for (int tab : group.tabs) {
            lua_pushinteger(L, tab);
            lua_rawseti(L, -2, ++i);
        }
        record::trim(L, i + 1);
        lua_pop(L, 1);
        lua_rawseti(L, -2, row);
    }
    record::trim(L, row + 1);
    lua_pop(L, 1);
    record::subrecord(L, "tabs", 0);
    for (int slot = 1; slot <= chat_tabs::kMaxSlots; ++slot) {
        if (live && used(slot - 1)) {
            record::element(L, slot, 24);
            manager_tab(L, slot);
        } else {
            lua_pushnil(L);
        }
        lua_rawseti(L, -2, slot);
    }
    lua_pop(L, 1);
}

// The top-level context menu also includes miscellaneous server output; give it its own category here.
constexpr int kManagerOther = static_cast<int>(game::ChatFilterMenu::Other) + 1;

void manager_option(lua_State* L, lua_Integer row, int id, std::string_view name, int index = 0) {
    record::element(L, row, 3);
    manager_integer(L, "id", id);
    manager_integer(L, "index", index);
    record::text(L, "name", name);
    lua_rawseti(L, -2, row);
}

template <class F> void manager_option_text(lua_State* L, lua_Integer row, int id, F&& label) {
    push_text(L, std::forward<F>(label));
    std::size_t size = 0;
    const char* text = lua_tolstring(L, -1, &size);
    lua_insert(L, -2); // Keep the name below the list until the new record has taken it.
    manager_option(L, row, id, std::string_view(text, size));
    lua_remove(L, -2);
}

void manager_options(lua_State* L, const ChatManagerView& view) {
    using Menu = game::ChatFilterMenu;
    record::subrecord(L, "categories", 0);
    manager_option(L, 1, 0, "Player chat");
    lua_Integer row = 1;
    for (const auto& group : game::chat_filter_groups()) {
        const int id = static_cast<int>(group.menu);
        if (group.menu == Menu::ChatChannel) manager_option(L, ++row, id, "Joined channels");
        else manager_option_text(L, ++row, id, [&] { return filter_group_text(group.menu); });
    }
    manager_option(L, ++row, kManagerOther, "Other");
    record::trim(L, row + 1);
    lua_pop(L, 1);

    record::subrecord(L, "channels", 0);
    row = 0;
    for (const auto& item : game::chat_default_items())
        if (item.enabled) manager_option_text(L, ++row, item.channel, [&] { return eqstr(item.eqstr); });
    for (std::size_t k = 0; k < view.joined.size(); ++k)
        manager_option(L, ++row, 20, view.joined[k], static_cast<int>(k));
    record::trim(L, row + 1);
    lua_pop(L, 1);

    record::subrecord(L, "languages", 0);
    row = 0;
    for (int i = 0; i < 32; ++i)
        if (view.languages & (std::uint32_t{1} << i))
            manager_option_text(L, ++row, i, [i] {
                return filter_label(game::language_eqstr(static_cast<std::uint32_t>(i)), i == 0 ? "Common Tongue" : "");
            });
    record::trim(L, row + 1);
    lua_pop(L, 1);

    record::subrecord(L, "fontSizes", 0);
    for (int i = 0; i < static_cast<int>(ui::kChatFonts); ++i) {
        record::element(L, i + 1, 3);
        manager_integer(L, "id", i);
        manager_boolean(L, "bold", ui::chat_font_bold(i));
        lua_pushnumber(L, ui::chat_font_size(i));
        lua_setfield(L, -2, "size");
        lua_rawseti(L, -2, i + 1);
    }
    record::trim(L, static_cast<lua_Integer>(ui::kChatFonts) + 1);
    lua_pop(L, 1);
}

template <typename T>
int manager_common_mode(const T& modes) {
    const int first = modes.front();
    return std::all_of(modes.begin(), modes.end(), [first](int mode) { return mode == first; }) ? first : -1;
}

// revision[, state] = hs.ChatManagerState(revision[, into]); flat and window-facing records use logical tab slots.
// The optional record (including its lists) is owned by its caller and is overwritten on the next fill.
int ChatManagerState(lua_State* L) {
    UiHost& h = host(L);
    const auto& view = manager_lua_view(L, h);
    const auto previous = lua_tointeger(L, 1);
    lua_pushinteger(L, static_cast<lua_Integer>(view.revision));
    if (previous == static_cast<lua_Integer>(view.revision)) return 1;
    record::push(L, 2, 15);
    manager_windows(L, h, view.in_game);
    manager_options(L, view);
    manager_boolean(L, "tells", view.tells);
    manager_boolean(L, "fullMenus", view.in_game && manager().full_context_menus);
    manager_boolean(L, "showSearchButton", !view.in_game || manager().show_search_button);
    manager_integer(L, "melee", manager_common_mode(manager().hit_modes));
    manager_integer(L, "spells", manager_common_mode(manager().spell_hit_modes));
    manager_boolean(L, "textEnabled", view.text_filters && view.text_filters->enabled());
    manager_boolean(L, "textAvailable", view.text_filters != nullptr);
    record::subrecord(L, "textFilters", 0);
    lua_Integer row = 0;
    if (view.text_filters) for (const auto& filter : view.text_filters->names()) {
        lua_pushlstring(L, filter.data(), filter.size());
        lua_rawseti(L, -2, ++row);
    }
    record::trim(L, row + 1);
    lua_pop(L, 1);
    {
        core::LuaScratch<std::vector<std::string>> scratch(L);
        if (!scratch.kept()) lua_insert(L, -2);
        plugin::cxx_guard(L, [&] {
            if (view.in_game && h.option_choices) *scratch = h.option_choices("font_face");
        });
        record::subrecord(L, "faces", 0);
        row = 0;
        for (const auto& face : *scratch) {
            lua_pushlstring(L, face.data(), face.size());
            lua_rawseti(L, -2, ++row);
        }
        record::trim(L, row + 1);
        lua_pop(L, 1);
        if (!scratch.kept()) lua_remove(L, -2);
        scratch.release();
    }
    return 2;
}

int manager_filter_group(const game::ChatFilterItem& item) {
    using Menu = game::ChatFilterMenu;
    if (item.menu == Menu::Filters) {
        const bool social = item.channel <= 8 || item.channel == 54; // fellowship
        return social ? 0 : kManagerOther;
    }
    return static_cast<int>(item.menu);
}

bool manager_filter_category(const game::ChatFilterItem& item, int category) {
    using Menu = game::ChatFilterMenu;
    return category == -1 || category == manager_filter_group(item) ||
        (category == static_cast<int>(Menu::Extended) && filter_group_parent(item.menu) == Menu::Extended);
}

bool manager_filter_joined(const game::ChatFilterItem& item, const ChatManagerView& view) {
    return item.menu != game::ChatFilterMenu::ChatChannel ||
           static_cast<std::size_t>(item.channel - game::kChatChannelFirstServer) < view.joined.size();
}

auto find_in_chat(std::string_view text, std::string_view query) {
    return std::search(text.begin(), text.end(), query.begin(), query.end(), [](char a, char b) {
        return ascii_lower(a) == ascii_lower(b);
    });
}

bool manager_filter_search(std::string_view text, std::string_view query) {
    return query.empty() || find_in_chat(text, query) != text.end();
}

// received, available = hs.ChatManagerFilters(tab, serial, category, query[, receivedInto[, availableInto]]).
// Category -1 or a query searches the complete catalog. Each row includes its own category and display order.
int ChatManagerFilters(lua_State* L) {
    UiHost& h = host(L);
    const auto slot = luaL_checkinteger(L, 1);
    const auto serial = luaL_checkinteger(L, 2);
    const auto category = luaL_checkinteger(L, 3);
    std::size_t length = 0;
    const char* value = luaL_optlstring(L, 4, "", &length);
    std::string_view query(value, length);
    while (!query.empty() && std::isspace(static_cast<unsigned char>(query.front()))) query.remove_prefix(1);
    while (!query.empty() && std::isspace(static_cast<unsigned char>(query.back()))) query.remove_suffix(1);
    const auto& view = manager_lua_view(L, h);
    const bool same_lists = lua_type(L, 5) == LUA_TTABLE && lua_rawequal(L, 5, 6);
    record::push(L, 5, 0);
    const int received = lua_gettop(L);
    if (same_lists) lua_newtable(L);
    else record::push(L, 6, 0);
    const int available = lua_gettop(L);
    std::array<lua_Integer, 2> rows{};
    if (view.in_game && manager_tab_matches(slot, serial) && category >= -1 && category <= kManagerOther) {
        int order = 0;
        for (const auto& item : game::chat_filter_items()) {
            ++order;
            if ((!query.empty() || manager_filter_category(item, static_cast<int>(category))) &&
                manager_filter_joined(item, view)) {
                push_text(L, [&] { return filter_text(item, view.joined); });
                std::size_t size = 0;
                const char* name = lua_tolstring(L, -1, &size);
                if (manager_filter_search(std::string_view(name, size), query)) {
                    const int owner = manager().channel_map[item.channel];
                    const bool here = owner == slot - 1;
                    const auto row = ++rows[here ? 0 : 1];
                    lua_pushvalue(L, here ? received : available);
                    record::element(L, row, 7);
                    manager_integer(L, "id", item.channel);
                    manager_integer(L, "category", manager_filter_group(item));
                    manager_integer(L, "order", order);
                    record::text(L, "name", std::string_view(name, size));
                    manager_integer(L, "window", wnd(owner).group);
                    manager_integer(L, "tab", owner + 1);
                    record::text(L, "destination", wnd(owner).name);
                    lua_rawseti(L, -2, row);
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
            }
        }
    }
    record::trim(L, rows[1] + 1);
    lua_pushvalue(L, received);
    record::trim(L, rows[0] + 1);
    lua_pop(L, 1);
    return 2;
}

std::string_view manager_string(lua_State* L, int arg) {
    if (lua_type(L, arg) != LUA_TSTRING) return {};
    std::size_t length = 0;
    const char* s = lua_tolstring(L, arg, &length);
    return {s, length};
}

std::optional<int> manager_int(lua_State* L, int arg, int min, int max) {
    int numeric = 0;
    const auto value = lua_tointegerx(L, arg, &numeric);
    if (!numeric || value < min || value > max) return std::nullopt;
    return static_cast<int>(value);
}

bool manager_set_format(lua_State* L, int slot, std::string_view action) {
    auto format = chat_tabs::formatting(slot);
    if (action == "format-standard") {
        return chat_tabs::set_formatting(slot, {}) && chat_tabs::set_timestamps(slot, "off");
    }
    if (action == "format-compact") {
        format.show_level = true;
        format.class_label = chat_tabs::ClassLabel::Abbreviation;
        format.class_color = true;
        format.mentions = true;
        format.tags = chat_tabs::ChannelTags::Short;
        format.stamp_color = 0xa7b9d1;
        return chat_tabs::set_formatting(slot, format) && chat_tabs::set_timestamps(slot, "24h-seconds");
    }
    const bool on = lua_toboolean(L, 4) != 0;
    if (action == "showLevel") format.show_level = on;
    else if (action == "classColor") format.class_color = on;
    else if (action == "mentions") format.mentions = on;
    else if (action == "classLabel") {
        const auto found = std::find(kManagerClassLabels.begin(), kManagerClassLabels.end(), manager_string(L, 4));
        if (found == kManagerClassLabels.end()) return false;
        format.class_label = static_cast<chat_tabs::ClassLabel>(found - kManagerClassLabels.begin());
    } else if (action == "tags") {
        const auto found = std::find(kManagerChannelTags.begin(), kManagerChannelTags.end(), manager_string(L, 4));
        if (found == kManagerChannelTags.end()) return false;
        format.tags = static_cast<chat_tabs::ChannelTags>(found - kManagerChannelTags.begin());
    } else if (action == "stampColor") {
        const auto rgb = manager_int(L, 4, 0, 0xffffff);
        if (rgb) format.stamp_color = static_cast<std::uint32_t>(*rgb);
        else if (lua_isnoneornil(L, 4)) format.stamp_color.reset();
        else return false;
    } else return false;
    return chat_tabs::set_formatting(slot, format);
}

bool manager_set_channel(lua_State* L, int w, const ChatManagerView& view) {
    const auto channel = manager_int(L, 4, 0, 20);
    if (!channel) return false;
    if (*channel == 20) {
        const auto index = manager_int(L, 5, 0, static_cast<int>(view.joined.size()) - 1);
        if (!index) return false;
        set_default(w, *channel, *index, view.joined[static_cast<std::size_t>(*index)]);
        return true;
    }
    for (const auto& item : game::chat_default_items()) {
        if (!item.enabled || item.channel != *channel) continue;
        set_default(w, *channel, 0, eqstr(item.eqstr));
        return true;
    }
    return false;
}

bool manager_route_filter(lua_State* L, int w, const ChatManagerView& view) {
    const auto id = manager_int(L, 4, 0, game::kChatChannelCount - 1);
    if (!id) return false;
    const bool on = lua_toboolean(L, 5) != 0;
    for (const auto& item : game::chat_filter_items()) {
        if (item.channel != *id || !manager_filter_joined(item, view)) continue;
        const bool here = manager().channel_map[item.channel] == w;
        if (here == on) return true;
        if (w == 0 && !on) return false; // the main tab is the fallback, so a route there cannot be removed
        toggle_channel(w, *id, filter_text(item, view.joined));
        return true;
    }
    return false;
}

// Validate the whole move before changing anything. Undo uses the same operation with the endpoints
// reversed. A reused slot or a joined channel that changed position must never receive a stale edit.
bool manager_move_filters(lua_State* L, const ChatManagerView& view) {
    if (!lua_istable(L, 4)) return false;
    const auto count = lua_rawlen(L, 4);
    const auto catalog = game::chat_filter_items();
    if (!count || count > catalog.size()) return false;
    // A sparse Lua table can have several valid lengths. Never commit just its first run of rows.
    lua_pushnil(L);
    while (lua_next(L, 4)) {
        if (!lua_isinteger(L, -2) || lua_tointeger(L, -2) < 1 ||
            lua_tointeger(L, -2) > static_cast<lua_Integer>(count)) {
            lua_pop(L, 2);
            return false;
        }
        lua_pop(L, 1);
    }
    auto& owners = manager().channel_map;
    auto next = owners;
    for (std::size_t i = 0; i < count; ++i) {
        if (lua_rawgeti(L, 4, static_cast<lua_Integer>(i + 1)) != LUA_TTABLE) {
            lua_pop(L, 1);
            return false;
        }
        const int row = lua_gettop(L);
        for (int field = 1; field <= 6; ++field) lua_rawgeti(L, row, field);
        const auto id = manager_int(L, row + 1, 0, game::kChatChannelCount - 1);
        const auto from = lua_tointeger(L, row + 2);
        const auto to = lua_tointeger(L, row + 4);
        const bool valid = id && manager_tab_matches(from, lua_tointeger(L, row + 3)) &&
            manager_tab_matches(to, lua_tointeger(L, row + 5)) && from != to &&
            !wnd(static_cast<int>(to) - 1).tell && owners[*id] == from - 1 && next[*id] == owners[*id] &&
            std::any_of(catalog.begin(), catalog.end(), [&](const auto& item) {
                return item.channel == *id && manager_filter_joined(item, view) &&
                    (item.menu != game::ChatFilterMenu::ChatChannel ||
                     manager_string(L, row + 6) == view.joined[item.channel - game::kChatChannelFirstServer]);
            });
        lua_settop(L, row - 1);
        if (!valid) return false;
        next[*id] = static_cast<int>(to) - 1;
    }
    owners = next;
    changed();
    return true;
}

// A frame edit changes just one setting on its current tabs. Validate before changing any of them and
// save the manager (including the set of font faces to load) only once for a font or timestamp change.
bool manager_appearance(lua_State* L, std::string_view action, std::span<const int> tabs) {
    const auto assign = [tabs](auto field, const auto& value) {
        bool dirty = false;
        for (int tab : tabs) {
            auto& current = wnd(tab - 1).*field;
            if (current == value) continue;
            current = value;
            dirty = true;
        }
        if (dirty) changed();
        return dirty;
    };
    if (action == "font") {
        const auto font = manager_int(L, 4, 0, static_cast<int>(ui::kChatFonts) - 1);
        if (!font) return false;
        assign(&ChatWnd::font, *font);
        return true;
    }
    if (action == "face") {
        const auto face = manager_string(L, 4);
        const auto name = font_face_name(face);
        if (name.empty() && !face.empty()) return false;
        assign(&ChatWnd::face, name);
        return true;
    }
    if (action == "time") {
        const auto time = manager_string(L, 4);
        if (time != timestamp_value(timestamp_format(time))) return false;
        if (assign(&ChatWnd::timestamps, time)) core::ui_revision::bump(core::ui_revision::Source::Chat);
        return true;
    }
    if (action == "scrollbar" || action == "highlight") {
        const bool on = lua_toboolean(L, 4) != 0;
        const auto set = action == "scrollbar" ? chat_tabs::set_scrollbar : chat_tabs::set_highlight;
        for (int tab : tabs) if (!set(tab, on)) return false;
        return true;
    }
    if (action == "color") {
        std::optional<std::uint32_t> color;
        if (!lua_isnoneornil(L, 4)) {
            const auto rgb = manager_int(L, 4, 0, 0xffffff);
            if (!rgb) return false;
            color = static_cast<std::uint32_t>(*rgb);
        }
        for (int tab : tabs) if (!chat_tabs::set_color(tab, color)) return false;
        return true;
    }
    return false;
}

bool manager_tab_action(lua_State* L, std::string_view action, int slot, const ChatManagerView& view, int& result) {
    const int w = slot - 1;
    const bool on = lua_toboolean(L, 4) != 0;
    if (action == "rename-tab") return chat_tabs::rename_tab(slot, manager_string(L, 4));
    if (action == "close-tab") return chat_tabs::close(slot);
    if (action == "move-tab") {
        const auto destination = lua_tointeger(L, 4);
        if (!manager_group_matches(destination, lua_tointeger(L, 5))) return false;
        return chat_tabs::move(slot, static_cast<int>(destination));
    }
    if (action == "detach") {
        if (!chat_tabs::detach(slot)) return false;
        result = slot;
        return true;
    }
    if (action == "reorder") {
        const auto delta = manager_int(L, 4, -1, 1);
        return delta && *delta != 0 && chat_tabs::reorder(slot, *delta);
    }
    if (action == "clear") {
        if (!chat_tabs::clear(slot)) return false;
        chat_tabs::settings_changed();
        return true;
    }
    if (action == "always") {
        set_locked(w, on);
        return true;
    }
    if (action == "language") {
        const auto language = manager_int(L, 4, 0, 31);
        if (!language || !(view.languages & (std::uint32_t{1} << *language))) return false;
        set_language(w, *language);
        return true;
    }
    if (action == "channel") return manager_set_channel(L, w, view);
    if (action == "filter") return manager_route_filter(L, w, view);
    return manager_appearance(L, action, {&slot, 1}) || manager_set_format(L, slot, action);
}

bool manager_window_action(lua_State* L, UiHost& host, std::string_view action, int slot, int& result) {
    if (action.starts_with("window-")) {
        // set_highlight syncs pending lines, which can append a new tell tab. Sync before borrowing the list.
        action.remove_prefix(std::string_view("window-").size());
        if (action == "face" && lua_type(L, 4) != LUA_TSTRING) return false;
        if ((action == "highlight" || action == "scrollbar") && !lua_isboolean(L, 4)) return false;
        if (action == "highlight") sync_current_chat();
        return manager_appearance(L, action, group_at(slot).tabs);
    }
    if (action == "new-tab") {
        result = chat_tabs::new_tab(slot, manager_string(L, 4));
        return result != 0;
    }
    if (action == "rename-window") return chat_tabs::rename_group(slot, manager_string(L, 4));
    if (action == "close-window") return chat_tabs::close_group(slot);
    if (action == "combine-window") {
        const auto destination = lua_tointeger(L, 4);
        if (!manager_group_matches(destination, lua_tointeger(L, 5))) return false;
        return chat_tabs::combine_into(slot, static_cast<int>(destination));
    }
    if (action == "size") {
        const auto size = manager_int(L, 4, kChatTabFontMin, kChatTabFontMax);
        if (!size || !host.set_layout_setting) return false;
        set_chat_tab_font(host, slot, *size);
        return true;
    }
    return false;
}

bool manager_global_action(lua_State* L, UiHost& host, std::string_view action, int& result) {
    const bool on = lua_toboolean(L, 4) != 0;
    if (action == "new-window") {
        const int window = chat_tabs::new_window(manager_string(L, 4));
        if (!window) return false;
        result = chat_tabs::group(window).selected;
        return true;
    }
    if (action == "tells") {
        if (tell_windows_on() != on) set_tell_windows(on);
        return true;
    }
    if (action == "full-menus" || action == "search-button") {
        if (!lua_isboolean(L, 4)) return false;
        auto& setting = action == "full-menus" ? manager().full_context_menus : manager().show_search_button;
        if (setting != on) {
            setting = on;
            save_manager();
            // ChatWindows readers also need to redraw their tab strips when the button changes.
            if (action == "search-button") core::ui_revision::bump(core::ui_revision::Source::Chat);
        }
        return true;
    }
    if (action == "melee" || action == "spells") {
        const auto mode = manager_int(L, 4, 0, 2);
        if (!mode) return false;
        if (action == "melee") manager().hit_modes.fill(*mode);
        else manager().spell_hit_modes.fill(*mode);
        push_hit_modes();
        changed();
        return true;
    }
    auto* filters = host.chat_text_filters;
    if (!filters) return false;
    if (action == "text-enabled") {
        filters->set_enabled(on);
        return true;
    }
    if (action == "text-add") return filters->add(manager_string(L, 4));
    if (action == "text-remove") return filters->remove(manager_string(L, 4));
    return false;
}

// ok[, tab, serial] = hs.ChatManagerAction(action, slot, serial[, value[, extra]]).
// The slot and serial identify a live group or logical tab, or zero on both for chat-wide actions.
int ChatManagerAction(lua_State* L) {
    UiHost& h = host(L);
    const auto action = manager_string(L, 1);
    const auto slot = luaL_checkinteger(L, 2);
    const auto serial = luaL_checkinteger(L, 3);
    const ChatManagerView* view = nullptr;
    int result = 0;
    bool ok = false;
    plugin::cxx_guard(L, [&] {
        view = &manager_view(h);
        if (!view->in_game) return;
        if (slot == 0 && serial == 0) {
            ok = action == "move-filters" ? manager_move_filters(L, *view) : manager_global_action(L, h, action, result);
        } else if (action == "new-tab" || action == "rename-window" || action == "close-window" ||
                 action == "combine-window" || action == "size" || action.starts_with("window-")) {
            if (manager_group_matches(slot, serial))
                ok = manager_window_action(L, h, action, static_cast<int>(slot), result);
        } else if (manager_tab_matches(slot, serial)) {
            ok = manager_tab_action(L, action, static_cast<int>(slot), *view, result);
        }
    });
    lua_pushboolean(L, ok);
    if (!ok || !result) return 1;
    lua_pushinteger(L, result);
    lua_pushinteger(L, wnd(result - 1).serial);
    return 3;
}

struct ManagerPreviewRun {
    std::string text;
    std::uint32_t color = 0xebf0f7;
    std::optional<std::uint32_t> background;
};

// The manager examples and search read the chat formatter's own markup. User text has already been escaped.
std::vector<ManagerPreviewRun> manager_preview_runs(std::string_view line) {
    struct Style {
        std::uint32_t foreground = 0xebf0f7;
        std::optional<std::uint32_t> background;
    };
    std::vector<Style> styles(1);
    std::vector<ManagerPreviewRun> runs;
    auto append = [&](std::string_view text) {
        if (text.empty()) return;
        if (runs.empty() || runs.back().color != styles.back().foreground ||
            runs.back().background != styles.back().background) {
            runs.push_back({{}, styles.back().foreground, styles.back().background});
        }
        auto& plain = runs.back().text;
        while (!text.empty()) {
            if (text.starts_with("&lt;")) { plain += '<'; text.remove_prefix(4); }
            else if (text.starts_with("&gt;")) { plain += '>'; text.remove_prefix(4); }
            else if (text.starts_with("&amp;")) { plain += '&'; text.remove_prefix(5); }
            else { plain += text.front(); text.remove_prefix(1); }
        }
    };
    auto color = [](std::string_view tag, std::size_t at) -> std::optional<std::uint32_t> {
        if (at == std::string_view::npos || at + 7 > tag.size()) return std::nullopt;
        const char* digits = tag.data() + at + 1;
        std::uint32_t rgb = 0;
        const auto [end, error] = std::from_chars(digits, digits + 6, rgb, 16);
        if (end != digits + 6 || error != std::errc()) return std::nullopt;
        return rgb;
    };
    while (!line.empty()) {
        const auto lt = line.find('<');
        append(line.substr(0, lt));
        if (lt == std::string_view::npos) break;
        line.remove_prefix(lt);
        const auto gt = line.find('>');
        if (gt == std::string_view::npos) {
            append(line);
            break;
        }
        const auto tag = line.substr(1, gt - 1);
        if (tag.starts_with("c ")) {
            const auto foreground = tag.find('#');
            Style style = styles.back();
            style.foreground = color(tag, foreground).value_or(style.foreground);
            if (foreground != std::string_view::npos)
                if (const auto bg = color(tag, tag.find('#', foreground + 1))) style.background = bg;
            styles.push_back(style);
        } else if (tag == "/c" && styles.size() > 1) {
            styles.pop_back();
        }
        line.remove_prefix(gt + 1);
    }
    return runs;
}

// rows = hs.ChatManagerPreview(tab, serial[, into]); each row is a list of {text, color, background} runs.
int ChatManagerPreview(lua_State* L) {
    UiHost& h = host(L);
    const auto slot = luaL_checkinteger(L, 1);
    const auto serial = luaL_checkinteger(L, 2);
    core::LuaScratch<std::vector<std::vector<ManagerPreviewRun>>> scratch(L);
    plugin::cxx_guard(L, [&] {
        if (h.in_game && h.chat && manager_tab_matches(slot, serial))
            for (const auto& line : chat_tabs::formatting_preview(static_cast<int>(slot)))
                scratch->push_back(manager_preview_runs(line));
    });
    record::push(L, 3, 0);
    lua_Integer row = 0;
    for (const auto& line : *scratch) {
        record::element(L, ++row, 0);
        lua_Integer i = 0;
        for (const auto& run : line) {
            record::element(L, ++i, 3);
            record::text(L, "text", run.text);
            manager_integer(L, "color", run.color);
            manager_color(L, "background", run.background);
            lua_rawseti(L, -2, i);
        }
        record::trim(L, i + 1);
        lua_rawseti(L, -2, row);
    }
    record::trim(L, row + 1);
    scratch.release();
    return 1;
}

// windows = hs.ChatWindows([into])   -- visible windows in slot order with slot, title (selected tab), windowTitle,
// main, tells, tab (selected position, 1-based), select (a selection request), tellsIn (received tell count),
// lastMessage (latest live message sequence in any tab), lastVisibleMessage (latest received while its tab
// was selected, both sequences initially 0), and
// ordered tabs with slot, serial, draftSerial, title, unread, tell, scrollbar, flash, flashColor (RGB or nil), and highlighted (current phase).
// A caller supplying `into` receives the same list and reusable records. Copy any data needed past the next fill.
int ChatWindows(lua_State* L) {
    UiHost& h = host(L);
    record::push(L, 1, 0);
    lua_Integer n = 0;
    if (!h.chat || !h.in_game) {
        record::trim(L, 1);
        return 1;
    }
    sync_lines(*h.chat);
    const double now = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0;
    for (int w = 1; w <= chat_tabs::kMaxSlots; ++w) {
        const auto group = chat_tabs::group(w);
        if (!group.slot) continue;
        const auto tabs = group.tabs;
        record::element(L, n + 1, 12);
        manager_boolean(L, "showSearchButton", manager().show_search_button);
        lua_pushinteger(L, w);
        lua_setfield(L, -2, "slot");
        record::text(L, "title", chat_tabs::tab(group.selected).title);
        record::text(L, "windowTitle", group.title);
        lua_pushboolean(L, group.main);
        lua_setfield(L, -2, "main");
        lua_pushboolean(L, group.tells);
        lua_setfield(L, -2, "tells");
        const auto selected = std::find(tabs.begin(), tabs.end(), group.selected);
        lua_pushinteger(L, selected - tabs.begin() + 1);
        lua_setfield(L, -2, "tab");
        lua_pushboolean(L, group.select);
        lua_setfield(L, -2, "select");
        manager_integer(L, "lastMessage", static_cast<lua_Integer>(group_at(w).last_message));
        manager_integer(L, "lastVisibleMessage", static_cast<lua_Integer>(group_at(w).last_visible_message));
        chat_tabs::consume_selection(w);
        std::uint64_t tells_in = 0;
        record::subrecord(L, "tabs", 0);
        for (std::size_t t = 0; t < tabs.size(); ++t) {
            const auto tab = chat_tabs::tab(tabs[t]);
            tells_in += tab.tells_in;
            record::element(L, static_cast<lua_Integer>(t + 1), 10);
            manager_integer(L, "serial", tab.serial);
            manager_integer(L, "draftSerial", wnd(tab.slot - 1).draft_serial());
            lua_pushinteger(L, tab.slot);
            lua_setfield(L, -2, "slot");
            record::text(L, "title", tab.title);
            lua_pushboolean(L, tab.slot != group.selected && tab.unread);
            lua_setfield(L, -2, "unread");
            lua_pushboolean(L, tab.tell);
            lua_setfield(L, -2, "tell");
            lua_pushboolean(L, tab.scrollbar);
            lua_setfield(L, -2, "scrollbar");
            // (it blinks with the clock: drawn again at its next toggle, until it stays lit)
            if (const auto next = chat_tabs::highlight_next_change(tab.slot, now))
                ui::lua::paint::note_redraw_in(std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(*next)));
            lua_pushboolean(L, tab.highlight);
            lua_setfield(L, -2, "flash");
            if (tab.highlight_color) lua_pushinteger(L, *tab.highlight_color);
            else lua_pushnil(L);
            lua_setfield(L, -2, "flashColor");
            lua_pushboolean(L, chat_tabs::highlight_visible(tab.slot, now));
            lua_setfield(L, -2, "highlighted");
            lua_rawseti(L, -2, static_cast<lua_Integer>(t + 1));
        }
        record::trim(L, static_cast<lua_Integer>(tabs.size()) + 1);
        lua_pop(L, 1); // (the tabs, in their field)
        lua_pushinteger(L, static_cast<lua_Integer>(tells_in));
        lua_setfield(L, -2, "tellsIn");
        lua_rawseti(L, -2, ++n);
    }
    record::trim(L, n + 1);
    return 1;
}

// Most rows need no conversion. For compact chat and links, search the same labels the formatter
// displays, never the markup, colour codes or opaque item and achievement metadata.
std::string_view search_text(const ui::ChatLine& line, std::size_t part, int w, const ui::ChatVision& vision,
                             std::string& scratch) {
    if (!part && !line.group_messages.empty()) return line.text;
    const auto& text = part ? line.group_messages[part - 1] : line.text;
    const auto style = part ? chat_tabs::Formatting{} : wnd(w).formatting;
    if (!vision.symbols && style.tags == chat_tabs::ChannelTags::Standard && !style.show_level &&
        style.class_label == chat_tabs::ClassLabel::Off && text.find('\x12') == std::string::npos &&
        text.find(game::kMqColorCode) == std::string::npos) return text;
    scratch.clear();
    const auto stml = line_stml(line, text, !part, TimestampFormat::Off, vision, style);
    for (const auto& run : manager_preview_runs(stml)) scratch += run.text;
    return scratch;
}

void refresh_search(UiHost& h, std::string_view query, lua_Integer first, lua_Integer limit) {
    auto& m = manager();
    auto& view = m.search;
    auto* chat = h.in_game ? h.chat : nullptr;
    if (chat) sync_lines(*chat);
    const auto revision = chat ? chat->revision : 0;
    const auto size = chat ? chat->lines.size() : 0;
    const auto catalog = h.conn ? h.conn->achievements().catalog_token() : 0;
    const auto vision = ui::chat_vision();
    // A jump saves the selected tab. Refresh labels on settings changes, but only rescan the log
    // when the searchable text or its ownership changed (set_formatting invalidates the scan).
    const bool reset = view.source != chat || view.serial != m.serial || view.query != query ||
        view.vision != vision || view.catalog != catalog || revision < view.revision;
    bool changed_page = reset || first != view.first || limit != view.limit || view.colors != state().colors ||
        view.settings != m.settings_revision;
    if (reset) {
        view.matches.clear();
        view.query = query;
        view.source = chat;
        view.serial = m.serial;
        view.vision = vision;
        view.catalog = catalog;
    }
    if (chat && !query.empty() && (reset || revision != view.revision || size != view.size)) {
        // Retention is per tab. Only a prefix of each tab's matches can have expired.
        if (!reset && size < view.size + (revision - view.revision)) {
            std::array<std::uint64_t, kMaxChatWindows> oldest{};
            for (std::size_t i = 0; i < m.wnd.size(); ++i) {
                if (!m.wnd[i].used) continue;
                const auto& rows = chat->lines.tab(m.wnd[i].serial);
                if (!rows.empty()) oldest[i] = rows.front().line->seq;
            }
            const auto removed = std::erase_if(view.matches, [&](const auto& hit) {
                const auto seq = oldest[static_cast<std::size_t>(hit.window)];
                return !seq || hit.seq < seq;
            });
            if (removed) changed_page = true;
        }
        auto next = chat->lines.begin();
        if (!reset) {
            next = chat->lines.end();
            while (next != chat->lines.begin() && std::prev(next)->seq > view.revision) --next;
        }
        std::string scratch;
        for (; next != chat->lines.end(); ++next) {
            const int w = window_of_line(*next);
            if (w < 0 || next->seq <= wnd(w).cleared) continue;
            for (std::size_t part = 0; part <= next->group_messages.size(); ++part) {
                const auto text = search_text(*next, part, w, vision, scratch);
                const auto found = find_in_chat(text, query);
                if (found == text.end()) continue;
                view.matches.push_back({next->seq, part, static_cast<std::size_t>(found - text.begin()) + 1, w});
                changed_page = true;
            }
        }
    }
    view.revision = revision;
    view.size = size;
    view.first = first;
    view.limit = limit;
    view.settings = m.settings_revision;
    view.colors = state().colors;
    if (changed_page) ++m.search_version;
}

// version, rows or nil, total, anchorPosition = hs.ChatSearch(query[, version, into, first, limit, serial, seq, part])
// The optional anchor survives new matches inserted ahead of it. Only the requested page crosses into Lua.
int ChatSearch(lua_State* L) {
    UiHost& h = host(L);
    const auto query = manager_string(L, 1);
    const auto previous = lua_tointeger(L, 2);
    const auto first = std::max<lua_Integer>(1, luaL_optinteger(L, 4, 1));
    const auto limit = std::clamp<lua_Integer>(luaL_optinteger(L, 5, 50), 1, 128);
    const auto serial = lua_tointeger(L, 6);
    const auto seq = lua_tointeger(L, 7);
    const auto part = lua_tointeger(L, 8);
    plugin::cxx_guard(L, [&] { refresh_search(h, query, first, limit); });
    const auto& view = manager().search;
    const auto version = static_cast<lua_Integer>(manager().search_version);
    const auto total = static_cast<lua_Integer>(view.matches.size());
    lua_pushinteger(L, version);
    if (previous == version) {
        lua_pushnil(L);
    } else {
        record::push(L, 3, 0);
        lua_Integer count = 0;
        for (lua_Integer i = total - first; i >= 0 && count < limit; --i) {
            const auto& hit = view.matches[static_cast<std::size_t>(i)];
            const auto& tab = wnd(hit.window);
            const auto& rows = view.source->lines.tab(tab.serial);
            const auto row = after_seq(rows, hit.seq - 1);
            if (row == rows.end() || row->line->seq != hit.seq) continue;
            const auto& line = *row->line;
            record::element(L, ++count, 9);
            manager_integer(L, "slot", hit.window + 1);
            manager_integer(L, "serial", tab.serial);
            manager_integer(L, "seq", static_cast<lua_Integer>(hit.seq));
            manager_integer(L, "part", static_cast<lua_Integer>(hit.part));
            manager_integer(L, "start", static_cast<lua_Integer>(hit.start));
            record::text(L, "tab", tab.name);
            manager_integer(L, "color", !hit.part && !line.group_messages.empty() ? ui::kChatGroupRgb :
                line_rgb(line, view.vision.style(line)));
            push_text(L, [&] {
                const auto m = local_minute(line.time);
                return m ? std::format("{:02d}:{:02d}", m->hour, m->min) : std::string();
            });
            lua_setfield(L, -2, "time");
            push_text(L, [&] {
                std::string scratch;
                return std::string(search_text(line, hit.part, hit.window, view.vision, scratch));
            });
            lua_setfield(L, -2, "text");
            lua_rawseti(L, -2, count);
        }
        record::trim(L, count + 1);
    }
    lua_pushinteger(L, total);
    lua_Integer anchor = 0;
    if (serial > 0 && seq > 0 && part >= 0) {
        const auto key = std::pair{static_cast<std::uint64_t>(seq), static_cast<std::uint64_t>(part)};
        const auto it = std::lower_bound(view.matches.begin(), view.matches.end(), key, [](const auto& hit, auto k) {
            return std::pair{hit.seq, static_cast<std::uint64_t>(hit.part)} < k;
        });
        if (it != view.matches.end() && it->seq == key.first && it->part == key.second && wnd(it->window).serial == serial)
            anchor = static_cast<lua_Integer>(view.matches.end() - it);
    }
    if (anchor) lua_pushinteger(L, anchor);
    else lua_pushnil(L);
    return 4;
}

// Resolve against the tab's current index, never the offset at search time. A move keeps the tab
// serial, while a clear, trim or slot reuse must not redirect a click to a different message.
int chat_destination(lua_State* L, bool jump) {
    UiHost& h = host(L);
    const auto serial = luaL_checkinteger(L, 1);
    const auto seq = luaL_checkinteger(L, 2);
    const auto part = luaL_optinteger(L, 3, 0);
    if (h.chat && h.in_game && serial > 0 && seq > 0 && part >= 0) {
        sync_lines(*h.chat);
        for (int w = 0; w < kMaxChatWindows; ++w) {
            const auto& tab = wnd(w);
            if (!tab.used || tab.serial != serial || !group_used(tab.group)) continue;
            const auto id = static_cast<std::uint64_t>(seq);
            if (id <= tab.cleared) break;
            const auto& rows = h.chat->lines.tab(tab.serial);
            const auto row = after_seq(rows, id - 1);
            if (row == rows.end() || row->line->seq != id ||
                static_cast<std::uint64_t>(part) > row->line->group_messages.size()) break;
            const auto index = row - after_seq(rows, tab.cleared) + 1;
            if (jump) {
                const bool switching = group_at(tab.group).selected != w + 1;
                select_tab(tab.group, w + 1); // leave the outgoing chat destination and keyboard focus alone
                if (switching) save_manager();
                if (part && !row->line->group_expanded) h.chat->toggle_chat_group(*row->line);
            } else if (part && !row->line->group_expanded) break;
            lua_pushinteger(L, tab.group);
            lua_pushinteger(L, w + 1);
            lua_pushinteger(L, static_cast<lua_Integer>(index));
            lua_pushinteger(L, part);
            return 4;
        }
    }
    lua_pushnil(L);
    return 1;
}

// windowSlot, tabSlot, index, part = hs.ChatLocate(serial, seq[, part])   -- current visible position, or nil
int ChatLocate(lua_State* L) {
    return chat_destination(L, false);
}

// windowSlot, tabSlot, index, part = hs.ChatJump(serial, seq[, part])   -- select and reveal the hit, or nil if stale
int ChatJump(lua_State* L) {
    return chat_destination(L, true);
}

// version, lines = hs.ChatText(slot [, version [, names [, stamps]]])   -- the lines of the window's tab that is up, as
// STML, oldest first; only the version when the script already has it. names (Hailstone): players' names as name
// links. stamps (Hailstone): local arrival time as "12h-seconds", "24h-minutes" or "24h-seconds".
// true and "1" also select "24h-seconds". false, nil and other strings including "off" hide timestamps.
// Each format has its own version. A new line in another window leaves this window's version as it is.
// version, lines, reset, count = hs.ChatText(slot, version, names, stamps, true)   -- Hailstone: the lines added since
// `version` (one this call gave for the same slot, names and stamps) when the script can keep what it has: reset
// false, add `lines` at the end and drop lines from the front until `count` are left. Else reset true and `lines`
// are all of them, as without the last argument. The sixth argument opts in to a single STML entry per group.
// That entry contains the disclosure link and, when open, all of the group's lines.
// The seventh argument opts in to the tab's managed formatting. When stamps is nil, use the tab's timestamp format.
int ChatText(lua_State* L) {
    UiHost& h = host(L);
    int w = up_window(L, 1);
    if (!h.chat || w < 0) {
        lua_pushnil(L);
        return 1;
    }
    sync_lines(*h.chat);
    scan_windows(*h.chat, w);
    const auto& vision = manager().scanned_vision;
    const ChatWnd& c = wnd(w);
    bool names = lua_toboolean(L, 3) != 0;
    auto stamps = TimestampFormat::Off;
    if (lua_type(L, 4) == LUA_TSTRING) {
        std::size_t length = 0;
        const char* value = lua_tolstring(L, 4, &length);
        stamps = timestamp_format(std::string_view(value, length));
    } else if (lua_toboolean(L, 4)) {
        stamps = TimestampFormat::Hours24Seconds;
    }
    bool since = lua_toboolean(L, 5) != 0;
    bool groups = lua_toboolean(L, 6) != 0;
    const bool managed = lua_toboolean(L, 7) != 0;
    if (managed && lua_isnoneornil(L, 4)) stamps = tab_timestamps(w);
    const auto style = managed ? c.formatting : chat_tabs::Formatting{};
    // Bits 0..39 the last line's seq, 40..58 generation, 59 groups, 60 names, 61..62 timestamp format, 63 managed.
    // Keeping the format in the version invalidates the cached lines when the player changes it.
    constexpr std::uint64_t kSeqMask = (std::uint64_t{1} << 40) - 1, kGenMask = (std::uint64_t{1} << 19) - 1;
    auto version = static_cast<lua_Integer>((c.last & kSeqMask) | ((c.gen & kGenMask) << 40) |
                                            (std::uint64_t{groups} << 59) |
                                            (std::uint64_t{names} << 60) | (static_cast<std::uint64_t>(stamps) << 61) |
                                            (std::uint64_t{managed} << 63));
    int given = 0;
    lua_Integer held = lua_tointegerx(L, 2, &given);
    bool have = given && held == version; // before the result goes on the stack
    lua_pushinteger(L, version);
    if (have) return 1;
    // the lines after the script's (its version: the same generation and flags, a last line not past this one's)
    std::uint64_t after = 0;
    bool append = since && given &&
                  (static_cast<std::uint64_t>(held) >> 40) == (static_cast<std::uint64_t>(version) >> 40) &&
                  (static_cast<std::uint64_t>(held) & kSeqMask) <= (c.last & kSeqMask);
    if (append) after = (static_cast<std::uint64_t>(held) & kSeqMask) | (c.last & ~kSeqMask);
    const auto& rows = h.chat->lines.tab(c.serial);
    lua_newtable(L);
    lua_Integer i = 0;
    for (auto it = after_seq(rows, std::max(after, c.cleared)); it != rows.end(); ++it) {
        const auto& l = *it->line;
        auto push = [&](std::string text) {
            plugin::push_made(L, std::move(text)); // (out of this frame before the push: plugin/lua_keep.h)
            lua_rawseti(L, -2, ++i);
        };
        if (l.group_messages.empty()) push(line_stml(l, l.text, names, stamps, vision, style));
        else if (groups) push(group_stml(l, stamps, vision, style));
        else
            for (const auto& message : l.group_messages) push(line_stml(l, message, false, stamps, vision, style));
    }
    if (!since) return 2;
    lua_pushboolean(L, !append);
    lua_pushinteger(L, static_cast<lua_Integer>(groups ? c.count : c.raw_count));
    return 4;
}

// The command plain typed text becomes in a window (InterpretCmd's default channel switch @0x520052 on the
// window's ChatChannel, which WndNotification makes the default while it runs the line).
std::string plain_text_command(const ChatWnd& c, const std::string& text) {
    switch (c.channel) {
    case 0: return "/guildsay " + text;
    case 2: return "/gsay " + text;
    case 4: return "/auction " + text;
    case 5: return "/ooc " + text;
    case 7: return "/tell " + c.tell_target + " " + text;
    case 0xf: return "/rsay " + text;
    case 0x15: return "/fsay " + text;
    case 0x14: return "/chat #" + c.tell_target + " " + text; // ChatServer_SendCommandText("#<channel> text")
    default: return text; // say (shout too)
    }
}

// The one-shot key and focus state below (the chat keys' text, a pending Link All, the page keys, the input's history
// step) is the pack's chat input's alone: a plugin's code in the UI that took it would swallow the player's key, or
// send the loot window's links from its own call. It gets nil and changes nothing.
bool plugin_code() { return !ui::lua::LuaUi::caller_tag().empty(); }

// hs.ChatSubmit(slot, text)   -- a typed line: kept in the history and interpreted (say, /command, ...) with the
// window's channel and language as the defaults. A plugin's line is sent the same way but is not the player's: it
// joins neither the input's history nor makes its window the active one.
void submit_line(UiHost& h, int w, std::string text, bool typed = true) {
    ChatState& s = state();
    if (typed) {
        s.history.push_back(text);
        while (s.history.size() > 40) s.history.pop_front();
        s.history_at = -1;
    }
    if (w < 0) {
        if (h.submit_chat) h.submit_chat(text);
        return;
    }
    if (typed) set_active(w);
    // (':' and '\'' are InterpretCmd's emote and say commands, CMDMODE_EMOTE's and CMDMODE_SAY's: not the channel's)
    bool plain = !text.empty() && text[0] != '/' && text[0] != ';' && text[0] != '[' && text[0] != '#' &&
                 text[0] != ':' && text[0] != '\'';
    // '#' lines go to the default channel too (InterpretCmd: not a command)
    if (!text.empty() && (plain || text[0] == '#')) text = plain_text_command(wnd(w), text);
    std::uint32_t saved = 0;
    if (h.conn) {
        saved = h.conn->chat_language();
        h.conn->use_chat_language(static_cast<std::uint32_t>(wnd(w).language));
    }
    std::uint32_t serial = wnd(w).serial;
    if (h.submit_chat) h.submit_chat(text);
    if (h.conn) {
        // /language typed here sets this window's language (CChatWindow_SetLanguage on the active window)
        std::uint32_t now = h.conn->chat_language();
        if (used(w) && wnd(w).serial == serial && now != static_cast<std::uint32_t>(wnd(w).language)) {
            wnd(w).language = static_cast<int>(now);
            changed();
        }
        h.conn->use_chat_language(saved);
    }
}

// hs.ChatSubmit(slot, text) submits the line through the selected chat window.
int ChatSubmit(lua_State* L) {
    // Each in its own statement, before any std::string exists: a Lua error raised by either longjmps (or throws) past
    // a half-built argument list's destructors.
    const int w = up_window(L, 1);
    const char* text = luaL_checkstring(L, 2);
    submit_line(host(L), w, text, !plugin_code());
    return 0;
}

// sent = hs.ChatSubmitDraft(serial, text)   -- keep the original tab's destination across a search jump.
// Pass the tab’s draftSerial from Windows(). A moved tab retains it. A closed tab or a changed destination returns false.
int ChatSubmitDraft(lua_State* L) {
    auto& h = host(L);
    const auto serial = luaL_checkinteger(L, 1);
    const auto* text = luaL_checkstring(L, 2);
    if (h.in_game && h.chat && h.submit_chat && *text) {
        for (int w = 0; w < kMaxChatWindows; ++w) {
            if (!used(w) || wnd(w).draft_serial() != serial) continue;
            submit_line(h, w, text, !plugin_code());
            lua_pushboolean(L, true);
            return 1;
        }
    }
    lua_pushboolean(L, false);
    return 1;
}

// Pushes the text make() returns: made inside cxx_guard, then out of this frame before the push (push_made), so a push
// that raises leaves nothing of it behind (plugin/lua_keep.h).
template <class F> void push_text(lua_State* L, F&& make) {
    std::string s;
    plugin::cxx_guard(L, [&] { s = make(); });
    plugin::push_made(L, std::move(s));
}

// text, replace = hs.ChatTakeFocus(slot [, typed])   -- when the keyboard goes to the chat input (the chat keys: Enter, ';',
// '/', '['; game/chat_input.h; a tell menu's name): what goes into the active window's input (replace: instead of
// what is typed); nil otherwise and for other windows
//
// The loot window's Link All (request_chat_link_all) goes to the active window too: with `typed` (what its input
// holds, links as their tags) the lines that fill up are sent from here and the text returned replaces the input;
// without it the links are added after what is typed (game::link_all_into_chat).
int ChatTakeFocus(lua_State* L) {
    ChatState& s = state();
    const int w = group_arg(L, 1);
    if (plugin_code()) return 0;
    int to = used(s.focus_window) ? s.focus_window : active_window();
    if (s.link_all && w > 0 && host_of(active_window()) == w) {
        const bool have_typed = lua_type(L, 2) == LUA_TSTRING;
        const char* typed = have_typed ? lua_tostring(L, 2) : "";
        // (the lines and the text in a box the state owns across the pushes: plugin/lua_keep.h)
        auto& r = plugin::lua_keep<game::LinkAllChat>(L);
        plugin::cxx_guard(L, [&] {
            const std::string typed_text = typed;
            r = game::link_all_into_chat(typed_text, *s.link_all);
            if (!have_typed) r.text.erase(0, typed_text.size());
        });
        s.link_all.reset();
        for (const std::string& line : r.sent) submit_line(host(L), up_of(w), line);
        lua_pushlstring(L, r.text.data(), r.text.size());
        lua_pushboolean(L, have_typed);
        return 2;
    }
    if (!s.take_focus || w == 0 || host_of(to) != w) return 0;
    lua_pushlstring(L, s.take_focus->data(), s.take_focus->size());
    lua_pushboolean(L, s.replace_focus);
    s.take_focus.reset();
    s.replace_focus = false;
    s.focus_window = -1;
    return 2;
}

// One step through the lines sent before (older: one further back): the line, "" past the newest, nullopt without
// any.
std::optional<std::string> step_history(bool older) {
    ChatState& s = state();
    if (s.history.empty()) return std::nullopt;
    int n = static_cast<int>(s.history.size());
    if (older) s.history_at = s.history_at < 0 ? n - 1 : std::max(0, s.history_at - 1);
    else if (s.history_at >= 0) s.history_at = s.history_at + 1 < n ? s.history_at + 1 : -1;
    return s.history_at < 0 ? std::string() : s.history[static_cast<std::size_t>(s.history_at)];
}

// text = hs.ChatHistory(slot, older)   -- steps through the lines sent before (older: one further back)
int ChatHistory(lua_State* L) {
    if (plugin_code()) return 0;
    const bool older = lua_toboolean(L, 2) != 0;
    std::optional<std::string> line;
    plugin::cxx_guard(L, [&] { line = step_history(older); });
    if (!line) return 0;
    plugin::push_made(L, std::move(*line)); // (out of this frame before the push: plugin/lua_keep.h)
    return 1;
}

// A slash command's word by its eqstr ("/tell", "/rtarget"), `fallback` without the game's strings.
std::string slash_word(std::uint32_t id, const char* fallback) {
    std::string w = eqstr(id);
    return !w.empty() && w[0] == '/' ? w : std::string(fallback);
}

// text = hs.ChatCycleReply(text, back)   -- CYCLEREPLY (Tab) / CYCLEREPLY_BACK (Shift+Tab) in a chat input holding
// `text` (game::cycle_reply): its new text, nil when it stays
int ChatCycleReply(lua_State* L) {
    UiHost& h = host(L);
    const char* text = luaL_checkstring(L, 1);
    const bool back = lua_toboolean(L, 2) != 0;
    if (!h.conn) return 0;
    // The reply in a box the state owns across its push (plugin/lua_keep.h).
    game::CycleReply& r = plugin::lua_keep<game::CycleReply>(L);
    plugin::cxx_guard(L, [&] {
        r = game::cycle_reply(text, h.conn->social().last_tells, h.conn->last_tell_index(), back,
                              slash_word(13974, "/tell"), slash_word(14202, "/rtarget"));
        for (std::uint32_t id : r.messages) h.conn->system_message(id);
    });
    if (r.text.empty()) return 0;
    lua_pushlstring(L, r.text.data(), r.text.size());
    return 1;
}

// names = hs.ChatReplyNames()   -- the players to reply to, newest first, as the Reply to... menu lists them
// (__LastTell, at most 50); {} with no connection. Reading them leaves the reply keys' index where it is.
int ChatReplyNames(lua_State* L) {
    UiHost& h = host(L);
    const std::vector<std::string>* names = h.conn ? &h.conn->social().last_tells : nullptr;
    lua_createtable(L, names ? static_cast<int>(names->size()) : 0, 0);
    if (!names) return 1;
    for (std::size_t i = 0; i < names->size(); ++i) {
        lua_pushlstring(L, (*names)[i].data(), (*names)[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// dir = hs.ChatPage(slot)   -- the PAGEUP (-1) / PAGEDOWN (1) key for this window's output, once; nil otherwise
int ChatPage(lua_State* L) {
    ChatState& s = state();
    const int w = group_arg(L, 1);
    if (plugin_code()) return 0;
    if (s.page == 0 || w == 0 || host_of(s.page_window) != w) return 0;
    lua_pushinteger(L, s.page);
    s.page = 0;
    return 1;
}

// The name of a window's default channel (the Channel menu's item; a tell's "Tell <player>").
std::string default_name(const ChatWnd& c) {
    if (c.channel == 7) return eqstr(6631) + " " + c.tell_target;
    if (c.channel == 0x14) return c.tell_target;
    for (const auto& it : game::chat_default_items())
        if (it.channel == c.channel) return eqstr(it.eqstr);
    return eqstr(6630);
}

// item, achievement = hs.ChatLinkColors()   -- the character's link colours as 0xRRGGBB, or the stock defaults
// when no game folder is loaded. Say links use the item colour.
int ChatLinkColors(lua_State* L) {
    const auto colors = chat_link_colors();
    lua_pushinteger(L, colors.item);
    lua_pushinteger(L, colors.achievement);
    return 2;
}

// font, active, default, scrollbar, here = hs.ChatInfo(slot)   -- the font of the tab that is up (CChatWindow::
// SetChatFont's index), whether it is the active window, its default channel's name, whether its output has a
// scrollbar, and whether it is the Always Chat Here window
int ChatInfo(lua_State* L) {
    int w = up_window(L, 1);
    if (w < 0) {
        lua_pushinteger(L, 3);
        lua_pushboolean(L, false);
        lua_pushstring(L, "Say");
        lua_pushboolean(L, true);
        lua_pushboolean(L, false);
        return 5;
    }
    lua_pushinteger(L, wnd(w).font);
    lua_pushboolean(L, active_window() == w);
    push_text(L, [w] { return default_name(wnd(w)); });
    lua_pushboolean(L, wnd(w).scrollbar);
    lua_pushboolean(L, manager().locked == w);
    return 5;
}

// hs.ChatSetAlwaysHere(slot, on)   -- the menu's Always Chat Here for the tab that is up (set_locked)
int ChatSetAlwaysHere(lua_State* L) {
    set_locked(up_window(L, 1), lua_toboolean(L, 2) != 0);
    return 0;
}

// hs.ChatActivate(slot)   -- the window's tab that is up becomes the active window (where Enter and the chat keys go)
int ChatActivate(lua_State* L) {
    set_active(up_window(L, 1));
    return 0;
}

// hs.ChatMenu(slot[, modern])   -- full menu for the window's selected tab. With true, open the Modern menu
// for the logical tab slot, including a background tab, without changing the selection.
int ChatMenu(lua_State* L) {
    UiHost& h = host(L);
    const bool modern = lua_isboolean(L, 2) && lua_toboolean(L, 2);
    const int tab = modern ? manager_int(L, 1, 1, kMaxChatWindows).value_or(0) : up_window(L, 1) + 1;
    if (!valid_slot(tab) || !used(tab - 1)) return 0;
    const ImVec2 mp = ui_mouse_pos();
    // A box shown: its menu, opened in the box (it owns the chat settings the menu changes).
    if (h.box_chat_menu && h.box_chat_menu(tab, modern, mp.x, mp.y)) return 0;
    h.open_menu(mp.x, mp.y, chat_context_rows(tab, modern ? ChatMenuStyle::Shortcuts : ChatMenuStyle::Full));
    return 0;
}

// slot = hs.ChatNewWindow([title])   -- a new chat window (New Chat Window); nil when all 32 are in use
int ChatNewWindow(lua_State* L) {
    const int w = chat_tabs::new_window(lua_isstring(L, 1) ? lua_tostring(L, 1) : "");
    if (w == 0) return 0;
    lua_pushinteger(L, w);
    return 1;
}

// hs.ChatCloseWindow(slot)   -- closes a window (not the main one) with its tabs
int ChatCloseWindow(lua_State* L) {
    const lua_Integer slot = luaL_checkinteger(L, 1);
    if (slot < 1 || slot > kMaxChatWindows) return 0;
    const int w = static_cast<int>(slot);
    if (group_used(w)) chat_tabs::close_group(w);
    else chat_tabs::close(w);
    return 0;
}

// tab = hs.ChatNewTab(slot [, title])   -- a new chat window as a tab of this one, brought up; nil when all 32 are in
// use
int ChatNewTab(lua_State* L) {
    const int host = group_arg(L, 1);
    if (tell_group(host) || !chat_tabs::new_tab(host, lua_isstring(L, 2) ? lua_tostring(L, 2) : "")) return 0;
    lua_pushinteger(L, static_cast<lua_Integer>(group_at(host).tabs.size()));
    return 1;
}

// hs.ChatCloseTab(slot, tab)   -- closes one tab and returns its channels to Main Chat
int ChatCloseTab(lua_State* L) {
    chat_tabs::close(tab_arg(L, 2, group_arg(L, 1)));
    return 0;
}

// hs.ChatSelectTab(slot, tab)   -- the tab that is up (a click on it)
int ChatSelectTab(lua_State* L) {
    const int host = group_arg(L, 1);
    chat_tabs::select(host, tab_arg(L, 2, host));
    return 0;
}

// slot = hs.ChatSplitTab(windowSlot, tab)   -- detaches that tab into its own window; nil when unavailable.
int ChatSplitTab(lua_State* L) {
    const int result = chat_tabs::detach(tab_arg(L, 2, group_arg(L, 1)));
    if (result) lua_pushinteger(L, result);
    else lua_pushnil(L);
    return 1;
}

// moved = hs.ChatJoinTab(windowSlot, tab, targetWindowSlot)   -- appends and selects the tab in the target window.
int ChatJoinTab(lua_State* L) {
    const int tab = tab_arg(L, 2, group_arg(L, 1));
    const int target = group_arg(L, 3);
    lua_pushboolean(L, chat_tabs::move(tab, target));
    return 1;
}

// moved = hs.ChatReorderTab(windowSlot, tab, delta)   -- moves left for a negative offset or right for a positive one.
int ChatReorderTab(lua_State* L) {
    const int tab = tab_arg(L, 2, group_arg(L, 1));
    const lua_Integer delta = luaL_checkinteger(L, 3);
    const bool in_range = delta > -chat_tabs::kMaxSlots && delta < chat_tabs::kMaxSlots;
    lua_pushboolean(L, in_range && chat_tabs::reorder(tab, static_cast<int>(delta)));
    return 1;
}

// movedCount = hs.ChatCombineTabs(targetWindowSlot)   -- appends every tab from the other windows to the target.
int ChatCombineTabs(lua_State* L) {
    lua_pushinteger(L, chat_tabs::combine(group_arg(L, 1)));
    return 1;
}

// renamed = hs.ChatSetWindowTitle(windowSlot, title)   -- renames the containing window independently of its tabs.
int ChatSetWindowTitle(lua_State* L) {
    const int group = group_arg(L, 1);
    std::size_t size = 0;
    const char* title = luaL_checklstring(L, 2, &size);
    lua_pushboolean(L, chat_tabs::rename_group(group, std::string_view(title, size)));
    return 1;
}

// updated = hs.ChatSetTabFlash(windowSlot, tab, enabled)   -- enables or disables background-message highlights.
int ChatSetTabFlash(lua_State* L) {
    const int tab = tab_arg(L, 2, group_arg(L, 1));
    luaL_checktype(L, 3, LUA_TBOOLEAN);
    lua_pushboolean(L, chat_tabs::set_highlight(tab, lua_toboolean(L, 3) != 0));
    return 1;
}

// updated = hs.ChatSetTabFlashColor(windowSlot, tab [, rgb])   -- sets 0xRRGGBB, or restores red with nil or omission.
int ChatSetTabFlashColor(lua_State* L) {
    const int tab = tab_arg(L, 2, group_arg(L, 1));
    std::optional<std::uint32_t> color;
    if (!lua_isnoneornil(L, 3)) {
        const lua_Integer rgb = luaL_checkinteger(L, 3);
        if (rgb < 0 || rgb > 0xffffff) {
            lua_pushboolean(L, 0);
            return 1;
        }
        color = static_cast<std::uint32_t>(rgb);
    }
    lua_pushboolean(L, chat_tabs::set_color(tab, color));
    return 1;
}

// updated = hs.ChatSetTabScrollbar(windowSlot, tab, enabled)   -- enables or disables the tab's output scrollbar.
int ChatSetTabScrollbar(lua_State* L) {
    const int tab = tab_arg(L, 2, group_arg(L, 1));
    luaL_checktype(L, 3, LUA_TBOOLEAN);
    lua_pushboolean(L, chat_tabs::set_scrollbar(tab, lua_toboolean(L, 3) != 0));
    return 1;
}

// hs.ChatSetTitle(slot, title [, tab])   -- renames the selected tab or the given tab position.
int ChatSetTitle(lua_State* L) {
    const int tab = tab_arg(L, 3, group_arg(L, 1), true);
    std::size_t size = 0;
    const char* title = luaL_checklstring(L, 2, &size);
    chat_tabs::rename_tab(tab, std::string_view(title, size));
    return 0;
}

// filters = hs.ChatFilters(slot)   -- the Filters menu for the tab that is up: { id (the channel), group ("Filters",
// "Chat Channel", "Melee", "Spells"; eqstr names; Hailstone's extended submenus by their names), name, on (the
// channel goes to this window), menu and parent (the ChatFilterMenu of the item's menu and of the menu that holds
// it; hs.ChatFilterGroups) } in the menu's order
int ChatFilters(lua_State* L) {
    int w = up_window(L, 1);
    lua_newtable(L);
    if (w < 0) return 1;
    // (the channels in a box the state owns across the pushes, under the list: plugin/lua_keep.h)
    auto& joined = plugin::lua_keep<std::vector<std::string>>(L);
    lua_insert(L, -2);
    plugin::cxx_guard(L, [&] { joined = joined_channels(); });
    lua_Integer n = 0;
    for (const auto& it : game::chat_filter_items()) {
        if (it.menu == game::ChatFilterMenu::ChatChannel &&
            static_cast<std::size_t>(it.channel - game::kChatChannelFirstServer) >= joined.size())
            continue;
        lua_createtable(L, 0, 6);
        lua_pushinteger(L, it.channel);
        lua_setfield(L, -2, "id");
        push_text(L, [&it] { return filter_group_text(it.menu); });
        lua_setfield(L, -2, "group");
        lua_pushinteger(L, static_cast<lua_Integer>(it.menu));
        lua_setfield(L, -2, "menu");
        lua_pushinteger(L, static_cast<lua_Integer>(filter_group_parent(it.menu)));
        lua_setfield(L, -2, "parent");
        push_text(L, [&] { return filter_text(it, joined); });
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, manager().channel_map[it.channel] == w);
        lua_setfield(L, -2, "on");
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

// groups = hs.ChatFilterGroups()   -- the Filters menu's submenus: { id (ChatFilterMenu), parent (0: the Filters
// menu), name }; Chat Channel, Melee and Spells, then Hailstone's Extended (server) and its submenus
int ChatFilterGroups(lua_State* L) {
    const auto groups = game::chat_filter_groups();
    lua_createtable(L, static_cast<int>(groups.size()), 0);
    lua_Integer index = 0;
    for (const auto& group : groups) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, static_cast<lua_Integer>(group.menu));
        lua_setfield(L, -2, "id");
        lua_pushinteger(L, static_cast<lua_Integer>(group.parent));
        lua_setfield(L, -2, "parent");
        push_text(L, [&group] { return filter_group_text(group.menu); });
        lua_setfield(L, -2, "name");
        lua_rawseti(L, -2, ++index);
    }
    return 1;
}

// hs.ChatSetFilter(slot, id, on)   -- the channel to the tab that is up (on) or back to the main window; id may be a
// group's name (hs.ChatFilters' group): its ALL
int ChatSetFilter(lua_State* L) {
    int w = up_window(L, 1);
    if (w < 0) return 0;
    bool on = lua_toboolean(L, 3) != 0;
    if (lua_type(L, 2) == LUA_TSTRING) {
        std::string group = lua_tostring(L, 2);
        auto apply_group = [&](game::ChatFilterMenu menu) {
            if (group != filter_group_text(menu)) return false;
            if (on) all_channels(w, menu);
            else hide_channels(w, menu);
            return true;
        };
        if (apply_group(game::ChatFilterMenu::Filters)) return 0;
        for (const auto& descriptor : game::chat_filter_groups())
            if (apply_group(descriptor.menu)) break;
        return 0;
    }
    lua_Integer ch = luaL_checkinteger(L, 2);
    if (ch < 0 || ch >= game::kChatChannelCount) return 0;
    auto joined = joined_channels(); // (after the check: a failed one longjmps past destructors)
    for (const auto& it : game::chat_filter_items()) {
        if (it.channel != ch) continue;
        bool here = manager().channel_map[it.channel] == w;
        if (here != on) toggle_channel(w, it.channel, filter_text(it, joined));
    }
    return 0;
}

// hs.ChatSetFont(slot, font)   -- the font of the tab that is up (CChatWindow::SetChatFont's index)
int ChatSetFont(lua_State* L) {
    int w = up_window(L, 1);
    if (w < 0) return 0;
    wnd(w).font = static_cast<int>(std::clamp<lua_Integer>(luaL_checkinteger(L, 2), 0, 10));
    changed();
    return 0;
}

// face = hs.ChatFontFace(slot)   -- Hailstone: the font face of the tab that is up, a family of the UI font list;
// "" for the UI's own face
int ChatFontFace(lua_State* L) {
    int w = up_window(L, 1);
    if (w < 0) return 0;
    lua_pushlstring(L, wnd(w).face.data(), wnd(w).face.size());
    return 1;
}

// hs.ChatSetFontFace(slot, face)   -- Hailstone: the font face of the tab that is up ("" or nil: the UI's), kept with
// the tab; drawn once the client has loaded it (from the next frame), else in the UI's face
int ChatSetFontFace(lua_State* L) {
    int w = up_window(L, 1);
    if (w < 0) return 0;
    std::size_t length = 0;
    const char* face = lua_type(L, 2) == LUA_TSTRING ? lua_tolstring(L, 2, &length) : "";
    wnd(w).face = font_face_name(std::string_view(face, length));
    changed();
    return 0;
}

// on, texts = hs.ChatTextFilters()   -- Hailstone: MacroQuest's /filter name (mq/chat_text_filter.h): whether it is
// on, and its texts in the order added ('*' first: anywhere in a line; otherwise how a line starts, case ignored).
// Nothing without the client's automation.
int ChatTextFilters(lua_State* L) {
    UiHost* h = state().host;
    if (!h || !h->chat_text_filters) return 0;
    lua_pushboolean(L, h->chat_text_filters->enabled());
    const auto& names = h->chat_text_filters->names();
    lua_createtable(L, static_cast<int>(names.size()), 0);
    for (std::size_t i = 0; i < names.size(); ++i) {
        lua_pushlstring(L, names[i].data(), names[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 2;
}

// hs.ChatSetTextFiltersOn(on)   -- Hailstone: /filter name on|off
int ChatSetTextFiltersOn(lua_State* L) {
    UiHost* h = state().host;
    if (h && h->chat_text_filters) h->chat_text_filters->set_enabled(lua_toboolean(L, 1) != 0);
    return 0;
}

// added = hs.ChatAddTextFilter(text)   -- Hailstone: /filter name add; false for an empty text, "*" alone or one listed already
int ChatAddTextFilter(lua_State* L) {
    UiHost* h = state().host;
    std::size_t length = 0;
    const char* text = luaL_checklstring(L, 1, &length);
    lua_pushboolean(L, h && h->chat_text_filters && h->chat_text_filters->add(std::string_view(text, length)));
    return 1;
}

// removed = hs.ChatRemoveTextFilter(text)   -- Hailstone: /filter name remove (case ignored); false when not listed
int ChatRemoveTextFilter(lua_State* L) {
    UiHost* h = state().host;
    std::size_t length = 0;
    const char* text = luaL_checklstring(L, 1, &length);
    lua_pushboolean(L, h && h->chat_text_filters && h->chat_text_filters->remove(std::string_view(text, length)));
    return 1;
}

// format = hs.ChatTimestamps(slot)   -- Hailstone: the timestamp format of the tab that is up ("off",
// "12h-seconds", "24h-minutes" or "24h-seconds"), for hs.ChatText's stamps; a tab with none of its own yet has the
// UI pack's old shared chat.timestamps
int ChatTimestamps(lua_State* L) {
    int w = up_window(L, 1);
    if (w < 0) return 0;
    const auto value = timestamp_value(tab_timestamps(w));
    lua_pushlstring(L, value.data(), value.size());
    return 1;
}

// hs.ChatSetTimestamps(slot, format)   -- Hailstone: the timestamp format of the tab that is up, as hs.ChatTimestamps
// names them (true and "1" are "24h-seconds"; anything else off); kept with the tab
int ChatSetTimestamps(lua_State* L) {
    int w = up_window(L, 1);
    if (w < 0) return 0;
    auto format = TimestampFormat::Off;
    if (lua_type(L, 2) == LUA_TSTRING) {
        std::size_t length = 0;
        const char* value = lua_tolstring(L, 2, &length);
        format = timestamp_format(std::string_view(value, length));
    } else if (lua_toboolean(L, 2)) {
        format = TimestampFormat::Hours24Seconds;
    }
    set_tab_timestamps(w, format);
    return 0;
}

// names = hs.ChatDefaultChannels()   -- the Channel menu's items (hs.ChatSetDefault's order, 0-based)
int ChatDefaultChannels(lua_State* L) {
    const auto items = game::chat_default_items();
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (std::size_t i = 0; i < items.size(); ++i) {
        push_text(L, [&] { return eqstr(items[i].eqstr); });
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// hs.ChatSetDefault(slot, index)   -- the Channel menu's item for the tab that is up (a disabled one does nothing)
int ChatSetDefault(lua_State* L) {
    int w = up_window(L, 1);
    lua_Integer d = luaL_checkinteger(L, 2);
    auto items = game::chat_default_items();
    if (w < 0 || d < 0 || d >= static_cast<lua_Integer>(items.size()) || !items[static_cast<std::size_t>(d)].enabled) return 0;
    const auto& it = items[static_cast<std::size_t>(d)];
    set_default(w, it.channel, 0, eqstr(it.eqstr));
    return 0;
}

// hs.ChatClear(slot [, tab])   -- empties the selected tab or the given tab position.
int ChatClear(lua_State* L) {
    chat_tabs::clear(tab_arg(L, 2, group_arg(L, 1), true));
    return 0;
}

// on = hs.ChatTellWindows()   /   hs.ChatSetTellWindows(on)   -- tells in a window per player
int ChatTellWindows(lua_State* L) {
    lua_pushboolean(L, tell_windows_on());
    return 1;
}
// hs.ChatSetTellWindows(enabled) controls separate tell windows.
int ChatSetTellWindows(lua_State* L) {
    set_tell_windows(lua_toboolean(L, 1) != 0);
    return 0;
}

// modes = hs.ChatHitModes()   -- { id, name, mode, modes = { names } } per melee report category (CChatWindowManager
// +0x224..: 0 Normal, 1 Abbreviated, 2 Number Only / Miss Only)   /   hs.ChatSetHitMode(index, mode)  (1-based
// index; 7: ALL, 8..11 Hailstone's spell categories). ALL's mode is -1 when the categories differ.
int ChatHitModes(lua_State* L) {
    lua_newtable(L);
    for (int cat = 0; cat < 7 + static_cast<int>(game::SpellHitModes{}.size()); ++cat) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, cat + 1);
        lua_setfield(L, -2, "id");
        push_text(L, [cat] { return hit_category_name(cat); });
        lua_setfield(L, -2, "name");
        lua_pushinteger(L, hit_mode_value(cat));
        lua_setfield(L, -2, "mode");
        lua_createtable(L, 3, 0);
        for (int mode = 0; mode < 3; ++mode) {
            push_text(L, [cat, mode] { return eqstr(game::hit_mode_eqstr(cat, mode)); });
            lua_rawseti(L, -2, mode + 1);
        }
        lua_setfield(L, -2, "modes");
        lua_rawseti(L, -2, cat + 1);
    }
    return 1;
}
// hs.ChatSetHitMode(index, mode) sets a one-based hit filter entry to mode 0, 1 or 2. Invalid ranges do nothing.
int ChatSetHitMode(lua_State* L) {
    lua_Integer index = luaL_checkinteger(L, 1);
    lua_Integer mode = luaL_checkinteger(L, 2);
    if (index < 1 || index > 7 + static_cast<lua_Integer>(game::SpellHitModes{}.size()) || mode < 0 || mode > 2) return 0;
    set_hit_mode(static_cast<int>(index - 1), static_cast<int>(mode));
    return 0;
}

// hs.ChatLink(slot, message, data)   -- a link clicked in the output: 27 an item link (asks the server for it), 1001
// a name link (open_tell), 1002 a validated achievement snapshot, 1003 a message group in this tab.
int ChatLink(lua_State* L) {
    UiHost& h = host(L);
    if (luaL_checkinteger(L, 2) == kChatGroupLink) {
        if (!h.chat || plugin_code()) return 0;
        const int w = up_window(L, 1);
        if (w < 0) return 0;
        std::size_t length = 0;
        const char* data = luaL_checklstring(L, 3, &length);
        std::uint64_t seq = 0;
        const auto [end, error] = std::from_chars(data, data + length, seq);
        if (error != std::errc{} || end != data + length || seq <= wnd(w).cleared) return 0;
        sync_lines(*h.chat);
        const auto& rows = h.chat->lines.tab(wnd(w).serial);
        const auto it = after_seq(rows, seq - 1);
        if (it != rows.end() && it->line->seq == seq) h.chat->toggle_chat_group(*it->line);
        return 0;
    }
    if (luaL_checkinteger(L, 2) == kNameLink) {
        open_tell(luaL_checkstring(L, 3)); // (the chat input's: the display's)
        return 0;
    }
    const int kind = static_cast<int>(luaL_checkinteger(L, 2));
    if (kind != kAchievementLink && kind != 27) return 0;
    std::size_t length = 0;
    const char* data = luaL_checklstring(L, 3, &length);
    // A box shown: the link asks the server through the box, whose windows show the answer.
    if (h.box_chat_link && h.box_chat_link(kind, std::string(data, length))) return 0;
    link_clicked(h, kind, std::string_view(data, length));
    return 0;
}

} // namespace

std::vector<UiHost::MenuRow> chat_context_rows(int tab, ChatMenuStyle style) {
    return valid_slot(tab) && used(tab - 1) ? chat_menu(tab - 1, style) : std::vector<UiHost::MenuRow>{};
}

namespace chat_tabs {

void settings_changed() {
    ++manager().settings_revision;
    core::ui_revision::bump(core::ui_revision::Source::Ui);
}

Group group(int host) {
    if (!group_used(host)) return {};
    const ChatGroup& g = group_at(host);
    const bool tells = tell_group(host);
    const std::string_view title = !g.name.empty() ? std::string_view(g.name)
        : tells ? std::string_view("Tells") : std::string_view(wnd(g.tabs.front() - 1).name);
    return {host, title, g.tabs, g.selected, host_of(0) == host, tells, g.select};
}

Tab tab(int slot) {
    if (!valid_slot(slot) || !used(slot - 1)) return {};
    const ChatWnd& c = wnd(slot - 1);
    return {slot, c.serial, c.name, c.tell, c.unread, c.flash, c.flash_color, c.tells_in, c.scrollbar};
}

int group_of(int tab) { return valid_slot(tab) ? host_of(tab - 1) : 0; }
int active_group() { return host_of(used(manager().active) ? manager().active : 0); }
int active_tab() { return up_of(active_group()) + 1; }

void consume_selection(int host) {
    if (group_used(host)) group_at(host).select = false;
}

namespace {

bool valid_title(std::string_view title) {
    return !title.empty() && title.find_first_of("\r\n\0", 0, 3) == std::string_view::npos;
}

void move_tab(int tab, int source, int destination) {
    remove_tab(source, tab);
    insert_tab(destination, tab);
    select_tab(destination, tab);
    set_active(tab - 1);
}

// The menu's rename dialogs take 15 characters, as Rename Window's does in the original (0x2c:
// CTextEntryWnd::Activate(this, 0, eqstr 3141, 1, 15, the name)). hs.ChatSetTitle / ChatSetWindowTitle and /chattabs
// keep Hailstone's 64.
bool prompt_title(std::string_view title, std::string prompt, std::function<void(const std::string&)> done) {
    UiHost* h = chat_host();
    if (!h) return false;
    UiHost::TextEntry entry;
    entry.prompt = std::move(prompt);
    entry.max_chars = 15;
    entry.text = title;
    entry.done = std::move(done);
    h->text_entry = std::move(entry);
    return true;
}

} // namespace

int new_window(std::string_view title) {
    const int w = create_window();
    if (w < 0) return 0;
    const int host = vacant_group(w + 1);
    if (valid_title(title)) wnd(w).name = title.substr(0, 64);
    insert_tab(host, w + 1);
    changed();
    return host;
}

int new_tab(int host, std::string_view title) {
    if (!group_used(host)) return 0;
    sync_current_chat();
    const int w = create_window();
    if (w < 0) return 0;
    if (valid_title(title)) wnd(w).name = title.substr(0, 64);
    insert_tab(host, w + 1);
    select_tab(host, w + 1);
    set_active(w);
    changed();
    return w + 1;
}

bool select(int host, int tab) {
    if (group_of(tab) != host || !group_used(host)) return false;
    sync_current_chat();
    const bool was_selected = group_at(host).selected == tab;
    select_tab(host, tab);
    set_active(tab - 1);
    if (!was_selected) save_manager();
    return true;
}

bool close(int tab) {
    if (tab <= 1 || !group_of(tab)) return false;
    free_tab(tab - 1);
    changed();
    return true;
}

bool close_group(int host) {
    if (!group_used(host) || host == host_of(0)) return false;
    while (group_used(host)) free_tab(group_at(host).tabs.back() - 1);
    changed();
    return true;
}

int detach(int tab) {
    const int source = group_of(tab);
    if (!source || group_at(source).tabs.size() < 2) return 0;
    sync_current_chat();
    const int destination = vacant_group(tab);
    move_tab(tab, source, destination);
    group_at(destination).name = wnd(tab - 1).name;
    if (UiHost* h = chat_host()) position_detached_chat(*h, source, destination);
    save_manager();
    return destination;
}

bool move(int tab, int host) {
    const int source = group_of(tab);
    if (!source || source == host || !group_used(host)) return false;
    sync_current_chat();
    move_tab(tab, source, host);
    save_manager();
    return true;
}

bool reorder(int tab, int delta) {
    const int host = group_of(tab);
    if (!host || !delta) return false;
    sync_current_chat();
    auto& tabs = group_at(host).tabs;
    const auto position = std::find(tabs.begin(), tabs.end(), tab);
    const auto index = position - tabs.begin();
    const auto next = static_cast<std::int64_t>(index) + delta;
    if (next < 0 || next >= static_cast<std::int64_t>(tabs.size())) return false;
    const auto target = tabs.begin() + static_cast<std::ptrdiff_t>(next);
    if (target < position) std::rotate(target, position, position + 1);
    else std::rotate(position, position + 1, target + 1);
    select_tab(host, tab);
    set_active(tab - 1);
    save_manager();
    return true;
}

int combine(int host) {
    if (!group_used(host)) return 0;
    sync_current_chat();
    int moved = 0;
    for (int source = 1; source <= kMaxChatWindows; ++source) {
        if (source == host) continue;
        while (group_used(source)) {
            move_tab(group_at(source).tabs.front(), source, host);
            ++moved;
        }
    }
    if (moved) save_manager();
    return moved;
}

bool combine_into(int source, int destination) {
    if (source == destination || !group_used(source) || !group_used(destination)) return false;
    sync_current_chat();
    while (group_used(source)) move_tab(group_at(source).tabs.front(), source, destination);
    save_manager();
    return true;
}

bool rename_group(int host, std::string_view title) {
    if (!group_used(host) || !valid_title(title)) return false;
    group_at(host).name = title.substr(0, 64);
    save_manager();
    return true;
}

bool rename_tab(int tab, std::string_view title) {
    if (!group_of(tab) || !valid_title(title)) return false;
    wnd(tab - 1).name = title.substr(0, 64);
    save_manager();
    return true;
}

bool prompt_rename_group(int host) {
    if (!group_used(host)) return false;
    const std::uint32_t serial = group_at(host).serial;
    return prompt_title(group(host).title, eqstr(game::kStrRenamePrompt), [host, serial](const std::string& title) {
        if (group_used(host) && group_at(host).serial == serial) rename_group(host, title);
    });
}

bool prompt_rename_tab(int slot) {
    if (!group_of(slot)) return false;
    const Tab c = tab(slot);
    return prompt_title(c.title, "Tab title:", [slot, serial = c.serial](const std::string& title) {
        if (used(slot - 1) && wnd(slot - 1).serial == serial) rename_tab(slot, title);
    });
}

bool clear(int tab) {
    UiHost* h = chat_host();
    if (!group_of(tab) || !h || !h->chat) return false;
    auto& c = wnd(tab - 1);
    c.cleared = h->chat->revision;
    c.unread = false;
    c.unread_at.reset();
    ++manager().serial;
    return true;
}

bool set_highlight(int tab, bool on) {
    if (!group_of(tab)) return false;
    auto& c = wnd(tab - 1);
    if (c.flash == on) return true;
    sync_current_chat();
    c.flash = on;
    if (!on) c.unread_at.reset();
    if (!c.tell && manager().ini) save_window(*manager().ini, tab - 1);
    settings_changed();
    return true;
}

bool set_color(int tab, std::optional<std::uint32_t> rgb) {
    if (!group_of(tab) || (rgb && *rgb > 0xffffff)) return false;
    auto& c = wnd(tab - 1);
    if (c.flash_color == rgb) return true;
    c.flash_color = rgb;
    if (!c.tell && manager().ini) save_window(*manager().ini, tab - 1);
    settings_changed();
    return true;
}

bool set_scrollbar(int tab, bool on) {
    if (!group_of(tab)) return false;
    auto& c = wnd(tab - 1);
    if (c.scrollbar == on) return true;
    c.scrollbar = on;
    if (!c.tell && manager().ini) save_window(*manager().ini, tab - 1);
    settings_changed();
    return true;
}

Formatting formatting(int tab) { return group_of(tab) ? wnd(tab - 1).formatting : Formatting{}; }

bool set_formatting(int tab, const Formatting& style) {
    if (!group_of(tab) || style.class_label < ClassLabel::Off || style.class_label > ClassLabel::FullName ||
        style.tags < ChannelTags::Standard || style.tags > ChannelTags::Short ||
        style.stamp_color.value_or(0) > 0xffffff) return false;
    auto& window = wnd(tab - 1);
    if (window.formatting == style) return true;
    window.formatting = style;
    window.gen = manager().next_gen++;
    manager().search.serial = 0; // compact formatting can replace the visible sentence
    if (auto* ini = manager().ini) save_window(*ini, tab - 1);
    settings_changed();
    core::ui_revision::bump(core::ui_revision::Source::Chat);
    return true;
}

std::string_view timestamps(int tab) {
    return group_of(tab) ? timestamp_value(tab_timestamps(tab - 1)) : std::string_view("off");
}

bool set_timestamps(int tab, std::string_view value) {
    if (!group_of(tab)) return false;
    const auto format = timestamp_format(value);
    if (value != timestamp_value(format) && value != "1") return false;
    set_tab_timestamps(tab - 1, format);
    return true;
}

std::vector<std::string> formatting_preview(int tab) {
    if (!group_of(tab)) return {};
    const int channel = wnd(tab - 1).channel;
    const auto style = formatting(tab);
    const auto stamps = tab_timestamps(tab - 1);
    const auto vision = ui::chat_vision();
    const auto row = [&](std::string_view name, std::string_view text, std::uint8_t level,
                         std::uint8_t class_id, bool mention, int second, int minute) {
        ui::ChatLine line;
        if (name.empty()) {
            line.text = text;
            line.rgb = 0xa7b6c7;
        } else {
            line.rgb = 0xa9d7ac;
            line.presentation.channel = channel == 7 || channel == 14 ? 7 : channel == 8 ? 8 : 0;
            line.presentation.speaker = name;
            line.presentation.body = text;
            line.presentation.class_id = class_id;
            line.presentation.level = level;
            if (mention) line.presentation.mention = "Alden";
            const char* verb = "tells the guild";
            if (line.presentation.channel == 7) verb = "tells you";
            else if (line.presentation.channel == 8) verb = "says";
            line.text = std::format("{} {}, ‘{}’", name, verb, text);
        }
        return line_stml(line, line.text, false, stamps, vision, style, 20 * 3600 + minute * 60 + second);
    };
    return {
        row("Mira", "Alden, port to West Commons in five.", 65, 2, true, 5, 41),
        row("Thalen", "Ready when you are.", 62, 8, false, 32, 41),
        row("Fenwick", "I’ll meet you at the gate.", 0, 0, false, 8, 42),
        row({}, "You have entered the Commonlands.", 0, 0, false, 18, 42)};
}

bool highlight_visible(int tab, double now) {
    if (!group_of(tab)) return false;
    const auto start = wnd(tab - 1).unread_at;
    if (!start) return false;
    const double elapsed = std::max(now - *start, 0.0);
    return elapsed >= 5.0 || static_cast<int>(elapsed * 2.0) % 2 == 0;
}

std::optional<double> highlight_next_change(int tab, double now) {
    if (!group_of(tab)) return std::nullopt;
    const auto start = wnd(tab - 1).unread_at;
    if (!start) return std::nullopt;
    const double elapsed = std::max(now - *start, 0.0);
    if (elapsed >= 5.0) return std::nullopt; // lit for good
    return (std::floor(elapsed * 2.0) + 1.0) / 2.0 - elapsed;
}

} // namespace chat_tabs

namespace {

// ---------------------------------------------------------------- the chat history (Hailstone)
// chat_history.txt: a header, then one line per chat line, oldest first: channel, rgb, colour, time (std::time, 0
// unknown), peer and text, tab-separated (\\, \t, \n, \r escaped in the text and peer). A group marker supplies
// the count and title for the following records. Older clients skip the marker and read the individual lines.

std::string history_escape(std::string_view v) {
    std::string out;
    for (char ch : v) {
        if (ch == '\\') out += "\\\\";
        else if (ch == '\t') out += "\\t";
        else if (ch == '\n') out += "\\n";
        else if (ch == '\r') out += "\\r";
        else out += ch;
    }
    return out;
}

std::string history_unescape(std::string_view v) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (v[i] != '\\' || i + 1 == v.size()) {
            out += v[i];
            continue;
        }
        char n = v[++i];
        out += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n;
    }
    return out;
}

// The history's lines into the chat ahead of this session's, each in the window its colour goes to now (a tell
// makes no tell window), then a mark where the session starts. Once per entry into the world.
void restore_chat_history(UiHost& host, const std::filesystem::path& file) {
    ChatState& s = state();
    if (s.history_file != file) {
        s.history_file = file;
        s.history_restored = false;
    }
    if (s.history_restored || !host.chat || file.empty()) return;
    s.history_restored = true;
    // Until the file is known to be whole and current, the next save writes it whole (save_chat_history).
    s.history_appendable.clear();
    s.history_saved_seq = 0;
    core::file_writer().settle(file); // the lines appended at the last camp are in
    std::ifstream in(file);
    std::string line;
    if (!in || !std::getline(in, line) || (line != kHistoryHeader && line != kHistoryHeaderV1)) return;
    const bool timed = line == kHistoryHeader;
    std::size_t records = 0; // the file's lines, to have it written whole again once the appends made it long
    const bool group_markers = timed;
    const int fields = timed ? 5 : 4;
    std::deque<ui::ChatLine> old;
    std::size_t group_begin = 0, group_count = 0;
    std::string group_title;
    while (std::getline(in, line)) {
        ++records;
        if (group_markers && line.starts_with(kHistoryGroup)) {
            while (old.size() > kHistoryLines) old.pop_front();
            group_count = 0;
            const std::string_view metadata = std::string_view(line).substr(kHistoryGroup.size());
            const auto separator = metadata.find('\t');
            if (separator == std::string_view::npos) continue;
            std::size_t count = 0;
            const auto [end, error] = std::from_chars(metadata.data(), metadata.data() + separator, count);
            if (error != std::errc{} || end != metadata.data() + separator || count == 0 || count > kHistoryLines)
                continue;
            group_title = history_unescape(metadata.substr(separator + 1));
            if (group_title.empty() || group_title.find_first_of("\r\n\0", 0, 3) != std::string::npos) continue;
            group_begin = old.size();
            group_count = count;
            continue;
        }
        std::vector<std::string_view> f;
        std::size_t at = 0;
        for (int k = 0; k < fields; ++k) {
            std::size_t tab = line.find('\t', at);
            if (tab == std::string::npos) break;
            f.push_back(std::string_view(line).substr(at, tab - at));
            at = tab + 1;
        }
        if (static_cast<int>(f.size()) != fields) continue;
        ui::ChatLine l;
        l.channel = static_cast<ui::ChatChannel>(std::atoi(std::string(f[0]).c_str()));
        l.rgb = static_cast<std::uint32_t>(std::strtoul(std::string(f[1]).c_str(), nullptr, 16));
        {
            // The colour, and a route of its own after a colon ("325:77"; an older client reads the colour alone).
            const std::string color(f[2]);
            char* end = nullptr;
            l.color = static_cast<std::uint32_t>(std::strtoul(color.c_str(), &end, 10));
            if (end && *end == ':') {
                const long route = std::strtol(end + 1, nullptr, 10);
                if (route >= 0 && route < game::kChatChannelCount) l.route = static_cast<int>(route);
            }
        }
        if (timed) l.time = std::strtoll(std::string(f[3]).c_str(), nullptr, 10);
        l.peer = history_unescape(f[timed ? 4 : 3]);
        l.text = history_unescape(std::string_view(line).substr(at));
        l.restored = true;
        old.push_back(std::move(l));
        if (group_count && old.size() == group_begin + group_count) {
            auto first = old.begin() + static_cast<std::ptrdiff_t>(group_begin);
            if (std::all_of(first, old.end(), [&](const ui::ChatLine& row) {
                    return row.channel == ui::ChatChannel::System && row.peer.empty() && row.time == first->time &&
                           row.color == first->color && row.rgb == first->rgb;
                })) {
                first->group_messages.reserve(group_count);
                for (auto it = first; it != old.end(); ++it) first->group_messages.push_back(std::move(it->text));
                first->text = std::move(group_title);
                old.erase(first + 1, old.end());
            }
            group_count = 0;
        }
        if (group_count == 0)
            while (old.size() > kHistoryLines) old.pop_front();
    }
    while (old.size() > kHistoryLines) old.pop_front();
    // The appends go on in a current file that is not much longer than what it keeps; one an older client wrote, or
    // one that grew past twice that (sessions that ended without a camp), is written whole at the next save.
    const bool appendable = timed && records <= 2 * kHistoryLines;
    if (old.empty()) {
        if (appendable) s.history_appendable = file; // (the session's lines all to come)
        return;
    }
    ui::ChatLine mark;
    mark.text = std::string(kHistoryMark);
    mark.rgb = 0x8a8a8a; // grey
    mark.restored = true;
    mark.window = wnd(0).serial;
    const std::size_t n = old.size();
    for (auto& row : old) row.window = wnd(routed_window(row)).serial;
    old.push_back(std::move(mark));
    auto& lines = host.chat->lines;
    lines.prepend(old);
    // Restored lines come before the current session, so renumber in chronological order.
    host.chat->revision += n + 1;
    auto seq = host.chat->revision - lines.size();
    if (appendable) {
        s.history_appendable = file;
        s.history_saved_seq = seq + n + 1; // the mark: the lines after it are this session's
    }
    for (auto& row : lines) row.seq = ++seq;
    log::info("chat history: {} lines from {}", n, file.string());
}

} // namespace

void chat_open_tell(const std::string& name) { open_tell(name); }

void UiApi::reload_chat_colors() {
    state().colors_loaded = false;
    ++state().colors;
    core::ui_revision::bump(core::ui_revision::Source::Chat);
}

namespace {
// A chat line's records in chat_history.txt (a group's marker and its messages).
void format_history_line(std::string& out, const ui::ChatLine& l) {
    if (l.restored && l.text == kHistoryMark && l.group_messages.empty()) return;
    const auto write = [&](std::string_view text) {
        out += std::to_string(static_cast<int>(l.channel));
        out += '\t';
        out += std::format("{:x}", l.rgb);
        out += '\t';
        out += std::to_string(l.color);
        if (l.route >= 0) out += ':' + std::to_string(l.route);
        out += '\t';
        out += std::to_string(l.time);
        out += '\t';
        out += history_escape(l.peer);
        out += '\t';
        out += history_escape(text);
        out += '\n';
    };
    if (l.group_messages.empty()) {
        write(l.text);
    } else {
        out += kHistoryGroup;
        out += std::to_string(l.group_messages.size());
        out += '\t';
        out += history_escape(l.text);
        out += '\n';
        for (const auto& message : l.group_messages) write(message);
    }
}
} // namespace

void save_chat_history(bool ending) {
    // On the file thread (core/file_writer.h). While in the world only the lines that came since the last save are
    // appended (none came: nothing is written); a camp or the end writes the file whole, its last kHistoryLines
    // lines, which keeps it from growing.
    ChatState& s = state();
    UiHost* h = s.host;
    if (!h || !h->chat || s.history_file.empty()) {
        if (ending) s.detach_history();
        return;
    }
    sync_lines(*h->chat);
    const auto& lines = h->chat->lines;
    if (lines.empty()) {
        if (ending) s.detach_history();
        return;
    }
    std::string out;
    if (ending || s.history_appendable != s.history_file) {
        const std::size_t first = lines.size() > kHistoryLines ? lines.size() - kHistoryLines : 0;
        out += kHistoryHeader;
        out += '\n';
        for (auto it = std::next(lines.begin(), static_cast<std::ptrdiff_t>(first)); it != lines.end(); ++it)
            format_history_line(out, *it);
        core::file_writer().replace(s.history_file, std::move(out));
        s.history_appendable = s.history_file;
    } else {
        // The lines after the last one saved (seq rises through the buffer; lines leave from anywhere in it).
        auto from = lines.end();
        while (from != lines.begin() && std::prev(from)->seq > s.history_saved_seq) --from;
        for (auto it = from; it != lines.end(); ++it)
            if (!it->restored) format_history_line(out, *it);
        if (!out.empty()) {
            core::file_writer().append(s.history_file, std::move(out));
            core::file_writer().close(s.history_file); // (every 10 s at most: not held open between)
        }
    }
    s.history_saved_seq = lines.back().seq;
    // The same view can receive a new MOTD and exit again before another character loads a layout.
    if (ending) s.detach_history();
}

void forget_chat_history() { state().detach_history(); }

// The chat state keeps the host it was last given: forget one that goes away (a test's, a closed session's), so the
// user colours do not read through it later (a label's colour without an UiApi).
void forget_chat_requests() {
    ChatState& s = state();
    s.take_focus.reset();
    s.replace_focus = false;
    s.focus_window = -1;
    s.page = 0;
    s.page_window = -1;
}

void chat_host_gone(const UiHost& host, const ui::UiIni& ini) {
    if (state().host == &host) {
        manager().search = {};
        state().detach_history();
        state().host = nullptr;
        state().colors_loaded = false;
        forget_chat_requests(); // a key's request no window took goes with the chat it was for
    }
    if (manager().ini == &ini) manager().ini = nullptr; // the layout it pointed into goes with the API
}

void capture_chat_layout(const ui::UiIni& active, ui::UiIni& snapshot) {
    if (manager().ini == &active) save_manager(snapshot);
}

namespace {

// The chat windows' layout read from `ini` ([ChatManager]); the chat history restored from `history` when given (a
// character's layout, not a box's: the display keeps the lines it has).
void load_manager(ui::UiIni& ini, UiHost& host, bool profile_change, const std::filesystem::path* history) {
    ChatManager& m = manager();
    std::unordered_map<std::uint32_t, std::uint64_t> old_windows;
    if (profile_change && host.chat)
        for (const auto& window : m.wnd)
            if (window.used) old_windows.emplace(window.serial, window.cleared);
    m.reset();
    m.ini = &ini;
    auto num = [&](const std::string& key, int def) {
        auto v = ini.get("ChatManager", key);
        return v && !v->empty() ? std::atoi(v->c_str()) : def;
    };
    auto text = [&](const std::string& key, const std::string& def) { return ini.get("ChatManager", key).value_or(def); };
    // CChatWindowManager::CChatWindowManager @0x654c80.
    m.default_channel = host.game ? host.game->client_defaults().get_int("Defaults", "DefaultChannel", 8) : 8;
    m.tell_windows = num("TellWindows", 0) != 0;
    m.full_context_menus = ini.get_own("ChatManager", "FullContextMenus") == "1";
    m.show_search_button = ini.get_own("ChatManager", "ShowSearchButton") != "0";
    // CChatWindowManager_LoadLanguageSettings: the language if the character knows it, else 0.
    auto language = [&](int id) {
        if (id < 0 || id > 31) return 0;
        if (host.conn && host.conn->profile()) {
            const auto& langs = host.conn->profile()->languages;
            if (static_cast<std::size_t>(id) >= langs.size() || langs[static_cast<std::size_t>(id)] == 0) return 0;
        }
        return id;
    };
    ChatWnd& main = m.wnd[0];
    main.name = text("ChatWindow0_Name", eqstr(game::kStrMainChat));
    if (main.name.empty()) main.name = "Main Chat";
    main.language = language(num("ChatWindow0_LanguageId", 0));
    main.channel = num("ChatWindow0_DefaultChannel", m.default_channel);
    main.tell_target = text("ChatWindow0_TellTarget", "").substr(0, 0x3f);
    main.chat_index = num("ChatWindow0_ChatChannel", 0);
    main.scrollbar = num("ChatWindow0_Scrollbar", 1) != 0;
    // CChatWindowManager::CChatWindowManager @0x654c80 reads ChatWindow0_FontStyle (default 3) with no range check
    // and hands it to CChatWindow::SetChatFont @0x656370, which throws for an index outside the chat font list. The
    // safest reading: the font list (0..10, as Cmd_chatfontsize @0x4e9a10 allows), else the default 3.
    const int main_font = num("ChatWindow0_FontStyle", 3);
    main.font = main_font < 0 || main_font > 10 ? 3 : main_font;
    // Hailstone (a deliberate change from RoF2): a character whose file keeps no chat windows of its own yet (no
    // NumWindows) takes defaults.ini's, as tabs of the main window; the game's defaults.ini makes "Other Chat"
    // (ChatWindow1) a window of its own. Once the file has its own (save_manager writes them at every change), only
    // they are read: read through defaults.ini, a window the player closed, whose keys save_manager erases, came back
    // at the next start.
    const bool own_windows = ini.get_own("ChatManager", "NumWindows").has_value();
    auto has = [&](const std::string& key) {
        return own_windows ? ini.get_own("ChatManager", key).has_value() : ini.get("ChatManager", key).has_value();
    };
    int count = std::clamp(num("NumWindows", own_windows ? 0 : 1), 0, kMaxChatWindows - 1);
    for (int w = 1; w <= count; ++w) {
        std::string k = std::format("ChatWindow{}_", w);
        m.num_windows = w + 1;
        // a window is there when it has a language key (the slot of a closed one has none)
        if (!has(k + "LanguageId") && !has(k + "Language")) continue;
        ChatWnd& c = m.wnd[static_cast<std::size_t>(w)];
        c.used = true;
        c.serial = m.next_serial++;
        c.language = language(num(k + "LanguageId", 0));
        c.channel = num(k + "DefaultChannel", m.default_channel);
        c.chat_index = num(k + "ChatChannel", 0);
        c.tell_target = text(k + "TellTarget", "").substr(0, 0x3f);
        c.name = text(k + "Name", std::format("ChatWindow{}", w));
        c.scrollbar = num(k + "Scrollbar", 1) != 0;
        // The constructor @0x654c80 (as RoF2): another window's font below 0 or above 7 is the default 3, though
        // /chatfontsize (Cmd_chatfontsize @0x4e9a10) and the Font Size menu set 0..10, so 8..10 on a window other
        // than the main one is 3 again at the next start (our login path too). Hailstone extension past RoF2's
        // 0..7: a layout profile switch in game keeps 8..10, which the player could already set there.
        const int font = num(k + "FontStyle", 3);
        const int max_font = profile_change ? 10 : 7;
        c.font = font < 0 || font > max_font ? 3 : font;
    }
    m.groups = {};
    std::array<int, kMaxChatWindows> legacy_dock{};
    legacy_dock[0] = -1;
    for (int w = 1; w < m.num_windows; ++w)
        legacy_dock[static_cast<std::size_t>(w)] = own_windows ? num(std::format("ChatWindow{}_Dock", w), -1) : 0;
    std::array<int, kMaxChatWindows> tab_order{};
    for (int w = 0; w < m.num_windows; ++w) {
        if (!used(w)) continue;
        const std::string key = std::format("ChatWindow{}_", w);
        const int dock = legacy_dock[static_cast<std::size_t>(w)];
        const bool docked = dock != w && used(dock) && legacy_dock[static_cast<std::size_t>(dock)] < 0;
        const int saved_group = num(key + "Group", 0);
        const int group_slot = valid_slot(saved_group) ? saved_group : (docked ? dock + 1 : w + 1);
        tab_order[static_cast<std::size_t>(w)] = num(key + "TabOrder", w);
        auto& c = wnd(w);
        c.flash = num(key + "Highlight", 1) != 0;
        if (auto stamps = ini.get("ChatManager", key + "Timestamps"); stamps && !stamps->empty())
            c.timestamps = std::string(timestamp_value(timestamp_format(*stamps)));
        auto& style = c.formatting;
        style.show_level = num(key + "ShowLevel", 0) == 1;
        style.class_color = num(key + "ClassColor", 0) == 1;
        style.mentions = num(key + "HighlightMentions", 0) == 1;
        const int class_label = num(key + "ClassLabel", 0);
        if (class_label >= 0 && class_label <= static_cast<int>(chat_tabs::ClassLabel::FullName))
            style.class_label = static_cast<chat_tabs::ClassLabel>(class_label);
        const int tags = num(key + "ChannelTags", 0);
        if (tags >= 0 && tags <= static_cast<int>(chat_tabs::ChannelTags::Short))
            style.tags = static_cast<chat_tabs::ChannelTags>(tags);
        if (const auto stamp_rgb = ini.get("ChatManager", key + "StampColor")) {
            std::uint32_t value = 0;
            const char* end = stamp_rgb->data() + stamp_rgb->size();
            const auto [ptr, ec] = std::from_chars(stamp_rgb->data(), end, value);
            if (ec == std::errc{} && ptr == end && value <= 0xffffff) c.formatting.stamp_color = value;
        }
        if (auto face = ini.get("ChatManager", key + "FontFace")) c.face = font_face_name(*face);
        if (auto rgb = ini.get("ChatManager", key + "HighlightColor")) {
            std::uint32_t value = 0;
            const char* end = rgb->data() + rgb->size();
            const auto [ptr, ec] = std::from_chars(rgb->data(), end, value);
            if (ec == std::errc{} && ptr == end && (value <= 0xffffff || (value >> 24) == 0xff))
                c.flash_color = value & 0xffffff;
        }
        insert_tab(group_slot, w + 1);
    }
    for (int group_slot = 1; group_slot <= kMaxChatWindows; ++group_slot) {
        if (!group_used(group_slot)) continue;
        auto& g = group_at(group_slot);
        std::stable_sort(g.tabs.begin(), g.tabs.end(), [&](int a, int b) {
            return tab_order[static_cast<std::size_t>(a - 1)] < tab_order[static_cast<std::size_t>(b - 1)];
        });
        const std::string key = std::format("ChatGroup{}_", group_slot);
        g.name = text(key + "Name", g.name);
        const int legacy_up = num(std::format("ChatWindow{}_Up", group_slot - 1), -1);
        const int selected = num(key + "Selected", used(legacy_up) ? legacy_up + 1 : 0);
        select_tab(group_slot, chat_tabs::group_of(selected) == group_slot ? selected : g.tabs.front());
        g.select = true;
    }
    m.active = up_of(host_of(0));
    int locked = num("LockedActiveWindow", 0); // (the original's default: -1; set_locked)
    m.locked = locked >= 0 && locked < m.num_windows && used(locked) ? locked : (locked < 0 ? -1 : 0);
    for (int ch = 0; ch < game::kChatChannelCount; ++ch) {
        int w = num(std::format("ChannelMap{}", ch), -1);
        if (w >= 0 && w < m.num_windows && used(w)) m.channel_map[static_cast<std::size_t>(ch)] = w;
    }
    for (int i = 0; i < game::kChatHitModeCount; ++i) {
        int mode = num(std::format("HitMode{}", i), 0);
        if (mode >= 0 && mode < 3) m.hit_modes[static_cast<std::size_t>(i)] = mode;
    }
    for (std::size_t i = 0; i < m.spell_hit_modes.size(); ++i) {
        int mode = num(std::format("SpellHitMode{}", i), 0);
        if (mode >= 0 && mode < 3) m.spell_hit_modes[i] = mode;
    }
    if (history) restore_chat_history(host, *history);
    if (host.chat) {
        if (profile_change) {
            // The new tabs have new serials. Move visible scrollback to their current routes and leave lines
            // previously cleared or hidden in closed tabs assigned to their old serials.
            for (auto& line : host.chat->lines) {
                const auto previous = old_windows.find(line.window);
                if (previous == old_windows.end() || line.seq <= previous->second) continue;
                const int window = line.restored && line.text == kHistoryMark ? 0 : routed_window(line);
                line.window = wnd(window).serial;
            }
            host.chat->lines.reindex();
        }
        sync_lines(*host.chat, !profile_change);
    }
    push_hit_modes();
    ++m.serial;
    sync_font_faces(true); // (a new character: the client loads its tabs' faces)
}

// A chat link that asks the server (an item's, an achievement's) acted on: the window's, or a box's sent to it.
void link_clicked(UiHost& h, int kind, std::string_view data) {
    if (kind == kAchievementLink) {
        if (const auto metadata = achievement_link_metadata(data); metadata && h.conn)
            h.conn->inspect_achievement_link(*metadata, ImGui::GetIO().KeyShift); // the request's u8 (0x656640)
        return;
    }
    if (kind != 27) return;
    if (auto link = game::parse_item_link(game::stml_link_tag(std::string(data))); link && h.click_link)
        h.click_link(*link);
}

} // namespace

void chat_layout_loaded(ui::UiIni& ini, UiHost& host, const std::filesystem::path& user_dir, bool profile_change) {
    state().host = &host; // the host the layout is for (the Lua functions may not be registered yet)
    // The user colours are the character's: read again from its chat.ini.
    state().chat_ini = CharacterFiles{user_dir}.chat_ini();
    state().colors_loaded = false;
    const std::filesystem::path history = CharacterFiles{user_dir}.chat_history();
    load_manager(ini, host, profile_change, &history);
}

std::uint64_t UiApi::chat_layout_revision() const { return manager().settings_revision; }

std::vector<std::pair<std::string, std::string>> UiApi::chat_layout() const {
    ui::UiIni ini;
    save_manager(ini);
    std::vector<std::pair<std::string, std::string>> out;
    for (const std::string& key : ini.file().keys("ChatManager"))
        out.emplace_back(key, ini.file().get("ChatManager", key).value_or(""));
    return out;
}

void take_chat_layout(UiHost& host, const std::vector<std::pair<std::string, std::string>>& entries) {
    // Kept in an ini of its own, never saved: the box saves the character's (what the display changes here meanwhile
    // goes nowhere, and the box's next layout replaces it).
    static ui::UiIni fed;
    fed = ui::UiIni();
    for (const auto& [key, value] : entries) fed.put("ChatManager", key, value);
    state().host = &host;
    load_manager(fed, host, true, nullptr);
    // The lines held already (the box's backlog, sent as it attached, before its layout came) were routed by the
    // display's own windows: routed again by the box's, so each is in the tab the box's layout gives it (a tab that
    // takes only the plugins' and scripts' output among them).
    if (host.chat && !host.chat->lines.empty()) {
        std::vector<ui::ChatLine> held(host.chat->lines.begin(), host.chat->lines.end());
        host.chat->lines.clear();
        for (auto& line : held) {
            // A line of the saved history goes where its colour goes, as when it was read (restore_chat_history: a tell
            // makes no tell window), and the mark after them stays in the main window.
            line.window = !line.restored ? 0 : wnd(line.text == kHistoryMark ? 0 : routed_window(line)).serial;
            host.chat->lines.append(std::move(line), host.chat->max_lines);
        }
        sync_lines(*host.chat);
    }
    core::ui_revision::bump(core::ui_revision::Source::Chat);
}

void open_chat_menu(UiHost& host, int tab, bool modern, float x, float y) {
    host.open_menu(x, y, chat_context_rows(tab, modern ? ChatMenuStyle::Shortcuts : ChatMenuStyle::Full));
}

void chat_link(UiHost& host, int kind, const std::string& data) { link_clicked(host, kind, data); }

void request_chat_link_all(std::vector<std::string> tags) {
    if (tags.empty()) return;
    state().link_all = std::move(tags);
    core::ui_revision::bump(core::ui_revision::Source::Chat); // (a request hs.ChatTakeFocus takes)
}

void request_chat_focus(const std::string& text) {
    ChatState& s = state();
    s.take_focus = s.take_focus.value_or(std::string()) + text;
    core::ui_revision::bump(core::ui_revision::Source::Chat); // (a request hs.ChatTakeFocus takes)
    s.focus_window = -1;
}

void put_chat_input(const std::string& text) {
    ChatState& s = state();
    s.take_focus = text;
    core::ui_revision::bump(core::ui_revision::Source::Chat); // (a request hs.ChatTakeFocus takes)
    s.replace_focus = true;
    s.focus_window = -1;
}

namespace {

// The player at the reply keys' index (CYCLEREPLY steps it, each new tell puts it back on the newest), or null.
const std::string* reply_name(const net::GameConnection& c, int index) {
    const auto& tells = c.social().last_tells;
    if (index < 0 || static_cast<std::size_t>(index) >= tells.size() || tells[static_cast<std::size_t>(index)].empty())
        return nullptr;
    return &tells[static_cast<std::size_t>(index)];
}

} // namespace

void reply_to_last_tell() {
    // __ExecuteCmd case 0x23 (REPLY): with no last tell eqstr 12364; else the active window's input holds
    // "/tell <the player at the reply index> " and has the keys. __LastTell holds the players who told us and whom
    // we told (msg_new_text's LastTell_Add on channels 7 and 14), the newest first.
    UiHost* h = chat_host();
    if (!h || !h->conn) return;
    const std::string* name = reply_name(*h->conn, h->conn->last_tell_index());
    if (!name) return h->conn->system_message(game::kStrNoTellsToReply);
    put_chat_input(game::tell_menu_text(*name, slash_word(13974, "/tell").substr(1)));
}

void reply_target_key() {
    // __ExecuteCmd case 69 (RTARGET) @0x4d7c18: with no player at the reply index eqstr 12365; else the active
    // window's input holds "/rtarget <player>" and has the keys (Enter runs it).
    UiHost* h = chat_host();
    if (!h || !h->conn) return;
    const std::string* name = reply_name(*h->conn, h->conn->last_tell_index());
    if (!name) return h->conn->system_message(game::kStrNoTellsToTarget);
    put_chat_input(game::reply_target_text(*name, slash_word(14202, "/rtarget")));
}

void tell_key() {
    // __ExecuteCmd case 15 (TELL) @0x4d76d8: the active window's input holds "/tell " (eqstr 13974) and has the keys.
    // A GM with a petitioner in CPetitionQWnd gets "/tell <petitioner> "; this client has no petition queue.
    put_chat_input(slash_word(13974, "/tell") + " ");
}

void chat_history_key(bool older) {
    // __ExecuteCmd cases 53 / 54 (HISTORY_UP / HISTORY_DOWN), while the keys go to the game: the active window's
    // HistoryBack (0x655930) / HistoryForward fills its input, which then has the keys. The steps are the chat
    // input's Up / Down (hs.ChatHistory); without a line sent before the input only takes the keys.
    auto line = step_history(older);
    ChatState& s = state();
    s.take_focus = line.value_or(std::string());
    core::ui_revision::bump(core::ui_revision::Source::Chat); // (a request hs.ChatTakeFocus takes)
    s.replace_focus = line.has_value();
    s.focus_window = -1;
}

void chat_page_key(int dir) {
    // Page Up / Page Down scroll the active output by its height less 8 pixels through hs.ChatPage.
    ChatState& s = state();
    s.page = dir < 0 ? -1 : 1;
    s.page_window = active_window();
    core::ui_revision::bump(core::ui_revision::Source::Chat); // (the chat windows take it: hs.ChatPage)
}

bool set_active_chat_default(int channel, const std::string& name, int index) {
    // Cmd_channel @0x4f2ae0: CChatWindowManager::GetActiveChatWindow's channel.
    int w = active_window();
    if (!used(w)) return false;
    set_destination(wnd(w), channel, index, name.substr(0, 0x3f));
    changed();
    return true;
}

std::string chat_visible_text() {
    // CChatWindowManager::GetAllVisibleText @0x650c60: each chat window's CStmlWnd::GetVisibleText (at most 20 lines
    // from the first one in view) and "\n===================================\n". The scripts' scroll position is not
    // known here: the last 20 lines of each window.
    ChatState& s = state();
    std::string out;
    if (!s.host || !s.host->chat) return out;
    sync_lines(*s.host->chat);
    const ui::ChatView& v = *s.host->chat;
    for (int w = 0; w < kMaxChatWindows; ++w) {
        if (!used(w)) continue;
        std::vector<std::string> lines;
        const auto& rows = v.lines.tab(wnd(w).serial);
        for (auto it = after_seq(rows, wnd(w).cleared); it != rows.end(); ++it) {
            const auto& line = *it->line;
            if (line.group_messages.empty()) {
                lines.push_back(game::strip_mq_colors(game::strip_links(line.text)));
            } else {
                lines.push_back(line.group_label());
                if (line.group_expanded)
                    for (const auto& message : line.group_messages)
                        lines.push_back(game::strip_mq_colors(game::strip_links(message)));
            }
        }
        std::size_t from = lines.size() > 20 ? lines.size() - 20 : 0;
        for (std::size_t i = from; i < lines.size(); ++i) out += lines[i] + "\n";
        out += "\n===================================\n";
    }
    return out;
}

ui::UiIni* chat_ui_ini() { return manager().ini; }

bool set_active_chat_font(int font) {
    // CChatWindow::SetChatFont @0x656370 on the active window: the font index as given (0..10, the window manager's
    // fonts; the scripts draw it with ui.PushChatFont).
    int w = active_window();
    if (!used(w)) return false;
    wnd(w).font = font;
    changed();
    return true;
}

void clear_chat_windows(bool all) {
    // CChatWindow::Clear on the active window (/clearchat), CChatWindowManager::ClearAllWindows (/clearallchat).
    ChatState& s = state();
    if (!s.host || !s.host->chat) return;
    int active = active_window();
    for (int w = 0; w < kMaxChatWindows; ++w) {
        if (!used(w) || (!all && w != active)) continue;
        wnd(w).cleared = s.host->chat->revision;
        wnd(w).unread = false;
        wnd(w).unread_at.reset();
    }
    ++manager().serial;
}

void clear_chat_buffer() {
    ChatState& s = state();
    if (!s.host || !s.host->chat) return;
    s.host->chat->lines.clear();
    for (auto& c : manager().wnd) {
        c.unread = false;
        c.unread_at.reset();
    }
    ++s.host->chat->revision;
}

void register_chat_api(lua_State* L, UiHost& h) {
    state().host = &h;
    static const luaL_Reg fns[] = {{"ChatWindows", ChatWindows}, {"ChatText", ChatText}, {"ChatSubmit", ChatSubmit},
                                   {"ChatSubmitDraft", ChatSubmitDraft},
                                   {"ChatSearch", ChatSearch}, {"ChatLocate", ChatLocate}, {"ChatJump", ChatJump},
                                   {"ChatTakeFocus", ChatTakeFocus}, {"ChatHistory", ChatHistory},
                                   {"ChatCycleReply", ChatCycleReply}, {"ChatReplyNames", ChatReplyNames},
                                   {"ChatPage", ChatPage}, {"ChatLinkColors", ChatLinkColors},
                                   {"ChatInfo", ChatInfo}, {"ChatLink", ChatLink}, {"ChatActivate", ChatActivate},
                                   {"ChatSetAlwaysHere", ChatSetAlwaysHere},
                                   {"ChatNewWindow", ChatNewWindow}, {"ChatCloseWindow", ChatCloseWindow},
                                   {"ChatSetTitle", ChatSetTitle}, {"ChatFilters", ChatFilters},
                                   {"ChatFilterGroups", ChatFilterGroups},
                                   {"ChatSetFilter", ChatSetFilter}, {"ChatSetFont", ChatSetFont},
                                   {"ChatTimestamps", ChatTimestamps}, {"ChatSetTimestamps", ChatSetTimestamps},
                                   {"ChatFontFace", ChatFontFace}, {"ChatSetFontFace", ChatSetFontFace},
                                   {"ChatTextFilters", ChatTextFilters}, {"ChatSetTextFiltersOn", ChatSetTextFiltersOn},
                                   {"ChatAddTextFilter", ChatAddTextFilter}, {"ChatRemoveTextFilter", ChatRemoveTextFilter},
                                   {"ChatDefaultChannels", ChatDefaultChannels}, {"ChatSetDefault", ChatSetDefault},
                                   {"ChatClear", ChatClear}, {"ChatNewTab", ChatNewTab},
                                   {"ChatCloseTab", ChatCloseTab}, {"ChatSelectTab", ChatSelectTab},
                                   {"ChatSplitTab", ChatSplitTab}, {"ChatJoinTab", ChatJoinTab},
                                   {"ChatReorderTab", ChatReorderTab}, {"ChatCombineTabs", ChatCombineTabs},
                                   {"ChatSetWindowTitle", ChatSetWindowTitle}, {"ChatSetTabFlash", ChatSetTabFlash},
                                   {"ChatSetTabFlashColor", ChatSetTabFlashColor}, {"ChatSetTabScrollbar", ChatSetTabScrollbar},
                                   {"ChatTellWindows", ChatTellWindows}, {"ChatSetTellWindows", ChatSetTellWindows},
                                   {"ChatHitModes", ChatHitModes}, {"ChatSetHitMode", ChatSetHitMode},
                                   {"ChatManagerState", ChatManagerState}, {"ChatManagerFilters", ChatManagerFilters},
                                   {"ChatManagerAction", ChatManagerAction}, {"ChatManagerPreview", ChatManagerPreview},
                                   {"ChatMenu", ChatMenu},
                                   {nullptr, nullptr}};
    lua_pushlightuserdata(L, &h);
    luaL_setfuncs(L, fns, 1);
}

} // namespace hailstone::app
