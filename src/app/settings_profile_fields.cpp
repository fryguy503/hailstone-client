#include "app/settings_profile_fields.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <set>
#include <utility>

#include "app/camera_fade_options.h"
#include "audio/audio_system.h"
#include "audio/individual_sounds.h"
#include "core/ascii_case.h"
#include "core/config.h"
#include "core/float_chars.h"
#include "core/ini_file.h"
#include "core/windows_names.h"
#include "game/chat_text.h"
#include "game/chat_windows.h"
#include "game/client_options.h"
#include "game/hot_button_press.h"
#include "game/hotbuttons.h"
#include "game/keymap.h"
#include "game/mechanics/combat_ability.h"
#include "game/pet_buttons.h"
#include "game/spells.h"
#include "ui/layout_profile.h"

namespace hailstone::app {

namespace {

using Group = ProfileGroup;
using View = std::string_view;
enum class Store { Config, Options, Chat, Actions, Windows, Pack };
struct Setting {
    Group group = Group::Count;
    Store store = Store::Config;
};

std::string lower(View text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), ascii_lower);
    return result;
}

bool name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool identifier(View s) { return !s.empty() && std::ranges::all_of(s, name_char); }

bool one_of(View s, std::initializer_list<View> choices) {
    return std::ranges::find(choices, s) != choices.end();
}

bool integer(View text, int low, int high, int* result = nullptr) {
    if (text.empty()) return false;
    int n = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (ec != std::errc{} || end != text.data() + text.size() || n < low || n > high) return false;
    if (result) *result = n;
    return true;
}

bool decimal(View text, float low, float high) {
    if (text.empty() || text.find_first_not_of("-0123456789.") != View::npos) return false;
    float n = 0;
    const auto [end, ec] = float_from_chars(text.data(), text.data() + text.size(), n);
    return ec == std::errc{} && end == text.data() + text.size() && std::isfinite(n) && n >= low && n <= high;
}

// Indexed names must be exactly the spelling the reader will look up. "01" and "1" are different ini keys.
bool indexed(View name, View prefix, int low, int high) {
    if (!name.starts_with(prefix)) return false;
    const auto digits = name.substr(prefix.size());
    return (digits.size() == 1 || !digits.starts_with('0')) && !digits.starts_with('-') && integer(digits, low, high);
}

struct Binding {
    int command;
    std::string legacy;
};

const auto& bindings() {
    static const auto keys = [] {
        std::map<std::string, Binding, std::less<>> result;
        for (int command : game::listed_commands())
            for (int bank : {0, 1}) {
                auto legacy = std::string("KEYMAP_") + game::command_name(command) + (bank == 1 ? "_2" : "");
                result.emplace(game::keymapping_key(command, bank), Binding{command, std::move(legacy)});
            }
        return result;
    }();
    return keys;
}

bool binding(View key, View value, bool portable) {
    const auto it = bindings().find(key);
    if (it == bindings().end()) return false;
    // Keyboard categories also contain autorun, clipboard paste, screen capture and similar commands.
    // Support only named, direct movement, targeting, camera and window controls in codes.
    if (portable) {
        using K = game::KeyCommand;
        constexpr K allowed[] = {
            K::FORWARD, K::BACK, K::LEFT, K::RIGHT, K::STRAFE_LEFT, K::STRAFE_RIGHT, K::JUMP, K::DUCK,
            K::PITCHUP, K::PITCHDOWN, K::CENTERVIEW, K::MOUSELOOK_ENGAGE, K::CMD_MOVE_DOWN,
            K::TARGETME, K::PARTY1, K::PARTY2, K::PARTY3, K::PARTY4, K::PARTY5, K::TARGETPC, K::CYCLEPCTARGETS,
            K::TARGETNPC, K::CYCLENPCTARGETS, K::TARGETCORPSE, K::CYCLECORPSETARGETS, K::TOGGLETARGET,
            K::TOGGLETWOTARGETS, K::CYCLE_XTARGET, K::TOGGLECAM, K::FIRST_PERSON_CAMERA, K::OVERHEAD_CAMERA,
            K::CHASE_CAMERA, K::USER1_CAMERA, K::USER2_CAMERA, K::TETHER_CAMERA, K::ZOOMIN, K::ZOOMOUT,
            K::FORWARD_CAM, K::BACK_CAM, K::LEFT_CAM, K::RIGHT_CAM, K::PITCHUP_CAM, K::PITCHDOWN_CAM,
            K::TOGGLE_MAINMENUWIN, K::TOGGLE_OPTIONSWIN, K::INVENTORY, K::TOGGLE_BUFFWIN, K::TOGGLE_SDBUFFWIN,
            K::TOGGLE_PLAYERWIN, K::TOGGLE_PARTYWIN, K::TOGGLE_TARGETWIN, K::TOGGLE_RAIDWIN, K::TOGGLE_MAPWIN,
        };
        if (std::ranges::find(allowed, static_cast<K>(it->second.command)) == std::end(allowed)) return false;
    }
    int code = 0;
    if (!integer(value, 0, 0x700000ff, &code)) return false;
    if (code == 0) return true; // explicitly unbound
    const auto combo = game::KeyCombo::from_int(code);
    return combo.bound() && combo.to_int() == code && !game::is_reserved_key(combo) &&
           game::key_text(game::KeyCombo{combo.code}) != "?";
}

