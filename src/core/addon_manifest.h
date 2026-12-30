#pragma once

// An add-on's manifest (docs/addons.md): hailstone-addon.txt in a GitHub repository or as an asset of its releases,
// which the add-on manager fetches to install scripts, plugins, tools, upscalers, UI packs or hosted add-ons and keep them up to date. A Hailstone
// feature with no original counterpart. Text, one record a line, like the update manifest (core/update_manifest.h):
//
//   hailstone-addon 1
//   name autoloot
//   kind script                      script | plugin | tool | upscaler | ui | hosted | animation
//   version 1.3.0
//   min_client 0.2.0                 optional: the oldest Hailstone it works with
//   author Someone                   optional
//   title Auto AA Spend              optional, at most once: the name the player sees (display only; the name stays
//                                    the identity), at most 60 bytes
//   description Loots what you tell it to.   optional, the rest of the line
//   removal_reason Now built into Hailstone.  optional, asks the player to remove an installed copy
//   caps read,events,actions,ui      what it needs (docs/plugins.md "Capabilities"); a ceiling on what it gets; a
//                                    tool's are none (it is a program of its own, not run by the client)
//   required_tlos Me,Target          TLO roots essential to a script or plugin, or none
//   suggested_tlos Spawn             roots used by optional features, or none
//   requires buffcore 1.2.0          another add-on it needs (core/addon_dependency.h), repeated for each; optional
//   wants mapmarks owner/mapmarks    another add-on it can use; optional
//   hosts apps managed,native        a plugin's: a folder of its own it takes hosted add-ons into, and what they may
//                                    hold; optional, at most 4
//   bundles runtime/mono managed,native  a plugin's: a folder of its own package that holds libraries besides its
//                                    own (a runtime it loads itself), and which; optional, at most 4
//   host hsmono 10.2.0 owner/hsmono  a hosted add-on's: the plugin it runs inside (as a requires), once
//   slot apps                        a hosted add-on's: the host's folder it goes in, plugins/<host>/<slot>/<name>/
//   pack_key <64 hex digits>         an animation pack's: the key its sealed files (.hsglb) open with
//   notes https://...                optional: its release notes
//   package any 41233 <sha256> autoloot-1.3.0.zip
//   key <Ed25519 public key, 64 hex digits>          optional
//   signature <Ed25519 signature, 128 hex digits>    with a key: over every byte before this line, which ends the file
//
// A script or UI pack has one package, for "any" platform; a plugin, tool or upscaler one for each platform it is built for
// (update_platform()'s names); a hosted add-on either or both, its platform's taken before "any". A package's file is a name beside the manifest's address (the same release's asset, or the same branch's
// file) or an https address on GitHub (core/addon_source.h). Unknown records are skipped, for later versions; a
// record this knows that does not parse refuses the whole manifest. Nothing here is trusted: the manifest comes from
// whoever controls the repository.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/addon_dependency.h"
#include "core/ed25519.h"
#include "core/pack_seal.h"
#include "core/sha256.h"
#include "core/version.h"

