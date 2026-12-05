#include "net/zone_guide_packets.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

#include <zlib.h>

#include "net/packet_io.h"

namespace hailstone::net {
namespace {

constexpr std::uint32_t kMaxFindRows = 4096, kMaxGuideLabels = 4096, kMaxGuideZones = 767;
constexpr std::uint32_t kMaxGuideBytes = 4u << 20, kMaxGuideExits = 65536;

std::uint32_t count(ByteReader& r, std::uint32_t limit, std::size_t min_bytes) {
    const auto n = r.le<std::uint32_t>();
    if (n > limit || n > r.remaining() / min_bytes) throw std::out_of_range("invalid guide count");
    return n;
}

std::string guide_name(ByteReader& r) {
    const auto size = r.le<std::uint32_t>();
    if (size > 1024) throw std::out_of_range("guide name too long");
    return r.fixed_string(size);
}

std::vector<ZoneGuideLabel> read_labels(ByteReader& r, bool with_value) {
    const auto n = count(r, kMaxGuideLabels, with_value ? 12 : 8);
    std::vector<ZoneGuideLabel> labels;
    labels.reserve(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        ZoneGuideLabel label;
        label.id = r.le<std::int32_t>();
        if (with_value) label.value = r.le<std::int32_t>();
        label.name = guide_name(r);
        labels.push_back(std::move(label));
    }
    return labels;
}

ZoneGuideData read_guide(std::span<const std::byte> bytes) {
    ByteReader r(bytes);
    ZoneGuideData data;
    data.classifications = read_labels(r, true);
    data.zone_types = read_labels(r, true);
    data.transfers = read_labels(r, false);
    const auto n = count(r, kMaxGuideZones, 32);
    data.zones.reserve(n);
    std::uint32_t remaining_exits = kMaxGuideExits;
    for (std::uint32_t i = 0; i < n; ++i) {
        ZoneGuideZone zone;
        zone.id = r.le<std::uint32_t>();
        zone.name = guide_name(r);
        zone.classification = r.le<std::int32_t>();
        zone.min_level = r.le<std::uint32_t>();
        zone.max_level = r.le<std::uint32_t>();
        r.le<std::uint32_t>(); // bit field width
        const auto words = count(r, kMaxGuideBytes / 2, 2);
        r.skip(words * 2u);
        const auto exits = count(r, remaining_exits, 12);
        remaining_exits -= exits;
        zone.exits.reserve(exits);
        for (std::uint32_t j = 0; j < exits; ++j) {
            ZoneGuideExit exit;
            exit.destination = r.le<std::uint32_t>();
            exit.transfer = r.le<std::int32_t>();
            exit.expansions = r.le<std::uint32_t>();
            zone.exits.push_back(exit);
        }
        if (zone.id && zone.id <= kMaxGuideZones) data.zones.push_back(std::move(zone));
    }
    if (!r.empty()) throw std::out_of_range("trailing guide data");
    std::stable_sort(data.zones.begin(), data.zones.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    if (std::adjacent_find(data.zones.begin(), data.zones.end(),
                           [](const auto& a, const auto& b) { return a.id == b.id; }) != data.zones.end())
        throw std::out_of_range("duplicate guide zone");
    return data;
}

} // namespace

const ZoneGuideZone* ZoneGuideData::find(std::uint32_t id) const {
    const auto it = std::lower_bound(zones.begin(), zones.end(), id, [](const auto& z, auto key) { return z.id < key; });
    return it != zones.end() && it->id == id ? &*it : nullptr;
}

std::optional<std::vector<FindLocation>> decode_find_location_catalog(const AppPacket& p) {
    return detail::decode_with(p, [](ByteReader& r) {
        const auto n = count(r, kMaxFindRows, 6);
        std::vector<FindLocation> rows;
        rows.reserve(n);
        for (std::uint32_t i = 0; i < n; ++i) {
            FindLocation row;
            row.id = r.le<std::uint32_t>();
            row.name = r.cstring();
            row.description = r.cstring();
            row.name.resize(std::min<std::size_t>(row.name.size(), 255));
            row.description.resize(std::min<std::size_t>(row.description.size(), 255));
            rows.push_back(std::move(row));
        }
        if (!r.empty()) throw std::out_of_range("trailing Find location data");
        return rows;
    });
}

std::optional<std::vector<FindZoneConnection>> decode_find_zone_connections(const AppPacket& p) {
    return detail::decode_with(p, [](ByteReader& r) {
        const auto n = count(r, kMaxFindRows, 32);
        if (r.remaining() != n * 32u) throw std::out_of_range("invalid Find connection size");
        std::vector<FindZoneConnection> rows;
        rows.reserve(n);
        for (std::uint32_t i = 0; i < n; ++i) {
            FindZoneConnection row;
            row.kind = r.le<std::uint32_t>();
            row.switch_id = r.le<std::uint32_t>();
            r.skip(4);
            row.destination = r.le<std::uint32_t>();
            row.number = r.le<std::uint32_t>();
            row.point.x = r.f32();
            row.point.y = r.f32();
            row.point.z = r.f32();
            rows.push_back(row);
        }
        return rows;
    });
}

std::optional<ZoneGuideData> decode_zone_guide_data(const AppPacket& p) {
    return detail::decode_with(p, [](ByteReader& r) {
        const auto size = r.le<std::uint32_t>();
        const auto compressed = r.bytes(r.remaining());
        // This bound also keeps a small malformed packet from committing the full output budget.
        if (size < 16 || size > kMaxGuideBytes || compressed.empty() ||
            compressed.size() > std::numeric_limits<uLong>::max() || compressed.size() < (size + 1039u) / 1040u)
            throw std::out_of_range("invalid zone guide compressed size");
        std::vector<std::byte> inflated(size);
        auto actual = static_cast<uLongf>(size);
        auto consumed = static_cast<uLong>(compressed.size());
        const int result = uncompress2(reinterpret_cast<Bytef*>(inflated.data()), &actual,
                                       reinterpret_cast<const Bytef*>(compressed.data()), &consumed);
        if (result != Z_OK || actual != size || consumed != compressed.size())
            throw std::out_of_range("invalid zone guide compressed stream");
        return read_guide(inflated);
    });
}

} // namespace hailstone::net