bool graphics(View key, View value) {
    if (one_of(key, {"pc_names", "npc_names", "own_name", "con_name_colour", "show_invis_undead",
                     "target_plate_highlight", "target_plate_through_walls", "plate_overlap_fade", "head_tracking",
                     "npc_looks", "spell_effects", "spell_crowd_limit", "dynamic_lights", "grass", "horizon_hills",
                     "relief", "volumetric_clouds", "breath", "zone_fog", "target_ring_cues", "target_ring_xray",
                     "ao", "ao_half", "distance_blur", "depth_prepass", "shadow_keep", "color_grade"}))
        return one_of(value, {"0", "1", "false", "true", "on", "off", "yes", "no"});
    if (key == "show_names") return integer(value, 0, 6);
    if (key == "clip_plane") return integer(value, 0, 20);
    if (key == "tree_detail") return integer(value, 50, 200);
    if (key == "max_fps") return one_of(value, {"-1", "0"}) || integer(value, 10, 1000);
    if (key == "background_fps") return integer(value, -1, 1000);
    if (key == "vsync") return one_of(value, {"on", "off", "adaptive"});
    if (key == "lighting") return one_of(value, {"classic", "smooth", "modern"});
    if (key == "shadows") return one_of(value, {"0", "512", "1024", "2048", "4096", "8192"});
    if (key == "render_scale") return integer(value, 33, 100);
    if (key == "sharpness" || key == "bloom") return decimal(value, 0, 1);
    return one_of(key, {"shadow_clip_plane", "ambient_light", "dye_boost", "carried_light_stacking",
                        "infravision_strength", "ultravision_strength"}) && integer(value, 0, 100);
}

Group config_group(View key, View value, bool portable) {
    if (Config::is_shared_key(key)) return Group::Count;
    if (key.starts_with("KEYMAPPING_") && binding(key, value, portable)) return Group::Keys;
    if (key.starts_with("display.") && graphics(key.substr(8), value)) return Group::Graphics;
    if (key.starts_with("camera.fade_")) {
        if (key == "camera.fade_minimum" && integer(value, kCameraFadeMinimumLow, kCameraFadeMinimumHigh))
            return Group::Graphics;
        for (const auto& item : kCameraFadeSwitches)
            if (item.key == key && one_of(value, {"0", "1", "false", "true", "on", "off", "yes", "no"}))
                return Group::Graphics;
    }
    if (one_of(key, {"mouse.invert_y", "mouse.wheel_zoom", "mouse.player_menu", "mouse.right_click_consider",
                     "mouse.right_click_corpse_consider"}) && one_of(value, {"1", "0", "true", "false", "yes", "no", "on", "off"}))
        return Group::Game;
    if (key == "mouse.sensitivity" && integer(value, 0, 20)) return Group::Game;
    if (key.starts_with("audio.")) {
        const auto name = key.substr(6);
        if (one_of(name, {"mute", "mute_in_background", "environment", "reverb", "combat_music", "reverse_sound"}) &&
            one_of(value, {"1", "0", "true", "false", "yes", "no", "on", "off"})) return Group::Audio;
        if ((one_of(name, {"master", "music", "effects", "npc_hits", "realism"}) || audio::find_individual_sound(name)) &&
            integer(value, 0, 100)) return name == "beep" ? Group::Alerts : Group::Audio;
    }
    return Group::Count;
}

