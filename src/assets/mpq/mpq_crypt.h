#pragma once

// The MPQ archives' hashing and encryption (docs/formats/mpq.md): the 1280-entry table both are built from, the
// string hash that places a name in the hash table and gives the tables' and files' keys, and the cipher over 32-bit
// little-endian words. Format knowledge: StormLib's documentation and "The MoPaQ Archive Format" (THIRD_PARTY.md).

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace hailstone::assets {

// Which of the hash's four uses: a name's first hash-table slot, its two check hashes, or a key.
enum class MpqHash : std::uint32_t { TableOffset = 0, NameA = 1, NameB = 2, FileKey = 3 };

// The hash of `name`, ASCII letters in either case, '/' taken as '\\' (archives store "World\\...").
std::uint32_t mpq_hash(std::string_view name, MpqHash type);

// The key of a stored file: the hash of its name without the folders; with `fix_key` (the block's 0x00020000
// flag), offset by where the block starts in the archive and its unpacked size.
std::uint32_t mpq_file_key(std::string_view name, std::uint32_t block_offset, std::uint32_t file_size, bool fix_key);

// Decrypts (or encrypts) `data` in place with `key`: its whole 32-bit words, little-endian; trailing bytes (a size
// not a multiple of 4) are stored as they are.
void mpq_decrypt(std::span<std::byte> data, std::uint32_t key);
void mpq_encrypt(std::span<std::byte> data, std::uint32_t key);

} // namespace hailstone::assets
