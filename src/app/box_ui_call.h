#pragma once

// The display's windows acting on a shown box's character (docs/research/headless-boxes.md "Which windows are the
// box's"): while a box is shown, a UI call of the display's own windows that acts on the character (a click on the
// target's or a group member's frame, a buff's, a spell gem's, a menu's) is not run against the display's copy, whose
// packets go nowhere, but sent to the box as the call and its arguments (net::box::CommandKind::UiCall), which runs it
// on its own windows. Which calls: box_forwarded_call.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "game/appearance.h"
#include "game/player_customization.h"

namespace hailstone::app {

// One argument of a forwarded call, as Lua passed it (only these kinds are forwarded).
struct UiCallArg {
    enum class Kind : std::uint8_t { Nil = 0, Bool = 1, Number = 2, String = 3 };
    Kind kind = Kind::Nil;
    double number = 0.0; // Number, and Bool (0 or 1)
    std::string text;    // String
    bool operator==(const UiCallArg&) const = default;
};

struct UiCall {
    std::string name;
    std::vector<UiCallArg> args;
    bool operator==(const UiCall&) const = default;
};

// The stock windows of the display's own windows whose clicks act on the character (the target, group, player, pet,
// raid and extended target frames, the buff and song windows, the potion belt, auras, the spell gems, tracking).
inline constexpr std::array<std::string_view, 14> kCharacterScreens = {
    "TargetWindow", "TargetOfTargetWindow", "GroupWindow",  "PlayerWindow",   "PetInfoWindow",
    "RaidWindow",   "ExtendedTargetWnd",    "BuffWindow",   "ShortDurationBuffWindow",
    "PotionBeltWnd", "AuraWindow",          "CastSpellWnd", "TrackingWnd",    "SpellDisplayWindow",
};

// Whether the display's call `name` (its hs binding name) with these arguments acts on the character, so goes to a
// shown box: a click, list click or combo choice in one of kCharacterScreens; a spell gem's click; a spell set or a
// book spell memorized; a walk (WalkTo a spawn, WalkToPoint x, y, z: the map's and the find window's, worked out on
// the display); one of the character's UI settings set on the
// display ("SetSetting", key, value: a HUD window moved, ui::lua::LuaUi::character_setting). The box runs only these.
bool box_forwarded_call(std::string_view name, std::span<const UiCallArg> args);

// The display's own windows that try a change on the box's character as the display draws it (its model: Set
// Appearance, Body Tint; app/box_windows.h kDisplayScreens) send their Accept as a call the box runs on its connection:
// "FaceChange" (the ten features: GameConnection::accept_face_change with them) and "DyeArmor" (a colour or nil per
// slot, head to feet: GameConnection::dye_armor).
using DyeColors = std::array<std::optional<std::uint32_t>, game::kSlotFeet + 1>;
UiCall face_change_call(const game::FacialFeatures& f);
std::optional<game::FacialFeatures> face_change_of(const UiCall& call);
UiCall dye_armor_call(const DyeColors& colors);
std::optional<DyeColors> dye_armor_of(const UiCall& call);

// A call as a command's text, and back (nullopt: not one; a forwarded call fits kMaxCommandText).
std::string encode_ui_call(const UiCall& call);
std::optional<UiCall> decode_ui_call(std::string_view text);

} // namespace hailstone::app