Group option_group(View section, View key, View value) {
    using O = game::ClientOption;
    // Never import consent, confirmation prompts, identity, logging, or address book and forwarding settings.
    constexpr O allowed[] = {
        O::PetOwnerNames, O::ClickThroughMask, O::LeftClickTargetHelp, O::AllowAutoDuck, O::AllowAutoStand,
        O::ContextMenus, O::UseTellWindows, O::ShowTargetRing, O::ShowBuffTimer, O::ShowBuffCounters,
        O::ShowBuffLimitUse, O::ShowSongTimer, O::ShowSongCounters, O::ShowSongLimitUse, O::LookSpring,
        O::MouseLook, O::MouseTurnZoom, O::MouseRightHanded, O::NewMailNotify, O::NewMailSound,
        O::TrackPets, O::TrackMercs, O::TrackAutoUpdate, O::InvWinLabels, O::ShowExtendedSpellData,
        O::PingEnabled, O::PingMute, O::PingHideBar, O::PingRadius, // Keep the preferred audience per character.
    };
    for (O id : allowed) {
        const auto& option = game::client_option_info(id);
        if (!iequals(key, option.key) || !iequals(section, option.section)) continue;
        if (!integer(value, option.min, option.max) &&
            !((option.ini_bool || option.text == game::ClientOptionInfo::Text::TrueFalse) &&
              one_of(lower(value), {"true", "false"}))) break;
        if (id == O::NewMailNotify || id == O::NewMailSound || id == O::PingEnabled || id == O::PingMute ||
            id == O::PingHideBar || id == O::PingRadius) return Group::Alerts;
        return Group::Game;
    }
    return Group::Count;
}

bool chat(View section, View key, View value) {
    if (section == "textcolors") {
        const auto pos = key.rfind('_');
        return pos != View::npos && indexed(key.substr(0, pos), "user_", 1, game::kChatUserColorCount) &&
               one_of(key.substr(pos + 1), {"red", "green", "blue"}) && integer(value, 0, 255);
    }
    if (section == "options") {
        for (int i = 0; i < game::kChatFilterCount; ++i)
            if (iequals(key, game::ChatFilters::ini_key(i))) return integer(value, 0, game::ChatFilters::options(i) - 1);
    }
    return false;
}

bool timestamp(View value) { return one_of(value, {"0", "1", "off", "12h-seconds", "24h-minutes", "24h-seconds"}); }

bool chat_window(View key, View value) {
    constexpr int count = game::kChatWindowSlots;
    if (one_of(key, {"tellwindows", "fullcontextmenus"})) return one_of(value, {"0", "1"});
    if (key == "numwindows" || indexed(key, "channelmap", 0, game::kChatChannelCount - 1))
        return integer(value, 0, count - 1);
    if (key == "lockedactivewindow") return integer(value, -1, count - 1);
    if (indexed(key, "hitmode", 0, game::kChatHitModeCount - 1) ||
        indexed(key, "spellhitmode", 0, static_cast<int>(game::SpellHitModes{}.size()) - 1)) return integer(value, 0, 2);
    const auto pos = key.find('_');
    if (pos == View::npos) return false;
    const auto prefix = key.substr(0, pos);
    const auto property = key.substr(pos + 1);
    if (indexed(prefix, "chatgroup", 1, count)) return property == "selected" && integer(value, 1, count);
    if (!indexed(prefix, "chatwindow", 0, count - 1)) return false;
    if (property == "group") return integer(value, 1, count);
    if (property == "taborder") return integer(value, 0, count - 1);
    if (property == "fontstyle") return integer(value, 0, 10);
    if (property == "timestamps") return timestamp(value);
    // No tell targets, window names, language or default outgoing channels.
    return one_of(property, {"scrollbar", "highlight", "showlevel", "classcolor", "highlightmentions"}) &&
           one_of(value, {"0", "1"});
}

