#include "assets/mpq/mpq_writer.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <unordered_set>

#include <zlib.h>

#include "assets/mpq/mpq_crypt.h"
#include "core/byte_io.h"

namespace hailstone::assets {

namespace {

constexpr std::uint32_t kHeaderSize = 32;
constexpr std::uint16_t kSectorShift = 3; // 512 << 3: 4,096-byte sectors, as the reference client's archives
constexpr std::uint32_t kSectorSize = 512u << kSectorShift;
constexpr std::uint32_t kCompressed = 0x00000200;
constexpr std::uint32_t kExists = 0x80000000;
constexpr std::uint8_t kZlib = 0x02;

std::string key_of(const std::string& name) {
    std::string out = name;
    for (char& c : out) {
        if (c == '/') c = '\\';
        else if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return out;
}

// A sector as stored: zlib's, after its compression byte, when that is smaller than the sector; else as it is.
std::vector<std::byte> pack_sector(std::span<const std::byte> sector) {
    uLongf size = compressBound(static_cast<uLong>(sector.size()));
    std::vector<std::byte> out(1 + size);
    out[0] = std::byte{kZlib};
    if (compress2(reinterpret_cast<Bytef*>(out.data() + 1), &size, reinterpret_cast<const Bytef*>(sector.data()),
                  static_cast<uLong>(sector.size()), Z_BEST_COMPRESSION) == Z_OK &&
        1 + size < sector.size()) {
        out.resize(1 + size);
        return out;
    }
    return {sector.begin(), sector.end()};
}

} // namespace

std::vector<std::byte> write_mpq(const std::vector<MpqFileToWrite>& given) {
    std::vector<const MpqFileToWrite*> files;
    std::unordered_set<std::string> seen;
    for (const MpqFileToWrite& f : given)
        if (seen.insert(key_of(f.name)).second) files.push_back(&f);
    std::string list;
    for (const MpqFileToWrite* f : files) list += f->name + "\r\n";
    MpqFileToWrite listfile{"(listfile)", {}};
    listfile.data.resize(list.size());
    std::transform(list.begin(), list.end(), listfile.data.begin(), [](char c) { return static_cast<std::byte>(c); });
    files.push_back(&listfile);

    struct Block {
        std::uint64_t offset = 0;
        std::uint32_t packed = 0, size = 0;
    };
    std::vector<Block> blocks;
    std::vector<std::byte> body;
    for (const MpqFileToWrite* f : files) {
        Block b;
        b.offset = kHeaderSize + body.size();
        if (f->data.size() > 0xffffffffu) throw std::runtime_error("MPQ: " + f->name + " is past 4 GiB");
        b.size = static_cast<std::uint32_t>(f->data.size());
        const std::size_t count = (f->data.size() + kSectorSize - 1) / kSectorSize;
        std::vector<std::vector<std::byte>> sectors;
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t at = i * kSectorSize;
            const std::size_t length = std::min<std::size_t>(kSectorSize, f->data.size() - at);
            sectors.push_back(pack_sector(std::span<const std::byte>(f->data).subspan(at, length)));
        }
        // The sector offsets (from the file's start), one more than the sectors, then the sectors.
        ByteWriter table;
        auto at = static_cast<std::uint64_t>((count + 1) * 4);
        for (const auto& s : sectors) {
            table.le(static_cast<std::uint32_t>(at));
            at += s.size();
        }
        table.le(static_cast<std::uint32_t>(at));
        const auto offsets = table.take();
        body.insert(body.end(), offsets.begin(), offsets.end());
        for (const auto& s : sectors) body.insert(body.end(), s.begin(), s.end());
        b.packed = static_cast<std::uint32_t>(at);
        blocks.push_back(b);
        if (kHeaderSize + body.size() > 0xffffffffu) throw std::runtime_error("MPQ: the archive would pass 4 GiB");
    }

    // The hash table: a power of two at least twice the files (each name at its slot or the next free one).
    std::uint32_t hash_size = 16;
    while (hash_size < files.size() * 2) hash_size *= 2;
    struct Slot {
        std::uint32_t a = 0xffffffffu, b = 0xffffffffu;
        std::uint32_t block = 0xffffffffu;
    };
    std::vector<Slot> slots(hash_size);
    for (std::uint32_t i = 0; i < files.size(); ++i) {
        std::uint32_t at = mpq_hash(files[i]->name, MpqHash::TableOffset) & (hash_size - 1);
        while (slots[at].block != 0xffffffffu) at = (at + 1) & (hash_size - 1);
        slots[at] = {mpq_hash(files[i]->name, MpqHash::NameA), mpq_hash(files[i]->name, MpqHash::NameB), i};
    }
    ByteWriter hash;
    for (const Slot& s : slots) {
        hash.le(s.a);
        hash.le(s.b);
        hash.le<std::uint16_t>(0); // locale: neutral
        hash.le<std::uint16_t>(0); // platform
        hash.le(s.block);
    }
    std::vector<std::byte> hash_table = hash.take();
    mpq_encrypt(hash_table, mpq_hash("(hash table)", MpqHash::FileKey));
    ByteWriter block;
    for (const Block& b : blocks) {
        block.le(static_cast<std::uint32_t>(b.offset));
        block.le(b.packed);
        block.le(b.size);
        block.le(kExists | kCompressed);
    }
    std::vector<std::byte> block_table = block.take();
    mpq_encrypt(block_table, mpq_hash("(block table)", MpqHash::FileKey));

    const std::uint64_t hash_at = kHeaderSize + body.size();
    const std::uint64_t block_at = hash_at + hash_table.size();
    const std::uint64_t size = block_at + block_table.size();
    if (size > 0xffffffffu) throw std::runtime_error("MPQ: the archive would pass 4 GiB");
    ByteWriter w;
    w.le<std::uint32_t>(0x1A51504D); // "MPQ\x1a"
    w.le(kHeaderSize);
    w.le(static_cast<std::uint32_t>(size));
    w.le<std::uint16_t>(0); // format version 1 (0 in the header)
    w.le(kSectorShift);
    w.le(static_cast<std::uint32_t>(hash_at));
    w.le(static_cast<std::uint32_t>(block_at));
    w.le(hash_size);
    w.le(static_cast<std::uint32_t>(blocks.size()));
    w.bytes(body);
    w.bytes(hash_table);
    w.bytes(block_table);
    return w.take();
}

} // namespace hailstone::assets
