#include "assets/mpq/mpq.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <tuple>

#include <zlib.h>

#include "assets/mpq/bzip2_glue.h"
#include "assets/mpq/mpq_crypt.h"
#include "core/byte_io.h"
#include "core/path_utf8.h"

// Format: "The MoPaQ Archive Format" (Justin Olbrantz and Jean-Francois Roy) and StormLib's documentation and
// headers (Ladislav Zezula, MIT): docs/formats/mpq.md, THIRD_PARTY.md. Knowledge only; no code is taken from either.

namespace hailstone::assets {

namespace {

constexpr std::uint32_t kHeaderMagic = 0x1A51504D;   // "MPQ\x1A"
constexpr std::uint32_t kUserDataMagic = 0x1B51504D; // "MPQ\x1B": user data, then the header further on
constexpr std::size_t kHeaderAlign = 512;
// A header is looked for at each 512-byte boundary of the first 128 MiB (an archive appended to another file).
constexpr std::uint64_t kHeaderSearch = 128ull * 1024 * 1024;

constexpr std::uint32_t kFileImplode = 0x00000100;
constexpr std::uint32_t kFileCompress = 0x00000200;
constexpr std::uint32_t kFileEncrypted = 0x00010000;
constexpr std::uint32_t kFileFixKey = 0x00020000;
constexpr std::uint32_t kFilePatch = 0x00100000;
constexpr std::uint32_t kFileSingleUnit = 0x01000000;
constexpr std::uint32_t kFileDeleteMarker = 0x02000000;
constexpr std::uint32_t kFileSectorCrc = 0x04000000;
constexpr std::uint32_t kFileExists = 0x80000000;

constexpr std::uint32_t kHashEmpty = 0xFFFFFFFF;   // never used: a lookup stops here
constexpr std::uint32_t kHashDeleted = 0xFFFFFFFE; // used once: a lookup goes on

constexpr std::uint8_t kCompressZlib = 0x02;
constexpr std::uint8_t kCompressBzip2 = 0x10;

// Bounds for damaged headers, before anything is allocated: the largest archives of the reference client have tables
// of 2^18 entries, 4 KiB sectors (shift 3) and files well under 1 GiB.
constexpr std::size_t kMaxTableEntries = std::size_t{1} << 22;
constexpr std::uint16_t kMaxSectorShift = 15;
constexpr std::uint32_t kMaxFileSize = 1u << 30;
// A compressed unit is decompressed into a buffer of its declared size, so the size is checked against the stored
// bytes first, and a few damaged bytes cannot ask for a gigabyte. zlib cannot pack more than 1032:1 (deflate's longest
// match, 258 bytes, in under two bits), so a zlib unit that declares more than 1040 times its bytes is damaged.
// bzip2 can pack far more; 4096:1 is the rule for it, for a compressed table, and for a sectored file in all (whose
// sectors, each at most a sector, could each declare as much). No file of the reference folders comes near it
// (docs/m2-models.md "Checked against").
constexpr std::uint64_t kMaxZlibRatio = 1040;
constexpr std::uint64_t kMaxRatio = 4096;

std::string compression_names(std::uint8_t mask) {
    struct Name {
        std::uint8_t bit;
        const char* name;
    };
    static constexpr Name kNames[] = {{0x01, "Huffman"}, {0x02, "zlib"},       {0x08, "PKWARE implode"},
                                      {0x10, "bzip2"},   {0x20, "sparse"},     {0x40, "ADPCM mono"},
                                      {0x80, "ADPCM stereo"}};
    if (mask == 0x12) return "LZMA";
    std::string out;
    for (const Name& n : kNames) {
        if (!(mask & n.bit)) continue;
        if (!out.empty()) out += " + ";
        out += n.name;
    }
    if (mask & 0x04) out += out.empty() ? "unknown (0x04)" : " + unknown (0x04)";
    return out;
}

void inflate_exact(std::span<const std::byte> in, std::span<std::byte> out) {
    if (in.size() > std::numeric_limits<uInt>::max() || out.size() > std::numeric_limits<uInt>::max())
        throw MpqError("zlib data too large");
    z_stream z{};
    z.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
    z.avail_in = static_cast<uInt>(in.size());
    if (inflateInit(&z) != Z_OK) throw MpqError("inflateInit failed");
    // One spare byte past the declared size shows a stream that runs on.
    std::byte spare{};
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    int r = inflate(&z, Z_FINISH);
    if (r == Z_BUF_ERROR && z.avail_out == 0) {
        z.next_out = reinterpret_cast<Bytef*>(&spare);
        z.avail_out = 1;
        r = inflate(&z, Z_FINISH);
        if (z.avail_out == 0) r = Z_DATA_ERROR;
    }
    const std::size_t produced = out.size() - (z.next_out == reinterpret_cast<Bytef*>(&spare) ? 0 : z.avail_out);
    inflateEnd(&z);
    if (r != Z_STREAM_END || produced != out.size()) throw MpqError("zlib data did not inflate to its declared size");
}

// Whether `stored` bytes may hold `size` decompressed, for the unit's compression (its first byte) when known.
bool plausible_ratio(std::uint64_t stored, std::uint64_t size, std::optional<std::uint8_t> mask = std::nullopt) {
    const std::uint64_t ratio = mask == kCompressZlib ? kMaxZlibRatio : kMaxRatio;
    return size <= stored * ratio;
}

void bunzip_exact(std::span<const std::byte> in, std::span<std::byte> out) {
    std::size_t size = out.size();
    const int r = hailstone_bzip2_decompress(out.data(), &size, in.data(), in.size());
    if (r != 0 || size != out.size()) throw MpqError("bzip2 data did not decompress to its declared size");
}

// One compressed unit (a sector, a single-unit file, a table): its first byte names the compression.
void decompress(std::span<const std::byte> in, std::span<std::byte> out) {
    if (in.empty()) throw MpqError("empty compressed data");
    const auto mask = std::to_integer<std::uint8_t>(in[0]);
    const auto body = in.subspan(1);
    if (mask == kCompressZlib) return inflate_exact(body, out);
    if (mask == kCompressBzip2) return bunzip_exact(body, out);
    throw MpqError("compressed with " + compression_names(mask) + ", which is not supported");
}

std::uint32_t le32(std::span<const std::byte> b, std::size_t at) {
    return std::to_integer<std::uint32_t>(b[at]) | (std::to_integer<std::uint32_t>(b[at + 1]) << 8) |
           (std::to_integer<std::uint32_t>(b[at + 2]) << 16) | (std::to_integer<std::uint32_t>(b[at + 3]) << 24);
}

std::size_t sector_count(std::uint32_t file_size, std::uint32_t sector) {
    return (std::size_t{file_size} + sector - 1) / sector;
}

// The sector size a compressed file's offset table was written for. The table's first offset is its own size in
// bytes, (sectors + `extra`) x 4, so it says how many sectors there are. That is the header's sector size in every
// archive of the reference client's own, but not in all: its enUS/backup-enUS.MPQ declares 16 KiB sectors and stores
// its files in 4 KiB ones (docs/formats/mpq.md "Sector size"). When the header's size does not fit the table, the one
// power of two from 512 bytes up that does is taken; when none does, the header's (and the table is then refused as
// damaged, or read as it says). Not the original's: what that client does with such a file is not known.
std::uint32_t table_sector_size(std::uint32_t table_bytes, std::uint32_t file_size, std::size_t extra,
                                std::uint32_t header_sector) {
    auto fits = [&](std::uint32_t sector) {
        return std::uint64_t{table_bytes} == (std::uint64_t{sector_count(file_size, sector)} + extra) * 4;
    };
    if (fits(header_sector)) return header_sector;
    for (std::uint32_t shift = 0; shift <= kMaxSectorShift; ++shift)
        if (fits(512u << shift)) return 512u << shift;
    return header_sector;
}

} // namespace

MpqArchive MpqArchive::open(const std::filesystem::path& path) {
    MpqArchive a;
    a.path_ = path;
    a.file_ = platform::MappedFile::open(path);
    a.load_tables();
    return a;
}

MpqArchive MpqArchive::from_memory(std::vector<std::byte> bytes) {
    MpqArchive a;
    a.memory_ = std::move(bytes);
    a.load_tables();
    return a;
}

void MpqArchive::load_tables() {
    try {
        read_header_and_tables();
    } catch (const MpqError& e) {
        // copy() and decompress() say what went wrong; the archive is named here.
        const std::string what = e.what();
        if (what.starts_with(where({}))) throw;
        throw MpqError(where({}) + what);
    }
}

std::size_t MpqArchive::storage_size() const { return file_.mapped() ? file_.size() : memory_.size(); }

std::vector<std::byte> MpqArchive::copy(std::uint64_t offset, std::uint64_t size) const {
    const std::uint64_t total = storage_size();
    if (offset > total || size > total - offset) throw MpqError("data past the end of the archive");
    std::vector<std::byte> out(static_cast<std::size_t>(size));
    if (size == 0) return out;
    if (file_.mapped())
        file_.read(static_cast<std::size_t>(offset), out); // copies through the fault guard (platform/mapped_file.h)
    else
        std::memcpy(out.data(), memory_.data() + offset, out.size());
    return out;
}

std::string MpqArchive::where(std::string_view name) const {
    std::string s = path_.empty() ? std::string("MPQ") : path_utf8(path_.filename());
    s += ": ";
    if (!name.empty()) {
        s += name;
        s += ": ";
    }
    return s;
}

std::vector<std::byte> MpqArchive::read_table(std::uint64_t position, std::uint64_t stored, std::size_t entries,
                                              std::uint32_t key, const char* what) const {
    const std::uint64_t expected = std::uint64_t{entries} * 16;
    if (stored == 0 || stored > expected) stored = expected;
    std::vector<std::byte> table = copy(header_offset_ + position, stored);
    mpq_decrypt(table, key);
    if (stored == expected) return table;
    // Version 4 may store a table compressed: decrypted first, then decompressed.
    if (!plausible_ratio(stored, expected, std::to_integer<std::uint8_t>(table[0])))
        throw MpqError(where({}) + what + ": implausible compression ratio");
    std::vector<std::byte> full(static_cast<std::size_t>(expected));
    try {
        decompress(table, full);
    } catch (const MpqError& e) {
        throw MpqError(where({}) + what + ": " + e.what());
    }
    return full;
}

void MpqArchive::read_header_and_tables() {
    const std::uint64_t total = storage_size();
    std::optional<std::uint64_t> found;
    for (std::uint64_t at = 0; !found && at + 32 <= total && at < kHeaderSearch; at += kHeaderAlign) {
        const auto head = copy(at, 16);
        const std::uint32_t magic = le32(head, 0);
        if (magic == kHeaderMagic) {
            found = at;
        } else if (magic == kUserDataMagic) {
            const std::uint64_t header = at + le32(head, 8);
            if (header + 32 <= total && le32(copy(header, 4), 0) == kHeaderMagic) found = header;
        }
    }
    if (!found) throw MpqError(where({}) + "no MPQ header");
    header_offset_ = *found;

    const auto bytes = copy(header_offset_, std::min<std::uint64_t>(208, total - header_offset_));
    ByteReader r(bytes);
    std::uint64_t hash_pos = 0, block_pos = 0, hiblock_pos = 0, het_pos = 0, bet_pos = 0;
    std::uint64_t hash_stored = 0, block_stored = 0, hiblock_stored = 0;
    std::size_t hash_count = 0, block_count = 0;
    std::uint16_t sector_shift = 0;
    try {
        r.skip(4);
        r.skip(4); // the header's size: the format version says which fields follow
        r.skip(4); // the archive's size (32-bit, unreliable past 4 GiB; the file's own size is used)
        format_version_ = r.le<std::uint16_t>();
        sector_shift = r.le<std::uint16_t>();
        hash_pos = r.le<std::uint32_t>();
        block_pos = r.le<std::uint32_t>();
        hash_count = r.le<std::uint32_t>();
        block_count = r.le<std::uint32_t>();
        if (format_version_ > 3) throw MpqError(where({}) + "format version " + std::to_string(format_version_ + 1) +
                                                " is not supported");
        if (format_version_ >= 1) {
            hiblock_pos = r.le<std::uint64_t>();
            hash_pos |= std::uint64_t{r.le<std::uint16_t>()} << 32;
            block_pos |= std::uint64_t{r.le<std::uint16_t>()} << 32;
        }
        if (format_version_ >= 2) {
            r.skip(8); // the archive's 64-bit size
            bet_pos = r.le<std::uint64_t>();
            het_pos = r.le<std::uint64_t>();
        }
        if (format_version_ >= 3) {
            hash_stored = r.le<std::uint64_t>();
            block_stored = r.le<std::uint64_t>();
            hiblock_stored = r.le<std::uint64_t>();
        }
    } catch (const std::out_of_range&) {
        throw MpqError(where({}) + "header cut short");
    }
    if (sector_shift > kMaxSectorShift) throw MpqError(where({}) + "sector size out of range");
    sector_size_ = 512u << sector_shift;
    if (hash_count == 0 || block_count == 0) {
        if (het_pos || bet_pos) throw MpqError(where({}) + "only HET/BET tables, which are not supported");
        throw MpqError(where({}) + "no hash or block table");
    }
    if (hash_count > kMaxTableEntries || block_count > kMaxTableEntries)
        throw MpqError(where({}) + "table size out of range");
    // A lookup wraps with a mask, as the original's does: a hash table is a power of two.
    if ((hash_count & (hash_count - 1)) != 0) throw MpqError(where({}) + "hash table size is not a power of two");

    // Both tables checked against the archive before either is read: a compressed one (version 4) is decompressed
    // into a buffer of its entries' size, up to 64 MiB each, which its stored bytes must be able to hold.
    for (const auto& [position, stored, entries, what] :
         {std::tuple{hash_pos, hash_stored, hash_count, "hash table"},
          std::tuple{block_pos, block_stored, block_count, "block table"}}) {
        const std::uint64_t expected = std::uint64_t{entries} * 16;
        const std::uint64_t in_file = (stored == 0 || stored > expected) ? expected : stored;
        if (header_offset_ + position > total || in_file > total - header_offset_ - position)
            throw MpqError(where({}) + what + ": past the end of the archive");
        if (in_file < expected && !plausible_ratio(in_file, expected))
            throw MpqError(where({}) + what + ": implausible compression ratio");
    }

    const auto hashes = read_table(hash_pos, hash_stored, hash_count, mpq_hash("(hash table)", MpqHash::FileKey),
                                   "hash table");
    const auto blocks = read_table(block_pos, block_stored, block_count, mpq_hash("(block table)", MpqHash::FileKey),
                                   "block table");
    std::vector<std::byte> hiblocks;
    if (hiblock_pos != 0) {
        const std::uint64_t expected = std::uint64_t{block_count} * 2;
        if (hiblock_stored != 0 && hiblock_stored < expected)
            throw MpqError(where({}) + "a compressed hi-block table, which is not supported");
        hiblocks = copy(header_offset_ + hiblock_pos, expected);
    }

    hashes_.resize(hash_count);
    for (std::size_t i = 0; i < hash_count; ++i) {
        ByteReader e{std::span(hashes).subspan(i * 16, 16)};
        HashEntry& h = hashes_[i];
        h.name_a = e.le<std::uint32_t>();
        h.name_b = e.le<std::uint32_t>();
        h.locale = e.le<std::uint16_t>();
        h.platform = e.le<std::uint16_t>();
        h.block = e.le<std::uint32_t>();
    }
    blocks_.resize(block_count);
    for (std::size_t i = 0; i < block_count; ++i) {
        ByteReader e{std::span(blocks).subspan(i * 16, 16)};
        Block& b = blocks_[i];
        b.offset = e.le<std::uint32_t>();
        b.packed_size = e.le<std::uint32_t>();
        b.file_size = e.le<std::uint32_t>();
        b.flags = e.le<std::uint32_t>();
        if (!hiblocks.empty()) {
            const std::uint64_t high = std::to_integer<std::uint64_t>(hiblocks[i * 2]) |
                                       (std::to_integer<std::uint64_t>(hiblocks[i * 2 + 1]) << 8);
            b.offset |= high << 32;
        }
    }
}

const MpqArchive::HashEntry* MpqArchive::find(std::string_view name) const {
    if (hashes_.empty()) return nullptr;
    const std::size_t mask = hashes_.size() - 1;
    const std::uint32_t a = mpq_hash(name, MpqHash::NameA), b = mpq_hash(name, MpqHash::NameB);
    std::size_t at = mpq_hash(name, MpqHash::TableOffset) & mask;
    const HashEntry* other_locale = nullptr;
    for (std::size_t n = 0; n < hashes_.size(); ++n, at = (at + 1) & mask) {
        const HashEntry& e = hashes_[at];
        if (e.block == kHashEmpty) break;
        if (e.block == kHashDeleted || e.name_a != a || e.name_b != b || e.block >= blocks_.size()) continue;
        if (e.locale == 0) return &e;
        if (!other_locale) other_locale = &e;
    }
    return other_locale;
}

MpqArchive::Entry MpqArchive::entry(std::string_view name) const {
    const HashEntry* e = find(name);
    if (!e) return Entry::Missing;
    const std::uint32_t flags = blocks_[e->block].flags;
    if (flags & kFileDeleteMarker) return Entry::Deleted;
    return (flags & kFileExists) ? Entry::Present : Entry::Missing;
}

std::optional<std::vector<std::byte>> MpqArchive::read(std::string_view name) const {
    const HashEntry* e = find(name);
    if (!e) return std::nullopt;
    const Block& block = blocks_[e->block];
    if ((block.flags & kFileDeleteMarker) || !(block.flags & kFileExists)) return std::nullopt;
    return read_block(block, name);
}

std::vector<std::byte> MpqArchive::read_block(const Block& block, std::string_view name) const {
    if (block.flags & kFilePatch) throw MpqError(where(name) + "an incremental patch file, which is not supported");
    if (block.flags & kFileImplode) throw MpqError(where(name) + "compressed with PKWARE implode, which is not supported");
    if (block.file_size > kMaxFileSize) throw MpqError(where(name) + "file size out of range");
    if (block.file_size == 0) return {};
    const std::uint64_t start = header_offset_ + block.offset;
    const bool compressed = (block.flags & kFileCompress) != 0;
    const bool encrypted = (block.flags & kFileEncrypted) != 0;
    // The key takes the block's offset from the header, low 32 bits, as stored.
    const std::uint32_t key =
        encrypted ? mpq_file_key(name, static_cast<std::uint32_t>(block.offset), block.file_size,
                                 (block.flags & kFileFixKey) != 0)
                  : 0;

    try {
        if (block.flags & kFileSingleUnit) {
            auto data = copy(start, block.packed_size);
            if (encrypted) mpq_decrypt(data, key);
            if (compressed && block.packed_size < block.file_size) {
                const auto mask = data.empty() ? std::optional<std::uint8_t>{} : std::to_integer<std::uint8_t>(data[0]);
                if (!plausible_ratio(block.packed_size, block.file_size, mask))
                    throw MpqError("implausible compression ratio");
                std::vector<std::byte> out(block.file_size);
                decompress(data, out);
                return out;
            }
            if (block.packed_size < block.file_size) throw MpqError("stored size smaller than the file");
            data.resize(block.file_size);
            return data;
        }

        std::uint32_t sector = sector_size_;
        std::size_t sectors = sector_count(block.file_size, sector);
        if (!compressed) {
            if (block.packed_size < block.file_size) throw MpqError("stored size smaller than the file");
            auto data = copy(start, block.file_size);
            if (encrypted)
                for (std::size_t i = 0; i < sectors; ++i) {
                    const std::size_t from = i * sector;
                    const std::size_t len = std::min<std::size_t>(sector, data.size() - from);
                    mpq_decrypt(std::span(data).subspan(from, len), key + static_cast<std::uint32_t>(i));
                }
            return data;
        }

        // Each sector grows the file only as it is read, but its stored bytes must still hold the file in all.
        if (!plausible_ratio(block.packed_size, block.file_size)) throw MpqError("implausible compression ratio");
        // The sector offset table: one offset per sector and the end, and one more with checksums (not checked).
        const std::size_t extra = (block.flags & kFileSectorCrc) ? 2 : 1;
        if (block.packed_size < 4) throw MpqError("sector table larger than the block");
        auto first = copy(start, 4);
        if (encrypted) mpq_decrypt(first, key - 1); // the cipher's first word depends on the key alone
        const std::uint32_t table_bytes = le32(first, 0);
        // The archives of a later client's Data folder (Mists of Pandaria's model.MPQ) write one word more than the
        // table needs, the end offset again, without the checksum flag. With the header's sectors that fits; it may
        // fit smaller ones too (two 16 KiB sectors' table is three 8 KiB sectors' size), so it is checked before
        // table_sector_size looks for another size. A table written for smaller sectors cannot end so: the repeated
        // word would close an empty sector.
        const std::size_t header_sectors = sector_count(block.file_size, sector);
        bool end_twice = false;
        if (extra == 1 && std::uint64_t{table_bytes} == (std::uint64_t{header_sectors} + 2) * 4 &&
            table_bytes <= block.packed_size) {
            auto words = copy(start, table_bytes);
            if (encrypted) mpq_decrypt(words, key - 1);
            end_twice = le32(words, header_sectors * 4) == le32(words, (header_sectors + 1) * 4);
        }
        if (!end_twice) sector = table_sector_size(table_bytes, block.file_size, extra, sector);
        sectors = sector_count(block.file_size, sector);
        const std::size_t entries = sectors + extra;
        if (std::uint64_t{entries} * 4 > block.packed_size) throw MpqError("sector table larger than the block");
        auto table = copy(start, std::uint64_t{entries} * 4);
        if (encrypted) mpq_decrypt(table, key - 1);
        std::vector<std::uint32_t> offsets(sectors + 1);
        for (std::size_t i = 0; i <= sectors; ++i) offsets[i] = le32(table, i * 4);
        for (std::size_t i = 0; i < sectors; ++i)
            if (offsets[i] > offsets[i + 1]) throw MpqError("sector table out of order");
        if (offsets[sectors] > block.packed_size) throw MpqError("sector past the end of the block");

        std::vector<std::byte> out;
        for (std::size_t i = 0; i < sectors; ++i) {
            const std::size_t want = std::min<std::size_t>(sector, block.file_size - i * sector);
            auto raw = copy(start + offsets[i], offsets[i + 1] - offsets[i]);
            if (encrypted) mpq_decrypt(raw, key + static_cast<std::uint32_t>(i));
            const std::size_t at = out.size();
            out.resize(at + want); // grows with the sectors read, never more than the block's bytes allow
            if (raw.size() < want)
                decompress(raw, std::span(out).subspan(at, want));
            else
                std::memcpy(out.data() + at, raw.data(), want);
        }
        return out;
    } catch (const MpqError& e) {
        throw MpqError(where(name) + e.what());
    }
}

std::vector<std::string> MpqArchive::listfile() const {
    std::vector<std::string> names;
    std::optional<std::vector<std::byte>> data;
    try {
        data = read("(listfile)");
    } catch (const MpqError&) {
        return names;
    }
    if (!data) return names;
    std::string current;
    auto flush = [&] {
        while (!current.empty() && (current.back() == ' ' || current.back() == '\t')) current.pop_back();
        if (!current.empty()) names.push_back(std::move(current));
        current.clear();
    };
    for (std::byte b : *data) {
        const char c = static_cast<char>(b);
        if (c == '\r' || c == '\n' || c == ';' || c == '\0')
            flush();
        else
            current += c;
    }
    flush();
    return names;
}

} // namespace hailstone::assets