bool hotbar(View name) { return name == "hotbuttonwnd" || indexed(name, "hotbuttonwnd", 2, game::kHotBars); }

// A typed subset of ui::capture_layout_windows. Never transfer arbitrary window data or the manager itself.
bool window(View section, View key, View value) {
    if (section == "layoutprofileswindow" || section == "settingsprofileswindow" || !identifier(section)) return false;
    if (hotbar(section)) {
        if (key == "hotbarstartpage") return integer(value, 0, game::kHotPages - 1);
        if (one_of(key, {"hotbarshiftpage", "hotbarctrlpage", "hotbaraltpage", "hotbarcombatpage", "hotbarpetpage"}))
            return integer(value, -1, game::kHotPages - 1);
    } else if (!section.ends_with("wnd") && !section.ends_with("window") && section != "mainchat" &&
               !indexed(section, "chat", 1, game::kChatWindowSlots) && !indexed(section, "itemdisplay", 0, 31)) return false;
    if (one_of(key, {"xposwindowed", "yposwindowed", "restorexposwindowed", "restoreyposwindowed"}))
        return integer(value, -16384, 16384);
    if (one_of(key, {"widthwindowed", "heightwindowed", "restorewidthwindowed", "restoreheightwindowed"}))
        return integer(value, 1, 16384);
    if (one_of(key, {"show", "minimizedwindowed", "locked", "fades", "showkeymap", "showspinner"}))
        return one_of(value, {"0", "1"});
    if (one_of(key, {"alpha", "fadetoalpha", "globalalpha", "globalfadetoalpha", "bgtint.red", "bgtint.green",
                     "bgtint.blue"})) return integer(value, 0, 255);
    if (one_of(key, {"delay", "duration", "globalfadedelay", "globalfadeduration"})) return integer(value, 0, 60000);
    if (key == "percentsize") return integer(value, 1, 250);
    if (key == "bgtype") return integer(value, 0, 3);
    return key == "iniversion" && integer(value, 1, 3);
}

bool hud_window(View key, View value) {
    if (!key.starts_with("hud.") || ui::layout_profile_manager_setting(key) || key.ends_with(".SettingsProfilesWindow"))
        return false;
    key.remove_prefix(4);
    const auto dot = key.find('.');
    if (dot == View::npos || !identifier(key.substr(dot + 1))) return false;
    const auto property = key.substr(0, dot);
    if (property == "scale") return decimal(value, 0.5f, 2.5f);
    if (property == "alpha") return decimal(value, 0.15f, 1);
    if (property == "perRow") return integer(value, 1, 128);
    if (one_of(property, {"lock", "fades", "rolled", "lockLayout"})) return one_of(value, {"0", "1"});
    if (property != "pos" && property != "size") return false;
    const auto comma = value.find(',');
    const float low = property == "pos" ? -16384.0f : 1.0f;
    return comma != View::npos && decimal(value.substr(0, comma), low, 16384) &&
           decimal(value.substr(comma + 1), low, 16384);
}

Group pack_group(View key, View value, bool portable) {
    if (key == "chat.timestamps" && timestamp(value)) return Group::Chat;
    if (indexed(key, "chat.tabFont.", 1, game::kChatWindowSlots) && integer(value, 10, 30)) return Group::Chat;
    if (key.starts_with("hotbar.vertical.") && hotbar(lower(key.substr(16))) && one_of(value, {"0", "1"}))
        return Group::Layout;
    if (key == "tasks.listw" && integer(value, 1, 16384)) return Group::Layout;
    if (key == "hud.scale" && decimal(value, 0.5f, 2.5f)) return Group::Layout;
    if (key == "hud.snap.size" && integer(value, 4, 64)) return Group::Layout;
    if (key == "hud.reopen" && one_of(value, {"rolled", "unrolled"})) return Group::Layout;
    if (one_of(key, {"hud.locked", "hud.dock", "hud.snap", "hud.minimap"}) && one_of(value, {"0", "1"}))
        return Group::Layout;
    if (hud_window(key, value)) return Group::Layout;
    // LuaUi::plugin_key_rest: add-on window placement only, never add-on code, enabled state or private data.
    if (!portable && (key.starts_with("plugin.plugin:") || key.starts_with("plugin.script:"))) {
        key.remove_prefix(14);
        const auto pos = key.find('.');
        if (pos != View::npos && identifier(key.substr(0, pos)) && hud_window(key.substr(pos + 1), value))
            return Group::Addons;
    }
    return Group::Count;
}

