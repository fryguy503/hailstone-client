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
    if (std::memcmp(r.bytes(4).data(), "WDBC", 4) != 0) return fail(error, "not a DBC table (no WDBC)");
    DbcTable t;
    t.rows_ = r.le<std::uint32_t>();
    t.fields_ = r.le<std::uint32_t>();
    t.record_size_ = r.le<std::uint32_t>();
    const std::uint32_t string_size = r.le<std::uint32_t>();
    if (std::uint64_t{t.fields_} * 4 > t.record_size_) return fail(error, "DBC records smaller than their fields");
    const std::uint64_t records = std::uint64_t{t.rows_} * t.record_size_;
    if (kHeaderSize + records + string_size != data.size()) return fail(error, "DBC sizes do not match the file");
    const auto body = data.subspan(kHeaderSize);
    t.records_.assign(body.begin(), body.begin() + static_cast<std::ptrdiff_t>(records));
    t.strings_.resize(string_size);
    if (string_size) std::memcpy(t.strings_.data(), body.data() + records, string_size);
    if (t.fields_ > 0)
        for (std::uint32_t row = 0; row < t.rows_; ++row) t.by_id_[t.i32(row, 0)] = row;
    return t;
}

} // namespace hailstone::assets
