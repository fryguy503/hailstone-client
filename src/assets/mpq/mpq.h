#pragma once

// MPQ archives (docs/formats/mpq.md), read-only, for the M2 models extension (docs/m2-models.md): an archive the
// player points Hailstone at, a game's or one made with an MPQ tool. Hailstone never writes one.
//
// Read: header versions 1 to 4 with the classic hash and block tables (and the hi-block table of version 2 on, for
// archives past 4 GiB); files stored whole (single unit) or in sectors, plain or encrypted (with or without the
// adjusted key), stored or compressed with zlib or bzip2, with or without sector checksums (not checked); delete
// markers, a patch archive's way of removing a lower archive's file.
// Refused with an MpqError that says why: archives with only the HET/BET tables, incremental patch files, and the
// other compressions (PKWARE implode, Huffman, ADPCM, LZMA, sparse). Archives of the reference client use none of
// these; see docs/unknowns.md for archives other tools make.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "platform/mapped_file.h"

namespace hailstone::assets {

struct MpqError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class MpqArchive {
public:
    // Maps the file read-only (platform::MappedFile) and reads its tables. Throws MpqError when it is not a usable
    // MPQ, std::runtime_error when it cannot be opened.
    static MpqArchive open(const std::filesystem::path& path);
    // The same over bytes in memory (tests; an archive kept in another file).
    static MpqArchive from_memory(std::vector<std::byte> bytes);

    enum class Entry : std::uint8_t { Missing, Present, Deleted };
    // Whether the archive holds `name` (letters in any case, '\\' or '/' between folders), holds a delete marker for
    // it, or neither. Of several entries for one name (one per locale), the neutral one (locale 0) is taken, else the
    // first in the table.
    Entry entry(std::string_view name) const;

    // The file's bytes; nullopt when it is missing or deleted. Throws MpqError when its block is damaged or stored in
    // a way not supported. Safe to call from several threads at once.
    std::optional<std::vector<std::byte>> read(std::string_view name) const;

    // The names in the archive's own "(listfile)", when it has one (an archive need not); empty otherwise.
    std::vector<std::string> listfile() const;

    std::uint16_t format_version() const { return format_version_; } // 0 .. 3: header versions 1 .. 4
    std::uint32_t sector_size() const { return sector_size_; }
    std::size_t hash_table_size() const { return hashes_.size(); }
    std::size_t block_count() const { return blocks_.size(); }
    const std::filesystem::path& path() const { return path_; } // empty from memory

private:
    struct HashEntry {
        std::uint32_t name_a = 0, name_b = 0;
        std::uint16_t locale = 0, platform = 0;
        std::uint32_t block = 0;
    };
    struct Block {
        std::uint64_t offset = 0; // from the header
        std::uint32_t packed_size = 0, file_size = 0, flags = 0;
    };

    MpqArchive() = default;
    void load_tables();
    void read_header_and_tables();
    std::size_t storage_size() const;
    // `size` bytes of the archive from `offset` (from the start of the storage); MpqError past its end.
    std::vector<std::byte> copy(std::uint64_t offset, std::uint64_t size) const;
    std::vector<std::byte> read_table(std::uint64_t position, std::uint64_t stored, std::size_t entries,
                                      std::uint32_t key, const char* what) const;
    const HashEntry* find(std::string_view name) const;
    std::vector<std::byte> read_block(const Block& block, std::string_view name) const;
    std::string where(std::string_view name) const;

    std::filesystem::path path_;
    platform::MappedFile file_;
    std::vector<std::byte> memory_;
    std::uint64_t header_offset_ = 0;
    std::uint16_t format_version_ = 0;
    std::uint32_t sector_size_ = 0;
    std::vector<HashEntry> hashes_;
    std::vector<Block> blocks_;
};

} // namespace hailstone::assets