bool slot(View key, int pages, int buttons) {
    const auto pos = key.find("button");
    return pos != View::npos && indexed(key.substr(0, pos), "page", 1, pages) &&
           indexed(key.substr(pos), "button", 1, buttons);
}

bool hot_button(View section, View key, const std::string& value) {
    if (section == "abilities") return indexed(key, "ability", 1, 6) && integer(value, -1, 255);
    if (section == "combatskills") return indexed(key, "combatskill", 1, 4) && integer(value, -1, 255);
    if (section == "combatabilities")
        return indexed(key, "combatability", 1, game::kCombatAbilityButtons) && integer(value, -1, 1000000);
    if ((section != "hotbuttons" && !indexed(section, "hotbuttons", 2, game::kHotBars)) ||
        !slot(key, game::kHotPages, game::kHotButtons) || value.empty() || value.front() < 'B' || value.front() > 'N')
        return false;
    const auto button = game::parse_hot_button(value);
    using Type = game::HotButtonType;
    if (button.slot < (button.type == Type::ItemLink ? -1 : 0) || button.slot > 1000000 ||
        button.icon_type < -1 || button.icon_type > 13 ||
        button.icon_slot < -1 || button.icon_slot > 1000000 || button.item_id < 0 ||
        game::format_hot_button(button) != value) return false;
    switch (button.type) {
    case Type::WeaponSlot: return button.slot <= 1;
    case Type::CombatSkill: return button.slot < 4;
    case Type::Ability: return button.slot < 6;
    case Type::SpellGem: return button.slot < game::kSpellGems;
    case Type::PetCommand: return button.slot < game::kPetWindowButtons;
    case Type::MenuButton: return button.slot <= 12 && button.slot != 6 && button.slot != 11;
    case Type::CombatAbility:
        return button.slot >= game::kCombatAbilityValueBase &&
               button.slot - game::kCombatAbilityValueBase < game::mechanics::combat_ability::kCombatAbilities;
    // Slots from kSocialCount upwards are alternate ability groups on the same kind of button.
    default: return true;
    }
}

// One selectable row per social. Moving a name without its lines could leave another character's commands
// under that name. Empty lines belong to the slot, and trailing spaces in the commands matter.
constexpr View kSocialParts[] = {"Name", "Color", "Line1", "Line2", "Line3", "Line4", "Line5"};
using SocialParts = std::array<std::string, std::size(kSocialParts)>;

std::string read_social(const IniFile& ini, const std::string& base) {
    std::string result;
    for (auto part : kSocialParts) {
        const auto key = base + std::string(part);
        auto text = part.starts_with("Line") ? ini.get("Socials", key).value_or("") :
                    ini.get_string("Socials", key, part == "Color" ? "0" : "");
        if (part != "Name") result += '|';
        for (char c : text) {
            if (c == '|') result += "%7C";
            else if (c == '%') result += "%25";
            else result += c;
        }
    }
    return result;
}

bool social_parts(View text, SocialParts& parts) {
    std::size_t i = 0;
    while (!text.empty()) {
        if (text.front() == '|') {
            if (++i == parts.size()) return false;
        } else if (text.front() == '%') {
            if (text.starts_with("%7C")) parts[i] += '|';
            else if (text.starts_with("%25")) parts[i] += '%';
            else return false;
            text.remove_prefix(2);
        } else parts[i] += text.front();
        if (parts[i].size() > 255) return false;
        text.remove_prefix(1);
    }
    return i + 1 == parts.size() && !parts[0].empty() && parts[0].size() <= 15 && parts[0].front() != '*' &&
           !parts[0].ends_with(' ') && integer(parts[1], 0, 19);
}