namespace hailstone {

// A tool is a program of its own with its files (Hailstone Texture Studio), in tools/<name>/: the client starts it
// when the player asks, and never loads or runs anything of it itself. An upscaler is an upscaler provider
// (sdk/hailstone_upscaler.h) with the runtime it needs, in upscalers/<name>/: the client loads it at the start when
// display.upscaler names it. A UI pack is a trusted interface replacement in ui-addons/<name>/. A hosted add-on runs
// inside a plugin add-on, its host, which loads it (HSMono's .NET scripts): it goes in a folder the host's manifest
// offers (`hosts`), plugins/<host>/<slot>/<name>/, and the client never loads anything of it itself
// (docs/addons.md "Hosted add-ons").
// An animation pack (docs/addons.md "Animation packs") is data alone: a model's clips (<CODE>.glb, or sealed
// <CODE>.hsglb) and manifests (<CODE>.ini), in animations/<name>/, which the Animation Pack choice lists.
// A scene (docs/addons.md "Character select scenes") is data alone too: a scene.txt, its .glb models and .dds textures, in
// select-scenes/<name>/, which the Character select scene choice lists.
enum class AddonKind : std::uint8_t { Script, Plugin, Tool, Upscaler, Ui, Hosted, Animation, Scene };

// A folder a plugin takes hosted add-ons into (its manifest's `hosts` record), and what they may hold there.
struct AddonHostSlot {
    std::string slot;     // addon_name_ok: plugins/<host>/<slot>/
    bool managed = false; // .NET assemblies of IL alone (core/binary_header.h BinaryHeader::managed)
    bool native = false;  // libraries for the platform, in a platform's own package
};
inline constexpr std::size_t kMaxAddonHostSlots = 4;

// A folder of a plugin's own package that holds libraries besides the plugin's (its manifest's `bundles` record): a
// runtime the plugin loads itself, as HSMono loads Mono. Its files are checked as a hosted add-on's are, by header.
struct AddonBundle {
    std::string folder;   // 1 to 3 addon_name_ok parts joined by '/', inside plugins/<name>/
    bool managed = false; // .NET assemblies of IL alone
    bool native = false;  // libraries for the package's platform
};
inline constexpr std::size_t kMaxAddonBundles = 4;

struct AddonPackage {
    std::string platform; // "any" (a script or UI pack), or "linux-x64", "windows-x64" ... (plugin/tool/upscaler)
    std::uint64_t size = 0;
    Sha256Digest sha256{};
    std::string file;     // a file name beside the manifest, or an https address on GitHub
};

// A title is the name a player sees beside the add-on's short name, so it stays short enough for a list row (bytes).
inline constexpr std::size_t kMaxAddonTitle = 60;

// An InGame.cfg line an add-on asks the player to add (its manifest's `ingame` record): one command, shown to the
// player whole and run as their own typed line.
inline constexpr std::size_t kMaxAddonCfgLines = 4;
inline constexpr std::size_t kMaxAddonCfgLine = 200; // bytes
// Whether `line` can be one: starts with '/' and a letter, printable ASCII alone, no longer than kMaxAddonCfgLine.
bool addon_cfg_line_ok(std::string_view line);

struct AddonManifest {
    std::string name;      // addon_name_ok: its folder under scripts/, plugins/, tools/, upscalers/, ui-addons/ or
                           // plugins/<host>/<slot>/
    AddonKind kind = AddonKind::Script;
    bool autoload = false; // managed Lua addon: installed activation is controlled by the player
    Version version;
    std::string version_text;
    std::optional<Version> min_client;
    std::string min_client_text;
    std::string author;
    std::string title;          // the name shown to players, "" none; display only, name stays the identity
    std::string description;
    std::string removal_reason; // empty unless the repository requests removal
    std::vector<std::string> caps; // the words as written, lower case (the caller checks they are capabilities); a
                                   // tool's, upscaler's and UI pack's are empty (UI trust is granted separately)
    std::string notes;             // http(s), "" none
    std::vector<AddonPackage> packages;
    std::optional<Ed25519PublicKey> key; // set only when the signature checked against it
    // Missing declarations are unknown. An explicit "none" is a known empty list.
    std::optional<std::vector<std::string>> required_tlos, suggested_tlos;
    std::vector<AddonDependency> dependencies; // requires and wants, in the manifest's order (a script, plugin or
                                               // hosted add-on's); a hosted add-on's host is first, as a requires
    std::vector<AddonHostSlot> hosts;          // a plugin's: the folders it takes hosted add-ons into
    std::vector<AddonBundle> bundles;          // a plugin's: the folders of its package that hold other libraries
    std::optional<AddonDependency> host;       // a hosted add-on's: the plugin it runs inside
    std::string slot;                          // a hosted add-on's: the host's folder it goes in
    std::optional<PackKey> pack_key;           // an animation pack's: its sealed files' key (core/pack_seal.h)
    std::vector<std::string> ingame;           // InGame.cfg lines it asks for (a script, plugin or hosted add-on's)
};

// The manifest in `text`; nullopt with *error why not. A manifest with a key must carry a signature that matches it,
// and one with a signature must carry the key.
std::optional<AddonManifest> parse_addon_manifest(std::string_view text, std::string* error = nullptr);

// Whether `name` can be an add-on's: 1 to 32 letters, digits, '-' and '_', starting with a letter or digit.
inline bool addon_name_ok(std::string_view name) {
    if (name.empty() || name.size() > 32) return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!alnum && (i == 0 || (c != '-' && c != '_'))) return false;
    }
    return true;
}

