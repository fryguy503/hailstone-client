#pragma once

// MacroQuest's Top-Level Objects (TLOs) and data types, answered from this client's state. A TLO (Me, Target,
// Spawn[...], Group, Zone, ...) gives a value; a value of a data type has members (Me.PctHPs, Target.Distance,
// Me.Buff[1].Duration), each member taking an optional index (the text in [] or the Lua call's arguments). The
// same evaluation serves MQ's ${...} text (mq/parse.h), Lua's mq.TLO (mq/lua_mq.h) and the compiled plugins'
// host API (plugin/hailstone_plugin.h).
//
// Names are MacroQuest's (docs: https://docs.macroquest.org/reference/top-level-objects/), case-insensitive as
// in MQ; what is covered is in docs/plugins.md. An unknown TLO or member, or a member of nothing, is nil (MQ's
// NULL), never an error.

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace hailstone::net { class GameConnection; }
namespace hailstone::nav { class NavControl; }

namespace hailstone::mq {

struct Type;
struct Context;

struct Value {
    enum class Kind : std::uint8_t { Nil, Bool, Int, Float, String, Object };
    Kind kind = Kind::Nil;
    bool b = false;
    std::int64_t i = 0; // Int; Object: what it refers to (a spawn id, a buff slot, a spell id ...)
    double f = 0;       // Float; Object: a second number (a heading's degrees, a gem's spell ...)
    std::string s;      // String; Object: a name it refers to
    const Type* type = nullptr;