// Capture, decoding and application all use the same allowlist. File and group follow from the field, never
// the other way round. A different group tag cannot turn a local-only setting into a shareable one.
Setting identify(View section, View key, const std::string& value, bool portable) {
    if (section.size() > 96 || key.empty() || key.size() > 128 || value.empty() || value.size() > 4096 ||
        std::ranges::any_of(value, [](unsigned char c) { return c < 32 || c == 127; })) return {};
    if (section.empty()) return {config_group(key, value, portable), Store::Config};
    if (section == "hud") return {pack_group(key, value, portable), Store::Pack};
    const auto s = lower(section), k = lower(key);
    if (s == "chatmanager") return {chat_window(k, value) ? Group::Chat : Group::Count, Store::Windows};
    if (window(s, k, value)) return {Group::Layout, Store::Windows};
    if (chat(s, k, value)) return {Group::Chat, Store::Chat};
    if (!portable) {
        if (hot_button(s, k, value)) return {Group::Hotbars, Store::Actions};
        SocialParts parts;
        if (s == "socials" && slot(k, game::kSocialPages, game::kSocialButtons) && social_parts(value, parts))
            return {Group::Socials, Store::Actions};
    }
    return {option_group(s, k, value), Store::Options};
}

using PackSettings = std::map<std::string, std::string>;

// LuaUi reads key=value literally. In particular, [brackets] and spaces can be part of an unrelated key.
PackSettings pack_settings(View text) {
    PackSettings settings;
    while (!text.empty()) {
        auto line = text.substr(0, text.find('\n'));
        text.remove_prefix(std::min(text.size(), line.size() + 1));
        if (line.ends_with('\r')) line.remove_suffix(1);
        const auto pos = line.find('=');
        if (pos != View::npos) settings[std::string(line.substr(0, pos))] = line.substr(pos + 1);
    }
    return settings;
}

std::string filename(Store store, View pack) {
    switch (store) {
    case Store::Config: return "hailstone.ini";
    case Store::Options: return "options.ini";
    case Store::Chat: return "chat.ini";
    case Store::Actions: return "hotbuttons.ini";
    case Store::Windows: return "UI.ini";
    case Store::Pack:
        if (pack.empty() || pack.size() > 128 || is_windows_aliased_part(pack) ||
            !std::ranges::all_of(pack, [](char c) { return name_char(c) || c == '.'; })) return {};
        return "ui-" + std::string(pack) + ".txt";
    }
    return {};
}

using Edits = std::vector<const ProfileField*>;

std::string merge(View text, Store store, const Edits& edits) {
    if (store == Store::Config) {
        Config config;
        config.parse(text);
        for (const auto* field : edits) {
            if (field->group == Group::Keys) {
                // As KeyMap::save_binding does through the attached layer: without the note, attach_character copies
                // hailstone.ini's legacy line back in, and that line wins over the binding.
                const auto& legacy = bindings().at(field->key).legacy;
                config.erase(legacy);
                config.note_cleared(legacy, true);
            }
            config.note_cleared(field->key, false);
            config.set(field->key, field->value);
        }
        return config.to_string();
    }
    if (store == Store::Pack) {
        auto settings = pack_settings(text);
        for (const auto* field : edits) settings[field->key] = field->value;
        std::string out;
        for (const auto& [key, value] : settings) out += key + '=' + value + '\n';
        return out;
    }
    IniFile ini;
    ini.parse(text, IniFile::ValueWhitespace::Preserve);
    for (const auto* field : edits) {
        if (field->group == Group::Socials) {
            SocialParts parts;
            social_parts(field->value, parts); // checked by identify
            for (std::size_t i = 0; i < parts.size(); ++i) {
                const auto key = field->key + std::string(kSocialParts[i]);
                if (parts[i].empty()) ini.erase(field->section, key);
                else ini.set(field->section, key, parts[i]);
            }
        } else ini.set(field->section, field->key, field->value);
    }
    return ini.to_string();
}

} // namespace

