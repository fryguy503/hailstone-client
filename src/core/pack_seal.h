#pragma once

// A sealed animation pack file (<CODE>.hsglb, docs/research/animation-packs.md "Sealed packs"): a model's .glb
// compressed with zlib, then encrypted with XChaCha20-Poly1305 (Monocypher's crypto_aead_lock) under the pack's key,
// which the add-on's manifest carries (`pack_key`) and the installer stores in addons/installed.txt.
//
// It keeps honest people honest and no more: the client is open source and decrypts the file in memory, so anyone
// who wants the .glb can have it. What it stops is copying a pack's files out of its folder into other software.
//
// Layout, little endian:
//   8   "HSGLB" 0 1 0        magic and format version 1
//   8   the .glb's size
//   24  nonce (random, one per file)
//   16  Poly1305 tag
//   ..  the zlib stream, encrypted
// The first 16 bytes and the model's code (the file's stem, "DAM") are authenticated with it, so a file renamed to
// another model's, or with its size changed, does not open.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone {

inline constexpr std::string_view kSealedPackExtension = ".hsglb";
inline constexpr std::string_view kPackKeyFile = "pack.key";
inline constexpr std::size_t kSealedPackHeader = 8 + 8 + 24 + 16;

using PackKey = std::array<std::uint8_t, 32>;
using PackNonce = std::array<std::uint8_t, 24>;

// The loader looks up model files by exact name on case-sensitive filesystems.
bool valid_animation_filename(std::string_view name);

// 64 hex digits (either case), surrounding white space allowed: pack.key's text and the manifest's `pack_key`.
std::optional<PackKey> parse_pack_key(std::string_view text);
std::string pack_key_hex(const PackKey& key);

// Whether `bytes` start as a sealed pack file does.
bool is_sealed_pack(std::span<const std::byte> bytes);

// `plain` (a .glb) sealed for the model `code`. Empty when zlib fails.
std::vector<std::byte> seal_pack_file(std::span<const std::byte> plain, const PackKey& key, std::string_view code,
                                      const PackNonce& nonce);

// The .glb inside `sealed`, or nullopt with *error why not: not a sealed file, a version this does not read, larger
// than `max_size`, or it does not open under `key` for `code` (the wrong key, another model's file, damaged).
std::optional<std::vector<std::byte>> open_pack_file(std::span<const std::byte> sealed, const PackKey& key,
                                                     std::string_view code, std::uint64_t max_size,
                                                     std::string* error = nullptr);

} // namespace hailstone