    static Value nil() { return {}; }
    static Value boolean(bool v) {
        Value x;
        x.kind = Kind::Bool;
        x.b = v;
        return x;
    }
    static Value integer(std::int64_t v) {
        Value x;
        x.kind = Kind::Int;
        x.i = v;
        return x;
    }
    static Value number(double v) {
        Value x;
        x.kind = Kind::Float;
        x.f = v;
        return x;
    }
    static Value string(std::string v) {
        Value x;
        x.kind = Kind::String;
        x.s = std::move(v);
        return x;
    }
    static Value object(const Type* t, std::int64_t handle, double second = 0, std::string name = {}) {
        if (!t) return nil();
        Value x;
        x.kind = Kind::Object;
        x.type = t;
        x.i = handle;
        x.f = second;
        x.s = std::move(name);
        return x;
    }
    bool is_nil() const { return kind == Kind::Nil; }
};

// A Lua value can outlive the actor or spell in a slot. The root itself is always a fresh lookup.
struct TloObservation {
    std::uint64_t incarnation = 0;
    std::uint64_t revision = 0;
    std::uint32_t id = 0;
    std::uint32_t source = 0;
    bool operator==(const TloObservation&) const = default;
};
TloObservation observe_tlo(const Context& c, const Value& v, std::string_view member = {});

// A member: (context, the value it is a member of, the index text; empty = none).
using MemberFn = std::function<Value(const Context&, const Value& self, std::string_view index)>;
using TloFn = std::function<Value(const Context&, std::string_view index)>;

struct CaseLess {
    bool operator()(std::string_view a, std::string_view b) const;
    using is_transparent = void;
};

struct Type {
    std::string name;
    std::map<std::string, MemberFn, CaseLess> members;
    // For static editor completion. A method that acts or has no declared result ends the chain.
    std::map<std::string, const Type*, CaseLess> member_types;
    // What the value is when used as a plain value (MQ's ToString / a Lua call without arguments): a spawn's
    // CleanName, a spell's Name, ... ; null: the type's name.
    std::function<Value(const Context&, const Value& self)> to_value;
    // Members not found here are looked up there (MQ's inheritance: character → spawn, buff → spell).
    // `convert` turns the value into the parent's (a buff slot into its spell); null keeps it.
    const Type* parent = nullptr;
    std::function<Value(const Context&, const Value& self)> convert;
    // Members not in `members` (a plugin's TLO answers any name it knows): nil = no such member.
    std::function<Value(const Context&, const Value& self, std::string_view name, std::string_view index)> any_member;
};

class Registry;

// What the TLOs read. The client fills it; null pieces answer nil.
// An ability the player activates other than a spell, as the Ability Book sees it (app/lua_ui_abilitybook.cpp):
// Me.AbilityReady (a skill), Me.CombatAbilityReady (a discipline), Me.AltAbilityReady (an activated AA).
enum class AbilityKind : std::uint8_t { Skill, Discipline, AltAbility };
struct AbilityState {
    std::string name;
    bool ready = false;            // its reuse timer has run out; its costs are the script's to check
    std::int64_t remaining_ms = 0; // until it is ready
    std::int64_t reuse_ms = 0;
};

// What a stock window's child shows, for Window[w].Child[c] (the client's UiApi::window_child: the window's own
// state, the same answers it draws with, with no drawing needed).
// A picture a script shows (mq.CreateTexture, mq/lua_mq.cpp): the ImTextureID the ui functions draw, and its size.
struct ScriptTexture {
    void* id = nullptr;
    int width = 0, height = 0;
};

struct WindowChild {
    std::optional<std::string> text;
    std::optional<bool> enabled; // nullopt: the window leaves it as its XML has it
    std::optional<bool> shown;
    std::optional<int> gauge;    // a gauge's value, 0..1000
    bool is_list = false;        // a list: its rows below, when they were asked for
    int columns = 0;
    std::vector<std::vector<std::string>> rows; // each row's column texts
};

// What the mouse carries (CCursorAttachment), for the CursorAttachment TLO: an item held, money, a spell picked up in
// the spell book, or a hot button (dragged from a window or a bar). The held item itself is the connection's cursor.
struct CursorHold {
    enum class Kind : std::uint8_t { Item, Money, BookSpell, Button };
    Kind kind = Kind::Item;
    std::uint32_t coins = 0;       // Money: the count of the coin held
    std::int32_t book_slot = -1;   // BookSpell
    // Button: game::HotButton's type, value, item id and GUID (an item link), and the text it shows.
    std::uint8_t button_type = 0;
    std::int32_t button_slot = 0;
    std::int32_t button_item_id = 0;
    std::string button_guid;
    std::string button_text;
};

// A script the client runs, as the Lua TLO (MQ2Lua's) gives it.
struct LuaScriptInfo {
    std::string name;
    std::string status; // "RUNNING", "PAUSED", "EXITED", "ERROR"
    std::vector<std::string> args;
};

struct Context {
    const Registry* registry = nullptr;
    const net::GameConnection* conn = nullptr;
    nav::NavControl* nav = nullptr; // the client's navigation (/nav, the Navigation TLO); null: none
    std::function<bool(std::string_view window)> window_open; // Window[name].Open
    // Window[name].Child[child]'s reads (`rows`: a list's rows too); nullopt: no such window.
    std::function<std::optional<WindowChild>(std::string_view window, std::string_view child, bool rows)> window_child;
    // MQ's window methods, which act as they are read (/invoke ${Window[...].DoOpen} only reads its line):
    // "leftmouseup" and "rightmouseup" on a child (`child` empty: the window), "doopen" and "doclose" on a window.
    // False: nothing took it.
    std::function<bool(std::string_view window, std::string_view child, std::string_view action)> window_act;
    std::function<bool(std::string_view plugin)> plugin_loaded; // Plugin[name].IsLoaded
    std::function<bool()> foreground; // EverQuest.Foreground: the game's window has the focus; null: false
    // One of the player's abilities by name (or an AA's group, a skill's number); nullopt: the player has none such.
    std::function<std::optional<AbilityState>(AbilityKind, std::string_view name)> ability;
    // Line of sight in the zone between two points (world coordinates, game/coords.h): nullopt while the zone's
    // collision is not loaded. LineOfSight[y,x,z:y,x,z].
    std::function<std::optional<bool>(const std::array<float, 3>& from, const std::array<float, 3>& to)> line_of_sight;
    // The client's own check from the player's eyes to a spawn, the one its abilities use (PlayerBase::CanSee):
    // Spawn.LineOfSight. nullopt: no such spawn, or no collision loaded.
    std::function<std::optional<bool>(std::uint32_t spawn)> can_see;
    // The methods that act as they are read (MQ's TypeMethods): a command line run as the running code's own (its
    // capabilities and the server's command rules apply), and the actions with no command of their own: "remove_buff"
    // (the player's buff slot), "remove_aura" (the aura's spawn id), held to the 'actions' capability. False: nothing
    // took it.
    std::function<bool(std::string_view line)> run_command;
    std::function<bool(std::string_view action, std::int64_t arg)> act;
    // The Lua TLO: the scripts the client holds (running, paused or ended and not yet cleared; null: none), and the
    // folders Lua.Dir[lua] and Lua.Dir[modules] give (UTF-8; empty answers nil).
    std::function<std::vector<LuaScriptInfo>()> lua_scripts;
    // The CursorAttachment TLO: what the mouse carries; nullopt (or null) for nothing.
    std::function<std::optional<CursorHold>()> cursor_attachment;
    std::string lua_dir, lua_modules_dir;
    std::string server_name;
    std::string ui_skin = "default";
    // MacroQuest.Path[config] and Hailstone.Path[config]: the folder the scripts' settings go in (<data folder>/scripts/config, as UTF-8, with no
    // trailing separator, as MQ gives its paths); empty answers nil. A script asking gets caller_config_path's.
    std::string config_path;
    // The running script's own folder (its mq.configDir, config/<name>/), which MacroQuest.Path[config] answers in
    // its place while a script asks; nullopt (or null) while the player, a macro or a plugin asks.
    std::function<std::optional<std::string>()> caller_config_path;
};

// Who registered a TLO: the client itself, or an add-on (a compiled plugin's AddTopLevelObject). The Server
// Management view lists the two apart; a description is text only and says nothing about where a TLO came from.
enum class TloOrigin : std::uint8_t { BuiltIn, Addon };

struct TloCatalogEntry {
    std::string name;
    std::string description; // empty: none given
    TloOrigin origin = TloOrigin::BuiltIn;
};

class Registry {
public:
    Registry();
    ~Registry();