void add_profile_defaults(ProfileFiles& files) {
    // Only fill settings with a known, fixed fallback. Other options can inherit from shared defaults,
    // the graphics tier or a selected pack, so absence on disk alone cannot tell us their value.
    Config defaults;
    audio::store_audio_settings({}, defaults);
    const render::CameraFadeSettings fade;
    for (const auto& item : kCameraFadeSwitches) defaults.set_bool(item.key, fade.*item.field);
    defaults.set_int("camera.fade_minimum", fade.minimum);
    for (auto key : {"display.grass", "display.pc_names", "display.npc_names", "display.own_name",
                     "display.spell_effects", "display.con_name_colour", "display.plate_overlap_fade",
                     "display.head_tracking", "display.npc_looks", "display.target_plate_highlight",
                     "mouse.wheel_zoom", "mouse.player_menu", "mouse.right_click_consider",
                     "mouse.right_click_corpse_consider"}) defaults.set_bool(key, true);
    for (auto key : {"display.show_invis_undead", "display.target_plate_through_walls", "mouse.invert_y"})
        defaults.set_bool(key, false);
    defaults.set_int("display.show_names", 4);
    defaults.set_int("mouse.sensitivity", 10);
    auto& text = files["hailstone.ini"];
    Config current;
    if (text) current.parse(*text);
    for (const auto& [key, value] : defaults.entries())
        if (!current.get(key) && config_group(key, value, true) != Group::Count) current.set(key, value);
    text = current.to_string();
}

std::vector<ProfileField> capture_profile_fields(const ProfileFiles& files, View pack) {
    std::vector<ProfileField> out;
    for (auto store : {Store::Config, Store::Options, Store::Chat, Store::Actions, Store::Windows, Store::Pack}) {
        const auto name = filename(store, pack);
        const auto it = files.find(name);
        if (name.empty() || it == files.end() || !it->second) continue;
        const auto& text = *it->second;
        const auto capture = [&](const std::string& section, const std::string& key, const std::string& value) {
            const auto setting = identify(section, key, value, false);
            if (setting.store == store && setting.group != Group::Count)
                out.push_back({setting.group, section, key, value});
        };
        if (store == Store::Config) {
            Config config;
            config.parse(text);
            // As in KeyMap::load, a legacy binding overrides the modern key. Never copy free-form keymap text.
            for (const auto& [key, map] : bindings()) {
                if (auto raw = config.get(map.legacy)) {
                    const auto code = game::parse_keymap_text(*raw);
                    if (code > 0 || code == -1) config.set_int(key, code == -1 ? 0 : code);
                }
            }
            for (const auto& [key, value] : config.entries()) capture("", key, value);
        } else if (store == Store::Pack) {
            for (const auto& [key, value] : pack_settings(text)) capture("hud", key, value);
        } else {
            IniFile ini;
            ini.parse(text, IniFile::ValueWhitespace::Preserve);
            for (const auto& section : ini.sections()) {
                for (const auto& key : ini.keys(section)) {
                    if (store == Store::Actions && iequals(section, "Socials")) {
                        if (iends_with(key, "Name")) {
                            const auto base = key.substr(0, key.size() - 4);
                            capture(section, base, read_social(ini, base));
                        }
                    } else capture(section, key, ini.get_string(section, key));
                }
            }
        }
    }
    return out;
}

std::string profile_field_id(const ProfileField& field) {
    const bool exact = field.section.empty() || field.section == "hud";
    return std::to_string(static_cast<int>(field.group)) + "/" + (exact ? field.section : lower(field.section)) +
           "/" + (exact ? field.key : lower(field.key));
}

