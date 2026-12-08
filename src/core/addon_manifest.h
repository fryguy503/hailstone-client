#pragma once

// An add-on's manifest (docs/addons.md): hailstone-addon.txt in a GitHub repository or as an asset of its releases,
// which the add-on manager fetches to install scripts, plugins, tools, upscalers or UI packs and keep them up to date. A Hailstone
// feature with no original counterpart. Text, one record a line, like the update manifest (core/update_manifest.h):
//
//   hailstone-addon 1
//   name autoloot
//   kind script                      script | plugin | tool | upscaler | ui
//   version 1.3.0
//   min_client 0.2.0                 optional: the oldest Hailstone it works with
//   author Someone                   optional
//   description Loots what you tell it to.   optional, the rest of the line
//   removal_reason Now built into Hailstone.  optional, asks the player to remove an installed copy
//   caps read,events,actions,ui      what it needs (docs/plugins.md "Capabilities"); a ceiling on what it gets; a
//                                    tool's are none (it is a program of its own, not run by the client)
//   required_tlos Me,Target          TLO roots essential to a script or plugin, or none
//   suggested_tlos Spawn             roots used by optional features, or none
//   requires buffcore 1.2.0          another add-on it needs (core/addon_dependency.h), repeated for each; optional
//   wants mapmarks owner/mapmarks    another add-on it can use; optional
//   notes https://...                optional: its release notes
//   package any 41233 <sha256> autoloot-1.3.0.zip
//   key <Ed25519 public key, 64 hex digits>          optional
//   signature <Ed25519 signature, 128 hex digits>    with a key: over every byte before this line, which ends the file
//
// A script or UI pack has one package, for "any" platform; a plugin, tool or upscaler one for each platform it is built for
// (update_platform()'s names). A package's file is a name beside the manifest's address (the same release's asset, or the same branch's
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
#include "core/sha256.h"
#include "core/version.h"

namespace hailstone {

// A tool is a program of its own with its files (Hailstone Texture Studio), in tools/<name>/: the client starts it
// when the player asks, and never loads or runs anything of it itself. An upscaler is an upscaler provider
// (sdk/hailstone_upscaler.h) with the runtime it needs, in upscalers/<name>/: the client loads it at the start when
// display.upscaler names it. A UI pack is a trusted interface replacement in ui-addons/<name>/.
enum class AddonKind : std::uint8_t { Script, Plugin, Tool, Upscaler, Ui };

struct AddonPackage {
    std::string platform; // "any" (a script or UI pack), or "linux-x64", "windows-x64" ... (plugin/tool/upscaler)
    std::uint64_t size = 0;
    Sha256Digest sha256{};
    std::string file;     // a file name beside the manifest, or an https address on GitHub
};

struct AddonManifest {
    std::string name;      // addon_name_ok: its folder under scripts/, plugins/, tools/, upscalers/ or ui-addons/
    AddonKind kind = AddonKind::Script;
    bool autoload = false; // managed Lua addon: installed activation is controlled by the player
    Version version;
    std::string version_text;
    std::optional<Version> min_client;
    std::string min_client_text;
    std::string author;
    std::string description;
    std::string removal_reason; // empty unless the repository requests removal
    std::vector<std::string> caps; // the words as written, lower case (the caller checks they are capabilities); a
                                   // tool's, upscaler's and UI pack's are empty (UI trust is granted separately)
    std::string notes;             // http(s), "" none
    std::vector<AddonPackage> packages;
    std::optional<Ed25519PublicKey> key; // set only when the signature checked against it
    // Missing declarations are unknown. An explicit "none" is a known empty list.
    std::optional<std::vector<std::string>> required_tlos, suggested_tlos;
    std::vector<AddonDependency> dependencies; // requires and wants, in the manifest's order (a script or plugin's)
};

// The manifest in `text`; nullopt with *error why not. A manifest with a key must carry a signature that matches it,
// and one with a signature must carry the key.
std::optional<AddonManifest> parse_addon_manifest(std::string_view text, std::string* error = nullptr);

// Whether `name` can be an add-on's: 1 to 32 letters, digits, '-' and '_', starting with a letter or digit.
bool addon_name_ok(std::string_view name);

// The declarations in a manifest or installed record. An invalid list returns nullopt.
std::optional<std::vector<std::string>> parse_addon_tlo_list(std::string_view text);
void remove_required_tlos(const std::vector<std::string>& required, std::vector<std::string>& suggested);

// The package for `platform` ("any" for a script or UI pack), or null.
const AddonPackage* addon_package_for(const AddonManifest& manifest, std::string_view platform);

// All of an add-on's files, unpacked, at most: a script's or UI pack's, and a plugin's, tool's or upscaler's.
inline constexpr std::uint64_t kAddonMaxScriptBytes = 64ull * 1024 * 1024;
inline constexpr std::uint64_t kAddonMaxPluginBytes = 512ull * 1024 * 1024;
std::uint64_t addon_max_unpacked(AddonKind kind);
// The largest package file a manifest of this kind may name: what it unpacks to at most, plus room for the zip's
// headers (a stored file is no smaller in the zip). The download stops at the size the manifest gives, so this is
// what keeps a manifest from filling the disk.
std::uint64_t addon_max_package(AddonKind kind);

} // namespace hailstone