    // A new type (or the one of that name); keep the pointer, it stays valid.
    Type& type(const std::string& name);
    const Type* find_type(std::string_view name) const;
    void add_tlo(std::string name, TloFn fn, std::string_view description = {}, TloOrigin origin = TloOrigin::BuiltIn);
    void remove_tlo(std::string_view name);
    bool has_tlo(std::string_view name) const;
    std::vector<std::string> tlos() const;
    std::vector<TloCatalogEntry> tlo_catalog() const;
    std::uint32_t tlo_catalog_serial() const { return tlo_catalog_serial_; }
    // Every declared type, in name order (tools/tlodump.cpp dumps these for the editor catalogue).
    std::vector<const Type*> types() const;
    // The type completion follows after the built-in root `name` (Me -> character, Cursor -> item); empty for an
    // add-on's root or one with no matching type (completion stops at the name).
    std::string root_type(std::string_view name) const;

    // Whether the server's TLO policy (plugin::TloRules) lets the code running now look up the root `name`. Silent:
    // for completion and other checks that are not a lookup.
    bool tlo_allowed(const Context& ctx, std::string_view name) const;
    // The same for a lookup: a refusal also tells the player, once for each caller (the script or plugin running,
    // or the player) and root until the server's rules change, through set_denial_notice's function, as
    // GameConnection::allow_server_command does for a blocked command. tlo() checks with it.
    bool allow_tlo(const Context& ctx, std::string_view name) const;
    // Where those notices go (a chat line); null: nowhere.
    void set_denial_notice(std::function<void(const std::string& text)> fn) { denial_notice_ = std::move(fn); }
    Value tlo(const Context& ctx, std::string_view name, std::string_view index = {}) const;
    Value member(const Context& ctx, const Value& self, std::string_view name, std::string_view index = {}) const;
    // An object's plain value (its type's to_value, until it is not an object); other values as they are.
    Value plain(const Context& ctx, const Value& v) const;
    // MQ's text for a value: TRUE / FALSE, floats with two decimals, NULL for nil.
    std::string text(const Context& ctx, const Value& v) const;

