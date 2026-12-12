#pragma once

// DB2 tables with their columns named (docs/formats/dbc.md "DB2 tables (WDC5)"): a table's file says how each field is
// stored, not what it means. The columns come from WoWDBDefs' definitions (github.com/wowdev/WoWDBDefs, CC BY-SA 4.0):
// .dbd files and its manifest.json, shipped unchanged in m2/db2/dbdef/ beside the binary with their licence, and read
// here at run time (THIRD_PARTY.md); none of them is compiled in. A .dbd file holds a table's layouts, each for the
// layout hashes its LAYOUT line lists; manifest.json gives each table's DB2 file by number.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "assets/dbc/db2.h"

namespace hailstone::assets {

class MpqArchiveSet;

// A column of a table's layout, as a .dbd entry gives it ("$noninline,id$ID<32>", "ModelResourcesID<u32>[2]").
struct Db2Column {
    std::string name;
    bool id = false;        // the row's id
    bool noninline = false; // not a field of the file: the id list's id, or the relationship block's parent
    bool relation = false;  // the row's parent id
    std::uint32_t bits = 32; // an element's size in bits (8, 16, 32 or 64; a float or string: 32)
    bool is_signed = true;  // <u8>: unsigned
    std::uint32_t array = 1;
    std::int32_t field = -1; // the file's field (noninline: -1)
};

struct Db2Layout {
    std::vector<Db2Column> columns;
    const Db2Column* column(std::string_view name) const;
};

// The layout of a .dbd file's text whose LAYOUT line lists `layout_hash`; nullopt (with `error`) when none does or an
// entry does not read.
std::optional<Db2Layout> parse_dbd(std::string_view text, std::uint32_t layout_hash, std::string* error = nullptr);

// manifest.json's DB2 file number for `table` (its "tableName" and "db2FileDataID"), or nullopt.
std::optional<std::uint32_t> db2_manifest_file_id(std::string_view manifest, std::string_view table);

// The shipped definitions: m2/db2/dbdef/ beside the binary, or above it (the m2 tools in the client's tools/ folder),
// or, for a tool in a build folder beside the client's dev tree, hailstone/m2/db2/dbdef/; empty when none is there.
std::filesystem::path shipped_db2_definitions();

// A DB2 table with its layout: its columns by name.
class Db2NamedTable {
public:
    // Reads `table` (CreatureDisplayInfo ...) from `archives`: DBFilesClient\<table>.db2 by name, else by the number
    // manifest.json gives it, with `definitions`' <table>.dbd layout for the file's layout hash. nullopt with `error`
    // when the file, its definition or its layout is missing, or it does not read.
    static std::optional<Db2NamedTable> read(const MpqArchiveSet& archives, std::string_view table,
                                             const std::filesystem::path& definitions, std::string* error = nullptr);
    static std::optional<Db2NamedTable> from(Db2Table table, Db2Layout layout) {
        return Db2NamedTable(std::move(table), std::move(layout));
    }

    // Moved, not copied: the columns handed out point into its layout.
    Db2NamedTable(Db2NamedTable&&) = default;
    Db2NamedTable& operator=(Db2NamedTable&&) = default;
    Db2NamedTable(const Db2NamedTable&) = delete;
    Db2NamedTable& operator=(const Db2NamedTable&) = delete;

    const Db2Table& table() const { return table_; }
    std::uint32_t rows() const { return table_.rows(); }
    std::uint32_t id(std::uint32_t row) const { return table_.id(row); }
    std::optional<std::uint32_t> row_of(std::uint32_t id) const { return table_.row_of(id); }
    // The column named `name`, or null when the layout has none (a newer or older build without it).
    const Db2Column* column(std::string_view name) const { return layout_.column(name); }

    // A column's element of a row; 0 (or empty) for a null column. An id column is the row's id, a relation column
    // its parent, inline or not.
    std::uint32_t u32(std::uint32_t row, const Db2Column* c, std::uint32_t index = 0) const;
    std::int32_t i32(std::uint32_t row, const Db2Column* c, std::uint32_t index = 0) const;
    float f32(std::uint32_t row, const Db2Column* c, std::uint32_t index = 0) const;
    std::string_view string(std::uint32_t row, const Db2Column* c, std::uint32_t index = 0) const;

    // Indexes the rows by `c`'s value (a relation column, or any other), for rows_with. Not safe while another thread
    // reads the table: index once, after reading it.
    void index_by(const Db2Column* c);
    // The rows whose `c` is `value`, in row order; none for a column not indexed (index_by).
    const std::vector<std::uint32_t>& rows_with(const Db2Column* c, std::uint32_t value) const;

private:
    Db2NamedTable(Db2Table table, Db2Layout layout) : table_(std::move(table)), layout_(std::move(layout)) {}
    Db2Table table_;
    Db2Layout layout_;
    std::unordered_map<const Db2Column*, std::unordered_map<std::uint32_t, std::vector<std::uint32_t>>> index_;
};

} // namespace hailstone::assets