// The declarations in a manifest or installed record. An invalid list returns nullopt.
std::optional<std::vector<std::string>> parse_addon_tlo_list(std::string_view text);
void remove_required_tlos(const std::vector<std::string>& required, std::vector<std::string>& suggested);

// The package for `platform` ("any" for a script, UI pack, animation pack or scene), or null.
const AddonPackage* addon_package_for(const AddonManifest& manifest, std::string_view platform);
// The package to install on `platform` (update_platform()'s name), or null when there is none for it: a script's or
// UI pack's "any", a plugin's, tool's or upscaler's own, a hosted add-on's own or else its "any".
const AddonPackage* addon_package_to_install(const AddonManifest& manifest, std::string_view platform);
// An address a manifest's notes may hold: https:// or http://, no spaces or control characters, at most 500 bytes.
// Checked again where a link is opened (an installed.txt's notes are the player's to edit).
bool addon_web_address_ok(std::string_view s);

// A title as the client shows it: shown text of at most kMaxAddonTitle bytes, well-formed UTF-8, and no "##" (ImGui
// hides the text after it). The manifest's title and installed.txt's title both pass it, or are left out.
bool addon_title_ok(std::string_view s);
// The slot named `slot` (any case) of a plugin's `hosts`, or null.
const AddonHostSlot* addon_host_slot(const std::vector<AddonHostSlot>& hosts, std::string_view slot);
// A `hosts` record's words back ("apps managed,native"), as installed.txt keeps them.
std::string addon_host_slot_text(const AddonHostSlot& slot);
// The words after `hosts`: "<slot> <what>", nullopt when they do not read.
std::optional<AddonHostSlot> parse_addon_host_slot(std::string_view text);
// The words after `bundles`: "<folder> <what>", nullopt when they do not read.
std::optional<AddonBundle> parse_addon_bundle(std::string_view text);
// The bundle `path` (a file of the package, '/'-separated) lies in, by its folder in any case, or null.
const AddonBundle* addon_bundle_of(const std::vector<AddonBundle>& bundles, std::string_view path);

// All of an add-on's files, unpacked, at most: a script's or UI pack's, and a plugin's, tool's, upscaler's or hosted
// add-on's.
inline constexpr std::uint64_t kAddonMaxScriptBytes = 64ull * 1024 * 1024;
// An animation pack's: a model's clips run to tens of MB each (the 28 Luclin models' together, about 170 MB).
inline constexpr std::uint64_t kAddonMaxAnimationBytes = 1024ull * 1024 * 1024;
// A scene's: the one that ships with Hailstone is 7 MB.
inline constexpr std::uint64_t kAddonMaxSceneBytes = 256ull * 1024 * 1024;
inline constexpr std::uint64_t kAddonMaxPluginBytes = 512ull * 1024 * 1024;
std::uint64_t addon_max_unpacked(AddonKind kind);
// The largest package file a manifest of this kind may name: what it unpacks to at most, plus room for the zip's
// headers (a stored file is no smaller in the zip). The download stops at the size the manifest gives, so this is
// what keeps a manifest from filling the disk.
std::uint64_t addon_max_package(AddonKind kind);

} // namespace hailstone
