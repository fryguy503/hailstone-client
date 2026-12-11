#pragma once

// Human-readable names for race and class ids, for display only.
// Ids follow the RoF2 client and EQEmu (common/races.h, common/classes.h).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace hailstone::game {

// CEverQuest::GetLangDesc @0x5159f0: the eqstr id of a language's name (EQEmu's language ids;
// 3115 for unknown ones).
std::uint32_t language_eqstr(std::uint32_t lang);
// CEverQuest::GetDeityDesc: the eqstr id of a deity's name (201..216; any other id, agnostic's).
std::uint32_t deity_eqstr(std::uint32_t deity);

// Race name, or "Race <id>" for ids not in the table.
std::string race_name(std::uint32_t race_id);
// True for the 16 races a player can create (1-12, 128, 130, 330, 522).
bool is_playable_race(std::uint32_t race_id);

// Class name ("Shadow Knight"), or "Class <id>" for unknown ids. A player class (1-16) and its guildmaster
// (20-35, "<name> Guildmaster") show the server's name for it where one is set (set_class_name_override), and a
// registered new class (17-19, register_extra_class) its name.
std::string class_name(std::uint32_t class_id);
// Three-letter abbreviation ("SHD"), or the full name for non-player classes; the server's short name where one is
// set.
std::string class_short_name(std::uint32_t class_id);
std::uint32_t chat_class_color(std::uint32_t class_id);
// Joins several classes for multiclass display: "Warrior / Cleric / Wizard".
// Zero ids are skipped. With abbreviate, uses the short names: "WAR/CLR/WIZ".
std::string class_list_name(std::span<const std::uint32_t> class_ids, bool abbreviate = false);
// A class bit mask (bit c-1 = class c, classes 1..16 and new classes 17..19) as the multiclass display shows it:
// "War/Clr/Wiz"; "" for none.
std::string class_mask_name(std::uint32_t mask);

// ---- the server's class names (an extension past RoF2: sdk set_class_name, hailstone.set_class_name) ----
// Display only: class ids, class checks and everything sent to the server keep the stock classes. A plugin or script
// names a player class (1-16) for the server it plays on; the name belongs to it (`owner`, a process-unique token)
// and goes when it is cleared (the owner unloads, loses `extend`, or the session leaves the server). Several owners
// may name one class: the latest call wins, and when its owner clears, the one before shows again.
inline constexpr std::size_t kClassNameMax = 32;      // bytes
inline constexpr std::size_t kClassShortNameMax = 4;  // bytes
// The stock client's names, whatever a server calls the class: for what names a class to the game (a layout's
// CC_Class_<name>_Button, text that goes to the server) rather than to the player.
std::string stock_class_name(std::uint32_t class_id);
std::string stock_class_short_name(std::uint32_t class_id);
// Sets `owner`'s names for player class `class_id`: an empty one shows the stock name. Both empty takes `owner`'s
// names for the class back. Refused (false, nothing changes) for a class outside 1-16, owner 0, a name longer than
// kClassNameMax or a short name longer than kClassShortNameMax bytes, or a control character in either.
bool set_class_name_override(std::uint64_t owner, std::uint32_t class_id, std::string_view name,
                             std::string_view short_name);
// Takes back every name and new class (register_extra_class) `owner` set; with no owner, all of them (the session
// left the server).
void clear_class_name_overrides(std::uint64_t owner);
void clear_class_name_overrides();
// The server's name (with short_name, its short name) for player class `class_id`, or nullopt where the stock one
// shows: for the client's own stock text (a string table's class names) that should follow the server's.
std::optional<std::string> class_name_override(std::uint32_t class_id, bool short_name = false);
// Changes whenever a class's shown name may have changed: a caller that keeps a formatted name redoes it then.
std::uint64_t class_names_revision();

// ---- new player classes (an extension past RoF2: sdk register_class, hailstone.register_class) ----
// RoF2 has 16 player classes; ids 17-19 are free (20-35 are the guildmasters, 40 and up NPC-only classes). A plugin or
// script of a server that has more classes registers one of those ids with its name, short name and a stock class
// (1-16) it is like: the client's rules see that class wherever they test a class (rules_class), so a rule the
// server's extension does not answer through its hooks (spell levels, skills, vitals, ...) follows the stock class's
// and never one made up. What the player reads, and everything sent to the server, keep the new id. Owners and
// lifetime are the class names' (clear_class_name_overrides takes them back too); the latest owner's wins.
inline constexpr std::uint32_t kStockPlayerClasses = 16;
inline constexpr std::uint32_t kExtraClassFirst = 17;
inline constexpr std::uint32_t kExtraClassLast = 19;
// Registers `owner`'s class `class_id` (17-19) like stock class `like` (1-16), named `name` (1 to kClassNameMax
// bytes) and `short_name` (up to kClassShortNameMax; empty shows the name). `like` 0 takes `owner`'s class back.
// Refused (false, nothing changes) for owner 0, another class id or like, a name empty or too long, or a control
// character.
bool register_extra_class(std::uint64_t owner, std::uint32_t class_id, std::string_view name,
                          std::string_view short_name, std::uint32_t like);
// The stock class a registered new class is like, or 0 (not registered, or not 17-19).
std::uint32_t extra_class_like(std::uint32_t class_id);
// The class the client's rules see for `class_id`: a registered new class's stock class, else `class_id` itself.
std::uint32_t rules_class(std::uint32_t class_id);
// A class mask (bit c-1 = class c) with each registered new class's stock class added: a check of a class mask
// (an item's, an AA's) passes for what the new class's own bit or its stock class's passes. Permissive on purpose:
// the server has the last word.
std::uint32_t rules_class_mask(std::uint32_t mask);
// A class a player can be: 1-16, or a registered new class.
bool is_player_class(std::uint32_t class_id);

} // namespace hailstone::game
