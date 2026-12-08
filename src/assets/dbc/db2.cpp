#include "assets/dbc/db2.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "core/byte_io.h"

namespace hailstone::assets {

namespace {

constexpr std::size_t kHeaderSize = 204;
constexpr std::size_t kSectionHeaderSize = 40;
constexpr std::size_t kStorageInfoSize = 24;
constexpr std::uint16_t kSparse = 0x1;

enum Storage : std::uint32_t { kInline = 0, kBits = 1, kCommon = 2, kPallet = 3, kPalletArray = 4, kSignedBits = 5 };

std::optional<Db2Table> fail(std::string* error, const std::string& why) {
    if (error) *error = "DB2: " + why;
    return std::nullopt;
}

struct Section {
    std::uint64_t key = 0;
    std::uint32_t offset = 0, records = 0, strings = 0, id_list = 0, relationships = 0, offset_map = 0, copies = 0;
};

} // namespace

std::uint32_t Db2Table::bits(const Row& row, std::uint32_t offset, std::uint32_t count) const {
    if (count == 0 || count > 32) return 0;
    const std::size_t base = std::size_t{row.record} * record_size_;
    const std::size_t first = offset / 8;
    if (std::size_t{offset} + count > std::size_t{record_size_} * 8) return 0;
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < 8 && first + i < record_size_; ++i)
        v |= std::uint64_t{std::to_integer<std::uint8_t>(records_[base + first + i])} << (8 * i);
    v >>= offset % 8;
    return static_cast<std::uint32_t>(count == 32 ? v : v & ((std::uint64_t{1} << count) - 1));
}

std::uint32_t Db2Table::elements(std::uint32_t field, std::uint32_t element_bits) const {
    if (field >= fields_.size() || element_bits == 0) return 0;
    const Field& f = fields_[field];
    if (f.storage == kInline) return f.size_bits / element_bits;
    if (f.storage == kPalletArray) return f.value3;
    return 1;
}

std::uint32_t Db2Table::u32(std::uint32_t row, std::uint32_t field, std::uint32_t index,
                            std::uint32_t element_bits) const {
    if (row >= rows_.size() || field >= fields_.size()) return 0;
    const Row& r = rows_[row];
    const Field& f = fields_[field];
    switch (f.storage) {
    case kInline:
        if (element_bits == 0 || element_bits > 32 || std::uint64_t{index + 1} * element_bits > f.size_bits) return 0;
        return bits(r, f.offset_bits + index * element_bits, element_bits);
    case kBits:
        return index == 0 ? bits(r, f.offset_bits, f.size_bits) : 0;
    case kSignedBits: {
        if (index != 0 || f.size_bits == 0 || f.size_bits > 32) return 0;
        const std::uint32_t v = bits(r, f.offset_bits, f.size_bits);
        if (f.size_bits == 32) return v;
        const std::uint32_t sign = std::uint32_t{1} << (f.size_bits - 1);
        return (v ^ sign) - sign; // sign-extended, wrapping as the unsigned value it is returned as
    }
    case kCommon: {
        if (index != 0) return 0;
        const auto it = f.common.find(r.data_id);
        return it == f.common.end() ? f.value1 : it->second;
    }
    case kPallet: {
        if (index != 0) return 0;
        const std::uint32_t at = bits(r, f.offset_bits, f.size_bits);
        return at < f.pallet.size() ? f.pallet[at] : 0;
    }
    case kPalletArray: {
        if (index >= f.value3) return 0;
        const std::uint64_t at = std::uint64_t{bits(r, f.offset_bits, f.size_bits)} * f.value3 + index;
        return at < f.pallet.size() ? f.pallet[static_cast<std::size_t>(at)] : 0;
    }
    default: return 0;
    }
}

float Db2Table::f32(std::uint32_t row, std::uint32_t field, std::uint32_t index) const {
    const std::uint32_t v = u32(row, field, index);
    float f = 0.0f;
    std::memcpy(&f, &v, sizeof f);
    return f;
}

std::string_view Db2Table::string(std::uint32_t row, std::uint32_t field, std::uint32_t index) const {
    if (row >= rows_.size() || field >= fields_.size() || fields_[field].storage != kInline) return {};
    const std::uint32_t value = u32(row, field, index);
    // The offset counts from where the field is stored, as if every section's records and then every section's
    // strings were one block.
    const std::uint64_t at = std::uint64_t{rows_[row].record} * record_size_ + fields_[field].offset_bits / 8 +
                             std::uint64_t{index} * 4 + value;
    const std::uint64_t records = records_.size();
    if (at < records || at - records >= strings_.size()) return {};
    const std::size_t start = static_cast<std::size_t>(at - records);
    const char* begin = strings_.data() + start;
    const void* nul = std::memchr(begin, 0, strings_.size() - start);
    const std::size_t length =
        nul ? static_cast<std::size_t>(static_cast<const char*>(nul) - begin) : strings_.size() - start;
    return {begin, length};
}

