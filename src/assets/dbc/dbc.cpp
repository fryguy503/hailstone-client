#include "assets/dbc/dbc.h"

#include <cstring>

#include "core/byte_io.h"

namespace hailstone::assets {

namespace {

constexpr std::size_t kHeaderSize = 20;

std::optional<DbcTable> fail(std::string* error, const char* why) {
    if (error) *error = why;
    return std::nullopt;
}

} // namespace

std::uint32_t DbcTable::u32(std::uint32_t row, std::uint32_t field) const {
    if (row >= rows_ || field >= fields_ || std::size_t{field} * 4 + 4 > record_size_) return 0;
    ByteReader r(std::span<const std::byte>(records_).subspan(std::size_t{row} * record_size_ + std::size_t{field} * 4,
                                                                4));
    return r.le<std::uint32_t>();
}

float DbcTable::f32(std::uint32_t row, std::uint32_t field) const {
    if (row >= rows_ || field >= fields_ || std::size_t{field} * 4 + 4 > record_size_) return 0.0f;
    ByteReader r(std::span<const std::byte>(records_).subspan(std::size_t{row} * record_size_ + std::size_t{field} * 4,
                                                                4));
    return r.f32();
}

std::string_view DbcTable::string(std::uint32_t row, std::uint32_t field) const {
    const std::uint32_t at = u32(row, field);
    if (at >= strings_.size()) return {};
    const char* begin = strings_.data() + at;
    const void* nul = std::memchr(begin, 0, strings_.size() - at);
    const std::size_t length = nul ? static_cast<std::size_t>(static_cast<const char*>(nul) - begin)
                                   : strings_.size() - at;
    return {begin, length};
}

std::optional<std::uint32_t> DbcTable::row_of(std::int32_t id) const {
    const auto it = by_id_.find(id);
    if (it == by_id_.end()) return std::nullopt;
    return it->second;
}

std::optional<DbcTable> read_dbc(std::span<const std::byte> data, std::string* error) {
    if (data.size() < kHeaderSize) return fail(error, "DBC header cut short");
    ByteReader r(data);
    const auto magic = r.bytes(4);
    const bool wdb2 = std::memcmp(magic.data(), "WDB2", 4) == 0;
    if (!wdb2 && std::memcmp(magic.data(), "WDBC", 4) != 0) return fail(error, "not a DBC table (no WDBC or WDB2)");
    DbcTable t;
    t.rows_ = r.le<std::uint32_t>();
    t.fields_ = r.le<std::uint32_t>();
    t.record_size_ = r.le<std::uint32_t>();
    const std::uint32_t string_size = r.le<std::uint32_t>();
    std::uint64_t header = kHeaderSize;
    if (wdb2) {
        // Cataclysm's and Mists of Pandaria's .db2 (docs/formats/dbc.md "WDB2"): the table's hash and build, then
        // from build 12881 on the time it was written, its lowest and highest id, its locale and the size of a
        // table of copied rows; a highest id other than 0 puts an index of the ids (4 bytes each) and of the
        // strings' lengths (2 bytes each) before the records.
        if (data.size() < kHeaderSize + 8) return fail(error, "DB2 header cut short");
        r.skip(4); // the table's hash
        const std::uint32_t build = r.le<std::uint32_t>();
        header += 8;
        if (build > 12880) {
            if (data.size() < header + 20) return fail(error, "DB2 header cut short");
            r.skip(4); // when it was written
            const std::uint32_t min_id = r.le<std::uint32_t>();
            const std::uint32_t max_id = r.le<std::uint32_t>();
            r.skip(4); // its locale
            const std::uint32_t copies = r.le<std::uint32_t>();
            header += 20;
            if (copies != 0) return fail(error, "DB2 with copied rows");
            if (max_id != 0) {
                if (max_id < min_id) return fail(error, "DB2 ids out of order");
                header += (std::uint64_t{max_id} - min_id + 1) * 6;
            }
        }
    }
    if (std::uint64_t{t.fields_} * 4 > t.record_size_) return fail(error, "DBC records smaller than their fields");
    const std::uint64_t records = std::uint64_t{t.rows_} * t.record_size_;
    if (header + records + string_size != data.size()) return fail(error, "DBC sizes do not match the file");
    const auto body = data.subspan(static_cast<std::size_t>(header));
    t.records_.assign(body.begin(), body.begin() + static_cast<std::ptrdiff_t>(records));
    t.strings_.resize(string_size);
    if (string_size) std::memcpy(t.strings_.data(), body.data() + records, string_size);
    if (t.fields_ > 0)
        for (std::uint32_t row = 0; row < t.rows_; ++row) t.by_id_[t.i32(row, 0)] = row;
    return t;
}

std::uint32_t DbcWriter::add_row() {
    rows_.emplace_back(fields_, 0u);
    return static_cast<std::uint32_t>(rows_.size() - 1);
}

void DbcWriter::set_u32(std::uint32_t row, std::uint32_t field, std::uint32_t value) {
    if (row < rows_.size() && field < fields_) rows_[row][field] = value;
}

void DbcWriter::set_f32(std::uint32_t row, std::uint32_t field, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    set_u32(row, field, bits);
}

void DbcWriter::set_string(std::uint32_t row, std::uint32_t field, std::string_view value) {
    if (value.empty()) {
        set_u32(row, field, 0);
        return;
    }
    const std::string key(value);
    auto it = string_at_.find(key);
    if (it == string_at_.end()) {
        it = string_at_.emplace(key, static_cast<std::uint32_t>(strings_.size())).first;
        strings_ += key;
        strings_ += '\0';
    }
    set_u32(row, field, it->second);
}

std::vector<std::byte> DbcWriter::bytes() const {
    ByteWriter w;
    w.bytes(std::as_bytes(std::span<const char>("WDBC", 4)));
    w.le(static_cast<std::uint32_t>(rows_.size()));
    w.le(fields_);
    w.le(fields_ * 4);
    w.le(static_cast<std::uint32_t>(strings_.size()));
    for (const auto& r : rows_)
        for (const std::uint32_t v : r) w.le(v);
    w.bytes(std::as_bytes(std::span<const char>(strings_.data(), strings_.size())));
    return w.take();
}

} // namespace hailstone::assets