std::string profile_field_label(const ProfileField& field) {
    if (field.group == Group::Keys && bindings().contains(field.key))
        return field.key.substr(11, field.key.size() - 13) + (field.key.ends_with("_2") ? " (alternate)" : " (primary)");
    std::string result;
    if (!field.section.empty() && field.section != "hud") result = field.section + " / ";
    View key = field.key;
    if (field.section.empty()) key.remove_prefix(key.find('.') + 1);
    else if (key.starts_with("hud.")) key.remove_prefix(4);
    for (std::size_t i = 0; i < key.size(); ++i) {
        char c = key[i];
        if (c == '.' || c == '_') c = ' ';
        if (c >= 'A' && c <= 'Z' && i && key[i - 1] >= 'a' && key[i - 1] <= 'z') result += ' ';
        if (!i && c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        result += c;
    }
    return result;
}

std::string profile_field_value(const ProfileField& field) {
    if (field.group == Group::Keys) {
        int code = 0;
        if (integer(field.value, 0, 0x700000ff, &code))
            return (code ? game::key_text(game::KeyCombo::from_int(code)) : "Unbound") + "\n" + field.value;
    } else if (field.group == Group::Socials) {
        SocialParts parts;
        if (social_parts(field.value, parts)) {
            std::string text = parts[0] + " (color " + parts[1] + ")";
            for (std::size_t i = 2; i < parts.size(); ++i)
                if (!parts[i].empty()) text += "\n" + std::to_string(i - 1) + ". " + parts[i];
            return text;
        }
    } else if (field.group == Group::Hotbars && istarts_with(field.section, "HotButtons")) {
        constexpr View types[] = {"Empty", "Weapon", "Combat skill", "Ability", "Social", "Inventory", "Menu",
                                  "Spell gem", "Pet command", "Skill", "Combat ability", "Leadership", "Item", "Krono"};
        const auto button = game::parse_hot_button(field.value);
        const auto type = static_cast<std::size_t>(button.type);
        if (type < std::size(types)) {
            std::string text(types[type]);
            if (button.type == game::HotButtonType::Social && button.slot >= game::kSocialCount)
                text = "Alternate ability";
            if (!button.label.empty()) text += " " + button.label;
            else if (button.type == game::HotButtonType::Social && button.slot >= game::kSocialCount)
                text += " " + std::to_string(button.slot - game::kSocialCount);
            else if (button.type == game::HotButtonType::SpellGem || button.type == game::HotButtonType::Social)
                text += " " + std::to_string(static_cast<std::int64_t>(button.slot) + 1);
            else text += " " + std::to_string(button.slot);
            return text + "\n" + field.value;
        }
    }
    return field.value;
}

bool valid_profile_field(const ProfileField& field, bool portable) {
    return field.group != Group::Count && identify(field.section, field.key, field.value, portable).group == field.group;
}

bool automatic_profile_field(const ProfileField& field) {
    if (!field.section.empty() || !valid_profile_field(field, true)) return false;
    if (field.group == Group::Audio || field.group == Group::Alerts) return true;
    return field.group == Group::Graphics &&
           one_of(field.key, {"display.grass", "display.pc_names", "display.npc_names", "display.own_name",
                              "display.show_names", "display.con_name_colour", "display.plate_overlap_fade",
                              "display.target_plate_highlight", "display.spell_effects", "display.spell_crowd_limit",
                              "display.target_ring_cues"});
}

std::optional<int> profile_social_slot(const ProfileField& field) {
    if (field.group != Group::Socials || !valid_profile_field(field, false)) return {};
    const auto key = lower(field.key);
    const auto at = key.find("button");
    int page = 0, button = 0;
    integer(View(key).substr(4, at - 4), 1, game::kSocialPages, &page);
    integer(View(key).substr(at + 6), 1, game::kSocialButtons, &button);
    return (page - 1) * game::kSocialButtons + button - 1;
}

bool merge_profile_fields(ProfileFiles& files, View pack, std::span<const ProfileField> fields, std::string& error) {
    error.clear();
    std::map<Store, Edits> edits;
    std::set<std::string> seen;
    for (const auto& field : fields) {
        const auto setting = identify(field.section, field.key, field.value, false);
        if (setting.group == Group::Count || field.group != setting.group || filename(setting.store, pack).empty() ||
            !seen.insert(profile_field_id(field)).second) {
            error = "The selection contains an invalid or duplicate setting.";
            return false;
        }
        edits[setting.store].push_back(&field);
    }
    for (const auto& [store, changes] : edits) {
        auto& file = files[filename(store, pack)];
        file = merge(file ? View(*file) : View{}, store, changes);
    }
    return true;
}

} // namespace hailstone::app
