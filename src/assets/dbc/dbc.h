#pragma once

// DBC tables (docs/formats/dbc.md), for the M2 extension: the reference client's data tables in its archives
// (DBFilesClient\*.dbc), read-only. A table is rows of fixed-size records of 4-byte fields, then a block of
// strings the string fields point into:
//   "WDBC", rows (u32), fields (u32), record size (u32), string block size (u32); the records; the strings.
// Each field is read as the caller says (a whole number, a float, or a string's offset), as the client's own
// table classes read them (WowClientDB_Common<T>::Load: one file, whole, from the first archive
// that has it).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace hailstone::assets {

class DbcTable {
public:
    std::uint32_t rows() const { return rows_; }
    std::uint32_t fields() const { return fields_; }
    // A field of a row: 0 (or an empty string) past the table or the record.
    std::uint32_t u32(std::uint32_t row, std::uint32_t field) const;
    std::int32_t i32(std::uint32_t row, std::uint32_t field) const { return static_cast<std::int32_t>(u32(row, field)); }
    float f32(std::uint32_t row, std::uint32_t field) const;
    // The string a field points to, to its NUL or the block's end; empty when the offset is past the block.
    std::string_view string(std::uint32_t row, std::uint32_t field) const;
    // The row whose first field (the id, as every table the client keys by id has) is `id`, or nullopt. The last
    // row of an id given twice.
    std::optional<std::uint32_t> row_of(std::int32_t id) const;

private:
    friend std::optional<DbcTable> read_dbc(std::span<const std::byte> data, std::string* error);
    std::vector<std::byte> records_;
    std::vector<char> strings_;
    std::uint32_t rows_ = 0, fields_ = 0, record_size_ = 0;
    std::unordered_map<std::int32_t, std::uint32_t> by_id_;
};

// A table from a .dbc file's bytes; nullopt (with `error`) for one that is not "WDBC", whose records are smaller
// than their fields, or whose sizes do not match the file's.
std::optional<DbcTable> read_dbc(std::span<const std::byte> data, std::string* error = nullptr);

// Makes a .dbc file (m2cache): rows of `fields` 4-byte fields, each 0 until set, and the strings they point to, each
// stored once.
class DbcWriter {
public:
    explicit DbcWriter(std::uint32_t fields) : fields_(fields) {}
    // A new row, all 0; returns its index.
    std::uint32_t add_row();
    void set_u32(std::uint32_t row, std::uint32_t field, std::uint32_t value);
    void set_i32(std::uint32_t row, std::uint32_t field, std::int32_t value) {
        set_u32(row, field, static_cast<std::uint32_t>(value));
    }
    void set_f32(std::uint32_t row, std::uint32_t field, float value);
    // An empty string is offset 0, the block's leading NUL, as the reference client's tables keep it.
    void set_string(std::uint32_t row, std::uint32_t field, std::string_view value);
    std::uint32_t rows() const { return static_cast<std::uint32_t>(rows_.size()); }
    std::vector<std::byte> bytes() const;

private:
    std::uint32_t fields_;
    std::vector<std::vector<std::uint32_t>> rows_;
    std::string strings_ = std::string(1, '\0');
    std::unordered_map<std::string, std::uint32_t> string_at_;
};

} // namespace hailstone::assets
