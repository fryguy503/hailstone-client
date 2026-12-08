#pragma once

// Builds small DB2 tables of the WDC5 kind in memory for the tests (assets/dbc/db2.h, docs/formats/dbc.md "DB2 tables
// (WDC5)"): fields stored each way the format has, sections with their own strings, id lists, copy tables and parents,
// and a section zero-filled as an encrypted one reads without its key.

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "core/byte_io.h"

namespace hailstone::test {

struct Db2TestField {
    std::uint16_t offset_bits = 0, size_bits = 0;
    std::uint32_t storage = 0; // 0 inline, 1 bits, 2 a default with exceptions, 3 pallet, 4 pallet array, 5 signed
    std::uint32_t value1 = 0, value2 = 0, value3 = 0;
    std::vector<std::uint32_t> pallet;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> common; // id, value
};

struct Db2TestSection {
    std::uint64_t key = 0;               // not 0: encrypted
    std::vector<std::byte> records;      // record_size each
    std::vector<char> strings;
    std::vector<std::uint32_t> ids;      // the id list, or empty
    std::vector<std::pair<std::uint32_t, std::uint32_t>> copies;  // new id, copied id
    std::vector<std::pair<std::uint32_t, std::uint32_t>> parents; // parent id, record index
};

// Puts `bits` of `value` at bit `offset` of `record`, low bits first.
inline void put_bits(std::vector<std::byte>& record, std::uint32_t offset, std::uint32_t bits, std::uint32_t value) {
    for (std::uint32_t i = 0; i < bits; ++i) {
        const std::uint32_t at = offset + i;
        if ((value >> i) & 1u) record[at / 8] |= static_cast<std::byte>(1u << (at % 8));
    }
}

inline std::vector<std::byte> make_db2(std::uint32_t record_size, std::uint16_t id_index,
                                       const std::vector<Db2TestField>& fields,
                                       const std::vector<Db2TestSection>& sections, std::uint16_t flags = 0,
                                       std::uint32_t layout_hash = 0x12345678u) {
    std::uint32_t rows = 0, strings = 0, pallet = 0, common = 0;
    for (const auto& s : sections) {
        rows += static_cast<std::uint32_t>(s.records.size() / record_size);
        strings += static_cast<std::uint32_t>(s.strings.size());
    }
    for (const auto& f : fields) {
        pallet += static_cast<std::uint32_t>(f.pallet.size() * 4);
        common += static_cast<std::uint32_t>(f.common.size() * 8);
    }
    const auto field_count = static_cast<std::uint32_t>(fields.size());
    ByteWriter w;
    w.bytes(std::as_bytes(std::span<const char>("WDC5", 4)));
    w.le<std::uint32_t>(5);
    w.zeros(128);
    for (std::uint32_t v : {rows, field_count, record_size, strings, 0u, layout_hash, 0u, 0u, 0u}) w.le(v);
    w.le(flags);
    w.le(id_index);
    for (std::uint32_t v : {field_count, 0u, 0u, field_count * 24, common, pallet,
                            static_cast<std::uint32_t>(sections.size())})
        w.le(v);
    std::uint32_t at = 204 + static_cast<std::uint32_t>(sections.size()) * 40 + field_count * 4 + field_count * 24 +
                       pallet + common;
    for (const auto& s : sections) {
        const std::uint32_t relationships =
            s.parents.empty() ? 0 : 12 + static_cast<std::uint32_t>(s.parents.size()) * 8;
        w.le(s.key);
        for (std::uint32_t v : {at, static_cast<std::uint32_t>(s.records.size() / record_size),
                                static_cast<std::uint32_t>(s.strings.size()), 0u,
                                static_cast<std::uint32_t>(s.ids.size() * 4), relationships, 0u,
                                static_cast<std::uint32_t>(s.copies.size())})
            w.le(v);
        at += static_cast<std::uint32_t>(s.records.size() + s.strings.size() + s.ids.size() * 4 +
                                         s.copies.size() * 8) +
              relationships;
    }
    for (const auto& f : fields) {
        w.le<std::int16_t>(0);
        w.le<std::uint16_t>(static_cast<std::uint16_t>(f.offset_bits / 8));
    }
    for (const auto& f : fields) {
        w.le(f.offset_bits);
        w.le(f.size_bits);
        w.le(static_cast<std::uint32_t>(f.pallet.size() * 4 + f.common.size() * 8));
        for (std::uint32_t v : {f.storage, f.value1, f.value2, f.value3}) w.le(v);
    }
    for (const auto& f : fields)
        for (std::uint32_t v : f.pallet) w.le(v);
    for (const auto& f : fields)
        for (const auto& [id, v] : f.common) {
            w.le(id);
            w.le(v);
        }
    for (const auto& s : sections) {
        w.bytes(s.records);
        w.bytes(std::as_bytes(std::span<const char>(s.strings)));
        for (std::uint32_t id : s.ids) w.le(id);
        for (const auto& [to, from] : s.copies) {
            w.le(to);
            w.le(from);
        }
        if (!s.parents.empty()) {
            w.le(static_cast<std::uint32_t>(s.parents.size()));
            w.le<std::uint32_t>(0);
            w.le<std::uint32_t>(0);
            for (const auto& [parent, index] : s.parents) {
                w.le(parent);
                w.le(index);
            }
        }
    }
    return w.take();
}

} // namespace hailstone::test
