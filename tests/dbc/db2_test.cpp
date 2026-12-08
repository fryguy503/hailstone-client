// DB2 tables of the WDC5 kind (assets/dbc/db2.h, docs/formats/dbc.md "DB2 tables (WDC5)"): each way a field is stored,
// ids from a field or a list, copy tables, parents, strings across sections, encrypted sections left out, and the
// tables that are refused. With HAILSTONE_CASC_DIR, a real install's tables.

#include <doctest/doctest.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "assets/dbc/db2.h"
#include "assets/file_ids.h"
#include "assets/mpq/mpq_archive_set.h"
#include "dbc/db2_writer.h"

using namespace hailstone;
using namespace hailstone::assets;
using namespace hailstone::test;

namespace {

constexpr std::uint32_t kRecordSize = 12;

std::uint32_t float_bits(float f) {
    std::uint32_t v = 0;
    std::memcpy(&v, &f, sizeof v);
    return v;
}

// Fields: 0 the id (inline), 1 seven bits, 2 five signed bits, 3 a pallet index, 4 a pallet array index (two each),
// 5 a default with exceptions, 6 an inline string offset or float.
std::vector<Db2TestField> test_fields() {
    std::vector<Db2TestField> f(7);
    f[0] = {0, 32, 0};
    f[1] = {32, 7, 1, 32, 7};
    f[2] = {39, 5, 5, 39, 5};
    f[3] = {44, 3, 3, 44, 3, 0, {100, 200, 300, 400}};
    f[4] = {47, 2, 4, 47, 2, 2, {1, 2, 3, 4, 5, 6}};
    f[5] = {49, 0, 2, 9};
    f[5].common = {{11, 77}};
    f[6] = {64, 32, 0};
    return f;
}

// A record: its id, the bits, the signed bits, the pallet index, the pallet array index, the last field's value.
std::vector<std::byte> record(std::uint32_t id, std::uint32_t seven, std::int32_t signed5, std::uint32_t pallet,
                              std::uint32_t array, std::uint32_t last) {
    std::vector<std::byte> r(kRecordSize);
    put_bits(r, 0, 32, id);
    put_bits(r, 32, 7, seven);
    put_bits(r, 39, 5, static_cast<std::uint32_t>(signed5) & 0x1f);
    put_bits(r, 44, 3, pallet);
    put_bits(r, 47, 2, array);
    put_bits(r, 64, 32, last);
    return r;
}

void append(std::vector<std::byte>& to, const std::vector<std::byte>& from) {
    to.insert(to.end(), from.begin(), from.end());
}

} // namespace

TEST_CASE("DB2: each way a field is stored, ids, copies, parents, strings across sections, encrypted sections") {
    // Four records in all (two sections that read, one encrypted). A string field's value counts from where the
    // field is: record r's field 6 is at r * 12 + 8, and the strings start after all 4 records (48 bytes).
    auto offset_to = [](std::uint32_t record_index, std::uint32_t string_at) {
        return 4 * kRecordSize + string_at - (record_index * kRecordSize + 8);
    };
    Db2TestSection one;
    append(one.records, record(10, 99, -3, 2, 1, offset_to(0, 0)));
    append(one.records, record(11, 5, 7, 3, 2, offset_to(1, 6)));
    one.strings = {'h', 'e', 'l', 'l', 'o', '\0', 'w', 'o', 'r', 'l', 'd', '\0'};
    Db2TestSection two;
    append(two.records, record(12, 0, -16, 0, 0, offset_to(2, 12)));
    two.strings = {'t', 'w', 'o', '\0'};
    two.copies = {{13, 10}};
    two.parents = {{500, 0}};
    Db2TestSection hidden;
    hidden.key = 0xabcdefu;
    hidden.records.resize(kRecordSize); // zero-filled, as an encrypted block reads without its key

    const auto bytes = make_db2(kRecordSize, 0, test_fields(), {one, two, hidden});
    std::string error;
    const auto t = read_db2(bytes, &error);
    REQUIRE_MESSAGE(t, error);
    CHECK(t->fields() == 7);
    CHECK(t->layout_hash() == 0x12345678u);
    CHECK(t->rows() == 4); // 10, 11, 12 and the copy 13; the encrypted section's row left out
    CHECK(t->rows_left_out() == 1);

    const auto r10 = t->row_of(10), r11 = t->row_of(11), r12 = t->row_of(12), r13 = t->row_of(13);
    REQUIRE(r10);
    REQUIRE(r11);
    REQUIRE(r12);
    REQUIRE(r13);
    CHECK(t->u32(*r10, 1) == 99);
    CHECK(t->i32(*r10, 2) == -3);
    CHECK(t->i32(*r12, 2) == -16);
    CHECK(t->u32(*r11, 2) == 7);
    CHECK(t->u32(*r10, 3) == 300);
    CHECK(t->u32(*r11, 3) == 400);
    CHECK(t->elements(4) == 2);
    CHECK(t->u32(*r10, 4, 0) == 3);
    CHECK(t->u32(*r10, 4, 1) == 4);
    CHECK(t->u32(*r11, 4, 1) == 6);
    CHECK(t->u32(*r10, 4, 2) == 0); // past the array
    CHECK(t->u32(*r10, 5) == 9);    // the default
    CHECK(t->u32(*r11, 5) == 77);   // an exception
    CHECK(t->string(*r10, 6) == "hello");
    CHECK(t->string(*r11, 6) == "world");
    CHECK(t->string(*r12, 6) == "two"); // the second section's strings follow the first's
    // The copy is row 10 under id 13, its values and strings with it.
    CHECK(t->u32(*r13, 1) == 99);
    CHECK(t->string(*r13, 6) == "hello");
    CHECK(t->u32(*r13, 5) == 9);
    CHECK(t->parent(*r12) == 500);
    CHECK(t->parent(*r10) == 0);
    CHECK(t->elements(6) == 1);
    CHECK(t->elements(6, 8) == 4);
    CHECK(t->u32(*r10, 0, 0, 8) == 10); // an inline field read as bytes
    CHECK(t->u32(99, 1) == 0);           // past the table
    CHECK(t->u32(*r10, 9) == 0);         // past the fields
    CHECK_FALSE(t->row_of(99));
}

