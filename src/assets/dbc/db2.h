#pragma once

// DB2 tables of the WDC5 kind (docs/formats/dbc.md "DB2 tables (WDC5)"), for the M2 extension: a newer client's data
// tables (DBFilesClient\*.db2, in a CASC install by number), read-only. Unlike a DBC table, a field is not 4 bytes: it
// is stored as the table's field-storage records say, either in the record itself (inline: one or more elements, a
// string's offset, or bits at a bit offset, signed or not) or in a block beside the records (a pallet of values the
// record's bits index, an array of them, or a default value with exceptions by row id). The rows' ids come from an id
// list or from one of their fields; a copy table adds rows that are other rows under new ids; a relationship block
// gives a row's parent id. The file says how each field is stored, not what it means: the caller knows its columns.
//
// Not read: sparse tables (variable-size records, header flag 0x1), refused with the reason. A section encrypted with a
// key not known (its key's hash not 0, its bytes zero as CascLib gives them) is left out: its rows are not there.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace hailstone::assets {

class Db2Table {
public:
    std::uint32_t rows() const { return static_cast<std::uint32_t>(rows_.size()); }
    std::uint32_t fields() const { return static_cast<std::uint32_t>(fields_.size()); }
    // The hash of the table's columns; changes when the table's layout does (a build's columns are checked by it).
    std::uint32_t layout_hash() const { return layout_hash_; }
    // Rows of sections left out (encrypted with a key not known).
    std::uint32_t rows_left_out() const { return left_out_; }

    std::uint32_t id(std::uint32_t row) const { return row < rows_.size() ? rows_[row].id : 0; }
    // The row's parent id (the relationship block's foreign key), 0 when it has none.
    std::uint32_t parent(std::uint32_t row) const { return row < rows_.size() ? rows_[row].parent : 0; }
    // How a field is stored, for looking inside a table: its bits in the record, and its kind (0 inline, 1 bits,
    // 2 a default with exceptions, 3 a pallet index, 4 a pallet array index, 5 signed bits).
    struct Storage {
        std::uint32_t offset_bits = 0, size_bits = 0, kind = 0;
    };
    Storage storage(std::uint32_t field) const {
        if (field >= fields_.size()) return {};
        return {fields_[field].offset_bits, fields_[field].size_bits, fields_[field].storage};
    }
    // How many elements a field has: an inline field's bits over `element_bits`, a pallet array's count, else 1.
    std::uint32_t elements(std::uint32_t field, std::uint32_t element_bits = 32) const;

    // Element `index` of a field of a row, `element_bits` wide when the field is inline (an array of bytes: 8). 0 past
    // the table, the field or its elements.
    std::uint32_t u32(std::uint32_t row, std::uint32_t field, std::uint32_t index = 0,
                      std::uint32_t element_bits = 32) const;
    std::int32_t i32(std::uint32_t row, std::uint32_t field, std::uint32_t index = 0) const {
        return static_cast<std::int32_t>(u32(row, field, index));
    }
    float f32(std::uint32_t row, std::uint32_t field, std::uint32_t index = 0) const;
    // An inline string field's string (its value is the offset from where the field is stored); empty when the
    // offset is past the strings.
    std::string_view string(std::uint32_t row, std::uint32_t field, std::uint32_t index = 0) const;

    // The row of id `id`, or nullopt. The last row of an id given twice.
    std::optional<std::uint32_t> row_of(std::uint32_t id) const;

private:
    friend std::optional<Db2Table> read_db2(std::span<const std::byte> data, std::string* error);
    struct Field {
        std::uint32_t offset_bits = 0, size_bits = 0, storage = 0;
        std::uint32_t value1 = 0, value2 = 0, value3 = 0; // by storage: the default value; the array's count
        std::vector<std::uint32_t> pallet;
        std::unordered_map<std::uint32_t, std::uint32_t> common; // row id -> value
    };
    struct Row {
        std::uint32_t id = 0, parent = 0;
        std::uint32_t record = 0;  // which record (all sections' records counted together)
        std::uint32_t data_id = 0; // the id its common values are kept under (a copied row's: its source's)
    };
    std::uint32_t bits(const Row& row, std::uint32_t offset, std::uint32_t count) const;
    std::vector<std::byte> records_; // every section's records, one after another
    std::vector<char> strings_;      // every section's strings, one after another
    std::uint32_t record_size_ = 0, layout_hash_ = 0, left_out_ = 0;
    std::vector<Field> fields_;
    std::vector<Row> rows_;
    std::unordered_map<std::uint32_t, std::uint32_t> by_id_;
};

// A table from a .db2 file's bytes; nullopt (with `error`) for one that is not WDC5, is sparse, or whose blocks do not
// fit the file.
std::optional<Db2Table> read_db2(std::span<const std::byte> data, std::string* error = nullptr);

} // namespace hailstone::assets