    // Completion for an editor: `path` is MQ's text up to the cursor ("Me.Buff[1].Du", "Tar"). The TLOs, or the
    // members of the type before the last '.', whose names start with the last part (ignoring case), sorted.
    // Completion must never execute a TLO, member or add-on callback. Undeclared result types stop the chain.
    std::vector<std::string> complete(const Context& ctx, std::string_view path) const;

    // The built-in types every value has members of: int, float, string, bool (MQ's pure types).
    const Type* int_type() const { return int_; }
    const Type* float_type() const { return float_; }
    const Type* string_type() const { return string_; }
    const Type* bool_type() const { return bool_; }

private:
    struct TloRegistration {
        TloFn fn;
        std::string description;
        TloOrigin origin = TloOrigin::BuiltIn;
    };
    std::map<std::string, std::unique_ptr<Type>, CaseLess> types_;
    std::map<std::string, TloRegistration, CaseLess> tlos_;
    std::uint32_t tlo_catalog_serial_ = 0;
    std::function<void(const std::string&)> denial_notice_;
    // The (caller, root) pairs told about under the rules of this connection and serial.
    mutable std::set<std::pair<std::string, std::string>> denials_told_;
    mutable const net::GameConnection* denials_conn_ = nullptr;
    mutable std::uint32_t denials_serial_ = 0;
    const Type *int_ = nullptr, *float_ = nullptr, *string_ = nullptr, *bool_ = nullptr;
};

// MQ's index splitting: "a,b" → {"a", "b"}, trimmed.
std::vector<std::string> split_index(std::string_view index);
// A whole-number index ("3"), or nullopt-like -1 when the text is not one.
bool parse_int(std::string_view text, std::int64_t& out);
bool parse_float(std::string_view text, double& out);
// A number cut to a whole one (toward zero), as ${Int[...]} and float.Int give it; nullopt for NaN, an infinity or one
// past int64 (std::from_chars reads "nan", "inf" and 1e300, and a cast of those is undefined).
std::optional<std::int64_t> whole_number(double d);
// A number read from text as T when it is finite and fits T (an integer T: cut toward zero); nullopt for NaN, an
// infinity or one beyond T, whose cast would be undefined. For ids, door numbers, coordinates.
template <typename T> std::optional<T> in_range(double d) {
    if constexpr (std::is_floating_point_v<T>) {
        if (!std::isfinite(d) || std::fabs(d) > static_cast<double>(std::numeric_limits<T>::max())) return std::nullopt;
        return static_cast<T>(d);
    } else {
        static_assert(std::is_integral_v<T> && sizeof(T) <= 4, "whole_number for 64 bits");
        const double t = std::trunc(d); // (NaN stays NaN and fails below)
        if (!(t >= static_cast<double>(std::numeric_limits<T>::min()) && t <= static_cast<double>(std::numeric_limits<T>::max())))
            return std::nullopt;
        return static_cast<T>(t);
    }
}
bool iequals(std::string_view a, std::string_view b);
// Case-insensitive substring.
bool icontains(std::string_view haystack, std::string_view needle);

// The game's TLOs and types (mq/tlo_game.cpp): Me, Target, Spawn, SpawnCount, NearestSpawn, Group, Zone, Spell,
// Cursor, FindItem, FindItemCount, Window, Time, GameTime, EverQuest, MacroQuest, Hailstone, Int, Float, Bool, String, Math, If,
// Range, Plugin, ...
void register_game_tlos(Registry& r);

} // namespace hailstone::mq