TEST_CASE("DB2: ids from the id list, and a float") {
    std::vector<Db2TestField> fields(1);
    fields[0] = {0, 32, 0};
    Db2TestSection s;
    for (const float f : {1.5f, -2.0f}) {
        std::vector<std::byte> r(4);
        put_bits(r, 0, 32, float_bits(f));
        append(s.records, r);
    }
    s.ids = {7, 3};
    const auto t = read_db2(make_db2(4, 0, fields, {s}, 0x4));
    REQUIRE(t);
    REQUIRE(t->row_of(7));
    REQUIRE(t->row_of(3));
    CHECK(t->f32(*t->row_of(7), 0) == 1.5f);
    CHECK(t->f32(*t->row_of(3), 0) == -2.0f);
}

TEST_CASE("DB2: tables refused, with the reason") {
    std::string error;
    Db2TestSection s;
    s.records.resize(kRecordSize);
    const auto good = make_db2(kRecordSize, 0, test_fields(), {s});
    REQUIRE(read_db2(good));

    CHECK_FALSE(read_db2(std::span<const std::byte>(good).first(100), &error));
    CHECK(error.find("cut short") != std::string::npos);
    auto wrong = good;
    wrong[3] = std::byte{'4'}; // WDC4
    CHECK_FALSE(read_db2(wrong, &error));
    CHECK(error.find("not a WDC5") != std::string::npos);
    CHECK_FALSE(read_db2(make_db2(kRecordSize, 0, test_fields(), {s}, 0x1), &error));
    CHECK(error.find("sparse") != std::string::npos);
    CHECK_FALSE(read_db2(std::span<const std::byte>(good).first(good.size() - 4), &error));
    auto past = test_fields();
    past[6].offset_bits = 90; // 32 bits from 90: past the 96-bit record
    CHECK_FALSE(read_db2(make_db2(kRecordSize, 0, past, {s}), &error));
    CHECK(error.find("past its record") != std::string::npos);
    Db2TestSection bad_ids = s;
    bad_ids.ids = {1, 2};
    CHECK_FALSE(read_db2(make_db2(kRecordSize, 0, test_fields(), {bad_ids}), &error));
    CHECK(error.find("id list") != std::string::npos);
}

// HAILSTONE_CASC_DIR: a real local CASC install. Without it this passes and checks nothing. The tables the creatures
// will need read, with rows, and each first row is found by its id; a table with encrypted sections reads without
// them.
TEST_CASE("DB2: a real CASC install's tables read") {
    const char* env = std::getenv("HAILSTONE_CASC_DIR");
    if (!env || !*env) {
        MESSAGE("HAILSTONE_CASC_DIR is not set: skipped");
        return;
    }
    const auto set = MpqArchiveSet::open({}, {}, CascFolder{std::filesystem::path(env), {}});
    REQUIRE(set);
    // CreatureDisplayInfo, CreatureModelData, AnimationData, TextureFileData, ModelFileData (their file numbers).
    for (const std::uint32_t id : {1108759u, 1365368u, 1375431u, 982459u, 1337833u}) {
        const std::string name = file_id_name(id, "db2");
        CAPTURE(name);
        std::optional<std::vector<std::byte>> bytes;
        REQUIRE_NOTHROW(bytes = set->read_table(name));
        REQUIRE(bytes);
        std::string error;
        const auto t = read_db2(*bytes, &error);
        REQUIRE_MESSAGE(t, error);
        CHECK(t->rows() > 0);
        CHECK(t->row_of(t->id(0)).has_value());
        char layout[16];
        std::snprintf(layout, sizeof layout, "%08x", t->layout_hash());
        MESSAGE(name << ": " << t->rows() << " rows (" << t->rows_left_out() << " left out), " << t->fields()
                     << " fields, layout " << layout);
    }
}