std::optional<std::uint32_t> Db2Table::row_of(std::uint32_t id) const {
    const auto it = by_id_.find(id);
    if (it == by_id_.end()) return std::nullopt;
    return it->second;
}

std::optional<Db2Table> read_db2(std::span<const std::byte> data, std::string* error) {
    try {
        if (data.size() < kHeaderSize) return fail(error, "header cut short");
        ByteReader r(data);
        if (std::memcmp(r.bytes(4).data(), "WDC5", 4) != 0) return fail(error, "not a WDC5 table");
        r.skip(4 + 128); // a version, then the build it was made for as text
        r.skip(4); // the rows (each section gives its own)
        const std::uint32_t field_count = r.le<std::uint32_t>();
        const std::uint32_t record_size = r.le<std::uint32_t>();
        r.skip(4 + 4); // the string block's size (each section gives its own), the table's hash
        const std::uint32_t layout_hash = r.le<std::uint32_t>();
        r.skip(4 + 4 + 4); // the lowest and highest ids, the locale
        const std::uint16_t flags = r.le<std::uint16_t>();
        const std::uint16_t id_index = r.le<std::uint16_t>();
        r.skip(4 + 4 + 4); // fields with the ones not stored, the bit-packed block's offset, lookup columns
        const std::uint32_t storage_size = r.le<std::uint32_t>();
        const std::uint32_t common_size = r.le<std::uint32_t>();
        const std::uint32_t pallet_size = r.le<std::uint32_t>();
        const std::uint32_t section_count = r.le<std::uint32_t>();
        if (flags & kSparse) return fail(error, "a sparse table (variable-size records), not read");
        if (storage_size / kStorageInfoSize != field_count || storage_size % kStorageInfoSize)
            return fail(error, "its field-storage block is not one record a field");
        if (record_size == 0) return fail(error, "records of no size");
        if (std::uint64_t{section_count} * kSectionHeaderSize > r.remaining())
            return fail(error, "section headers past the end");

        std::vector<Section> sections(section_count);
        for (Section& s : sections) {
            s.key = r.le<std::uint64_t>();
            s.offset = r.le<std::uint32_t>();
            s.records = r.le<std::uint32_t>();
            s.strings = r.le<std::uint32_t>();
            r.skip(4); // where variable-size records end (sparse only)
            s.id_list = r.le<std::uint32_t>();
            s.relationships = r.le<std::uint32_t>();
            s.offset_map = r.le<std::uint32_t>();
            s.copies = r.le<std::uint32_t>();
        }
        // Counts are checked against the bytes left before anything is made from them.
        if (std::uint64_t{field_count} * (4 + kStorageInfoSize) > r.remaining())
            return fail(error, "field records past the end");
        r.skip(std::size_t{field_count} * 4); // each field's size and position (the storage records say it again)

        Db2Table t;
        t.record_size_ = record_size;
        t.layout_hash_ = layout_hash;
        t.fields_.resize(field_count);
        for (auto& f : t.fields_) {
            f.offset_bits = r.le<std::uint16_t>();
            f.size_bits = r.le<std::uint16_t>();
            (void)r.le<std::uint32_t>(); // its block's size: taken below from each storage kind's own data
            f.storage = r.le<std::uint32_t>();
            f.value1 = r.le<std::uint32_t>();
            f.value2 = r.le<std::uint32_t>();
            f.value3 = r.le<std::uint32_t>();
            if (f.storage > kSignedBits) return fail(error, "a field stored a way not known (" +
                                                             std::to_string(f.storage) + ")");
            if (std::uint64_t{f.offset_bits} + f.size_bits > std::uint64_t{record_size} * 8)
                return fail(error, "a field past its record");
        }
        // Each field's block size again, in order, to cut the pallet and common blocks.
        {
            ByteReader sizes(data.subspan(kHeaderSize + std::size_t{section_count} * kSectionHeaderSize +
                                          std::size_t{field_count} * 4));
            const auto pallet = r.bytes(pallet_size);
            const auto common = r.bytes(common_size);
            std::size_t pallet_at = 0, common_at = 0;
            for (auto& f : t.fields_) {
                sizes.skip(4);
                const std::uint32_t size = sizes.le<std::uint32_t>();
                sizes.skip(16);
                if (f.storage == kPallet || f.storage == kPalletArray) {
                    if (size % 4 || pallet_at + size > pallet.size()) return fail(error, "a pallet past its block");
                    ByteReader p(pallet.subspan(pallet_at, size));
                    f.pallet.resize(size / 4);
                    for (auto& v : f.pallet) v = p.le<std::uint32_t>();
                    pallet_at += size;
                } else if (f.storage == kCommon) {
                    if (size % 8 || common_at + size > common.size())
                        return fail(error, "common values past their block");
                    ByteReader c(common.subspan(common_at, size));
                    for (std::uint32_t i = 0; i < size / 8; ++i) {
                        const std::uint32_t id = c.le<std::uint32_t>();
                        f.common[id] = c.le<std::uint32_t>();
                    }
                    common_at += size;
                }
            }
        }

        std::uint64_t total_records = 0, total_strings = 0;
        for (const Section& s : sections) {
            total_records += std::uint64_t{s.records} * record_size;
            total_strings += s.strings;
        }
        if (total_records + total_strings > data.size()) return fail(error, "records past the end");
        t.records_.reserve(static_cast<std::size_t>(total_records));
        t.strings_.reserve(static_cast<std::size_t>(total_strings));
        std::uint32_t record_base = 0;
        for (const Section& s : sections) {
            ByteReader sr(data);
            sr.seek(s.offset);
            const auto records = sr.bytes(std::size_t{s.records} * record_size);
            const auto strings = sr.bytes(s.strings);
            t.records_.insert(t.records_.end(), records.begin(), records.end());
            for (const std::byte b : strings) t.strings_.push_back(static_cast<char>(b));
            // A section encrypted with a key not known comes zero-filled: its rows are left out.
            const bool zero =
                std::all_of(records.begin(), records.end(), [](std::byte b) { return b == std::byte{0}; });
            if (s.key != 0 && zero) {
                t.left_out_ += s.records;
                record_base += s.records;
                continue;
            }
            if (s.id_list && s.id_list != std::uint64_t{s.records} * 4)
                return fail(error, "an id list not one id a record");
            std::vector<std::uint32_t> ids(s.records);
            if (s.id_list) {
                for (auto& id : ids) id = sr.le<std::uint32_t>();
            }
            if (std::uint64_t{s.copies} * 8 > sr.remaining()) return fail(error, "a copy table past the end");
            std::vector<std::pair<std::uint32_t, std::uint32_t>> copies(s.copies);
            for (auto& [to, from] : copies) {
                to = sr.le<std::uint32_t>();
                from = sr.le<std::uint32_t>();
            }
            sr.skip(std::size_t{s.offset_map} * 6); // offsets of sparse records
            std::vector<std::uint32_t> parents(s.records, 0);
            if (s.relationships) {
                const std::uint32_t entries = sr.le<std::uint32_t>();
                sr.skip(8); // the lowest and highest parent ids
                for (std::uint32_t i = 0; i < entries; ++i) {
                    const std::uint32_t parent = sr.le<std::uint32_t>();
                    const std::uint32_t index = sr.le<std::uint32_t>();
                    if (index < parents.size()) parents[index] = parent;
                }
            }
            const std::size_t first_row = t.rows_.size();
            for (std::uint32_t i = 0; i < s.records; ++i) {
                Db2Table::Row row;
                row.record = record_base + i;
                row.parent = parents[i];
                t.rows_.push_back(row);
            }
            for (std::uint32_t i = 0; i < s.records; ++i) {
                Db2Table::Row& row = t.rows_[first_row + i];
                if (s.id_list) row.id = ids[i];
                else if (id_index < field_count) row.id = t.u32(static_cast<std::uint32_t>(first_row + i), id_index);
                row.data_id = row.id;
            }
            for (std::size_t i = first_row; i < t.rows_.size(); ++i)
                t.by_id_[t.rows_[i].id] = static_cast<std::uint32_t>(i);
            for (const auto& [to, from] : copies) {
                const auto source = t.by_id_.find(from);
                if (source == t.by_id_.end()) continue;
                Db2Table::Row copy = t.rows_[source->second];
                copy.id = to;
                t.rows_.push_back(copy);
                t.by_id_[to] = static_cast<std::uint32_t>(t.rows_.size() - 1);
            }
            record_base += s.records;
        }
        return t;
    } catch (const std::out_of_range&) {
        return fail(error, "a block past the end of the file");
    }
}

} // namespace hailstone::assets
