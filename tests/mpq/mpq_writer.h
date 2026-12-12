#pragma once

// Builds small MPQ archives in memory for the tests (assets/mpq/mpq.h, docs/formats/mpq.md): each file stored as
// asked (single unit or sectors; plain, zlib or bzip2; encrypted with or without the adjusted key; with a sector
// checksum entry), delete markers, locales, and the header variants (version 1 or 2, a user-data block or junk before
// the header). The reader's hashing and cipher are checked against the format's published keys
// (mpq_test.cpp), so the two cannot agree on a wrong scheme.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <zlib.h>

#include "assets/mpq/bzip2_glue.h"
#include "assets/mpq/mpq_crypt.h"
#include "core/byte_io.h"

namespace hailstone::test {

namespace mpq_flags {
constexpr std::uint32_t kImplode = 0x00000100;
constexpr std::uint32_t kCompress = 0x00000200;
constexpr std::uint32_t kEncrypted = 0x00010000;
constexpr std::uint32_t kFixKey = 0x00020000;
constexpr std::uint32_t kPatch = 0x00100000;
constexpr std::uint32_t kSingleUnit = 0x01000000;
constexpr std::uint32_t kDeleteMarker = 0x02000000;
constexpr std::uint32_t kSectorCrc = 0x04000000;
constexpr std::uint32_t kExists = 0x80000000;
} // namespace mpq_flags

enum class MpqPack : std::uint8_t { None, Zlib, Bzip2 };

struct MpqTestFile {
    std::string name;
    std::vector<std::byte> data;
    MpqPack pack = MpqPack::None;
    bool single_unit = false;
    bool encrypted = false;
    bool fix_key = false;
    bool sector_crc = false;
    // The sector table's end offset written twice, without the checksum flag (as the archives of a later client's
    // Data folder write every compressed file's: docs/formats/mpq.md "Sector size").
    bool end_twice = false;
    bool delete_marker = false;
    std::uint16_t locale = 0;
    std::uint32_t extra_flags = 0;             // added as they are (implode, patch: refused by the reader)
    std::optional<std::uint8_t> mask_override; // written as each compressed unit's first byte
    std::optional<std::uint16_t> sector_shift; // its own sectors, whatever the header says (backup-enUS.MPQ's)
};

struct MpqTestOptions {
    std::uint16_t format_version = 0; // 0: header version 1; 1: version 2 (with a hi-block table)
    std::uint16_t sector_shift = 0;   // 512-byte sectors
    std::uint32_t hash_size = 16;     // a power of two, unless a test wants otherwise
    bool listfile = true;
    bool user_data = false;    // an "MPQ\x1B" block at 0, the header at 512
    std::size_t junk = 0;      // bytes before the header (a multiple of 512 to be found)
    bool tombstones = false;   // each name's first slot holds a deleted entry, the name the next
};

inline std::vector<std::byte> mpq_bytes(std::string_view s) {
    std::vector<std::byte> out(s.size());
    std::memcpy(out.data(), s.data(), s.size());
    return out;
}

inline std::vector<std::byte> mpq_pack(std::span<const std::byte> in, MpqPack pack) {
    if (pack == MpqPack::Zlib) {
        uLongf size = compressBound(static_cast<uLong>(in.size()));
        std::vector<std::byte> out(size);
        if (compress2(reinterpret_cast<Bytef*>(out.data()), &size, reinterpret_cast<const Bytef*>(in.data()),
                      static_cast<uLong>(in.size()), Z_BEST_COMPRESSION) != Z_OK)
            throw std::runtime_error("compress2 failed");
        out.resize(size);
        return out;
    }
    std::size_t size = in.size() + in.size() / 100 + 600;
    std::vector<std::byte> out(size);
    if (hailstone_bzip2_compress(out.data(), &size, in.data(), in.size()) != 0)
        throw std::runtime_error("bzip2 compress failed");
    out.resize(size);
    return out;
}

// One unit as an archive stores it: compressed with its mask byte when that is smaller, else as it is.
inline std::vector<std::byte> mpq_unit(std::span<const std::byte> in, const MpqTestFile& f) {
    if (f.pack == MpqPack::None) return {in.begin(), in.end()};
    std::vector<std::byte> packed = mpq_pack(in, f.pack);
    if (packed.size() + 1 >= in.size() && !f.mask_override) return {in.begin(), in.end()};
    std::vector<std::byte> out;
    out.push_back(std::byte{f.mask_override.value_or(f.pack == MpqPack::Zlib ? std::uint8_t{0x02} : std::uint8_t{0x10})});
    out.insert(out.end(), packed.begin(), packed.end());
    return out;
}

inline std::vector<std::byte> make_mpq(std::vector<MpqTestFile> files, const MpqTestOptions& o = {}) {
    using namespace hailstone::assets;
    if (o.listfile) {
        std::string list;
        for (const auto& f : files) list += f.name + "\r\n";
        MpqTestFile lf;
        lf.name = "(listfile)";
        lf.data = mpq_bytes(list);
        lf.pack = MpqPack::Zlib;
        lf.encrypted = true;
        lf.fix_key = true;
        files.push_back(lf);
    }
    const std::uint32_t header_size = o.format_version >= 1 ? 44 : 32;

    struct BlockOut {
        std::uint32_t offset, packed, size, flags;
    };
    std::vector<BlockOut> blocks;
    std::vector<std::byte> body; // everything after the header, offsets from the header
    for (const auto& f : files) {
        const std::uint32_t sector = 512u << f.sector_shift.value_or(o.sector_shift);
        const auto offset = static_cast<std::uint32_t>(header_size + body.size());
        if (f.delete_marker) {
            blocks.push_back({offset, 0, 0, mpq_flags::kExists | mpq_flags::kDeleteMarker});
            continue;
        }
        const auto size = static_cast<std::uint32_t>(f.data.size());
        std::uint32_t flags = mpq_flags::kExists | f.extra_flags;
        if (f.pack != MpqPack::None) flags |= mpq_flags::kCompress;
        if (f.single_unit) flags |= mpq_flags::kSingleUnit;
        if (f.encrypted) flags |= mpq_flags::kEncrypted;
        if (f.fix_key) flags |= mpq_flags::kFixKey;
        if (f.sector_crc) flags |= mpq_flags::kSectorCrc;
        const std::uint32_t key = f.encrypted ? mpq_file_key(f.name, offset, size, f.fix_key) : 0;
        std::vector<std::byte> stored;
        if (f.single_unit) {
            stored = mpq_unit(f.data, f);
            if (f.encrypted) mpq_encrypt(stored, key);
        } else if (f.pack == MpqPack::None) {
            stored = f.data;
            for (std::size_t at = 0, i = 0; at < stored.size(); at += sector, ++i)
                if (f.encrypted)
                    mpq_encrypt(std::span(stored).subspan(at, std::min<std::size_t>(sector, stored.size() - at)),
                                key + static_cast<std::uint32_t>(i));
        } else {
            const std::size_t count = (f.data.size() + sector - 1) / sector;
            const std::size_t entries = count + 1 + (f.sector_crc || f.end_twice ? 1 : 0);
            std::vector<std::vector<std::byte>> units;
            for (std::size_t i = 0; i < count; ++i) {
                const std::size_t at = i * sector;
                auto unit = mpq_unit(std::span(f.data).subspan(at, std::min<std::size_t>(sector, f.data.size() - at)), f);
                if (f.encrypted) mpq_encrypt(unit, key + static_cast<std::uint32_t>(i));
                units.push_back(std::move(unit));
            }
            ByteWriter table;
            std::uint32_t at = static_cast<std::uint32_t>(entries * 4);
            for (const auto& u : units) {
                table.le(at);
                at += static_cast<std::uint32_t>(u.size());
            }
            table.le(at);
            if (f.sector_crc) table.le(at + static_cast<std::uint32_t>(count * 4));
            else if (f.end_twice) table.le(at);
            stored = table.take();
            if (f.encrypted) mpq_encrypt(stored, key - 1);
            for (const auto& u : units) stored.insert(stored.end(), u.begin(), u.end());
            if (f.sector_crc) stored.resize(stored.size() + count * 4); // checksums (not checked)
        }
        blocks.push_back({offset, static_cast<std::uint32_t>(stored.size()), size, flags});
        body.insert(body.end(), stored.begin(), stored.end());
    }

    // The hash table: every slot empty (all bits set), then each name at its slot or the next free one.
    struct Slot {
        std::uint32_t a = 0xFFFFFFFF, b = 0xFFFFFFFF;
        std::uint16_t locale = 0xFFFF, platform = 0xFFFF;
        std::uint32_t block = 0xFFFFFFFF;
    };
    std::vector<Slot> slots(o.hash_size);
    const std::uint32_t mask = o.hash_size - 1;
    for (std::uint32_t i = 0; i < files.size(); ++i) {
        std::uint32_t at = mpq_hash(files[i].name, MpqHash::TableOffset) & mask;
        if (o.tombstones) {
            while (slots[at].block != 0xFFFFFFFF) at = (at + 1) & mask;
            slots[at].block = 0xFFFFFFFE;
            at = (at + 1) & mask;
        }
        while (slots[at].block != 0xFFFFFFFF) at = (at + 1) & mask;
        slots[at] = {mpq_hash(files[i].name, MpqHash::NameA), mpq_hash(files[i].name, MpqHash::NameB), files[i].locale,
                     0, i};
    }
    ByteWriter hash;
    for (const Slot& s : slots) {
        hash.le(s.a);
        hash.le(s.b);
        hash.le(s.locale);
        hash.le(s.platform);
        hash.le(s.block);
    }
    std::vector<std::byte> hash_table = hash.take();
    mpq_encrypt(hash_table, mpq_hash("(hash table)", MpqHash::FileKey));
    ByteWriter block;
    for (const BlockOut& b : blocks) {
        block.le(b.offset);
        block.le(b.packed);
        block.le(b.size);
        block.le(b.flags);
    }
    std::vector<std::byte> block_table = block.take();
    mpq_encrypt(block_table, mpq_hash("(block table)", MpqHash::FileKey));

    const auto hash_pos = static_cast<std::uint32_t>(header_size + body.size());
    const auto block_pos = static_cast<std::uint32_t>(hash_pos + hash_table.size());
    const auto hiblock_pos = static_cast<std::uint64_t>(block_pos + block_table.size());
    const std::uint64_t archive_size = hiblock_pos + (o.format_version >= 1 ? blocks.size() * 2 : 0);

    ByteWriter w;
    if (o.user_data) {
        w.le<std::uint32_t>(0x1B51504D);
        w.le<std::uint32_t>(16);
        w.le<std::uint32_t>(512);
        w.le<std::uint32_t>(16);
        w.zeros(512 - 16);
    }
    w.zeros(o.junk);
    w.le<std::uint32_t>(0x1A51504D);
    w.le<std::uint32_t>(header_size);
    w.le(static_cast<std::uint32_t>(archive_size));
    w.le(o.format_version);
    w.le(o.sector_shift);
    w.le(hash_pos);
    w.le(block_pos);
    w.le(o.hash_size);
    w.le(static_cast<std::uint32_t>(blocks.size()));
    if (o.format_version >= 1) {
        w.le(hiblock_pos);
        w.le<std::uint16_t>(0);
        w.le<std::uint16_t>(0);
    }
    w.bytes(body);
    w.bytes(hash_table);
    w.bytes(block_table);
    if (o.format_version >= 1) w.zeros(blocks.size() * 2); // every block below 4 GiB
    return w.take();
}

// Overwrites the 32-bit little-endian value at byte `at` (a header field, to damage it on purpose).
inline void mpq_patch_u32(std::vector<std::byte>& archive, std::size_t at, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) archive[at + static_cast<std::size_t>(i)] = static_cast<std::byte>((value >> (8 * i)) & 0xff);
}

} // namespace hailstone::test
