#include "game/zone_names.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <atomic>
#include <iterator>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace hailstone::game {

namespace {
struct ZoneName {
    std::uint32_t id;
    const char* short_name;
    const char* long_name;
    std::uint32_t flags;
    std::uint32_t expansion;
};
constexpr ZoneName kZones[] = {
#define HAILSTONE_ZONE(id, short_name, long_name, flags, expansion) {id, short_name, long_name, flags, expansion},
#include "game/zone_names.inc"
#undef HAILSTONE_ZONE
};

const ZoneName* find(std::uint32_t id) {
    auto it = std::lower_bound(std::begin(kZones), std::end(kZones), id,
                               [](const ZoneName& z, std::uint32_t v) { return z.id < v; });
    return it != std::end(kZones) && it->id == id ? it : nullptr;
}

// The server's rows. Zone names are asked from the loader threads too (assets/wld_zone.cpp), so the rows are behind a
// lock; `any` keeps the lock off the path of a stock server, which has none.
struct ZoneOverride {
    std::string short_name, long_name;
    std::uint32_t expansion = 0;
};
struct ZoneOverrides {
    std::mutex mutex;
    std::unordered_map<std::uint32_t, ZoneOverride> rows;
    std::atomic<bool> any{false};
    std::atomic<std::uint64_t> revision{1};
};
ZoneOverrides& overrides() {
    static ZoneOverrides o;
    return o;
}

std::optional<ZoneOverride> override_of(std::uint32_t id) {
    ZoneOverrides& o = overrides();
    if (!o.any.load(std::memory_order_acquire)) return std::nullopt;
    std::lock_guard lock(o.mutex);
    auto it = o.rows.find(id);
    if (it == o.rows.end()) return std::nullopt;
    return it->second;
}

bool same_name(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}

bool printable(std::string_view text) {
    return std::none_of(text.begin(), text.end(), [](char ch) {
        const auto b = static_cast<unsigned char>(ch);
        return b < 0x20 || b == 0x7f;
    });
}
} // namespace

std::string zone_short_name(std::uint32_t zone_id) {
    if (auto o = override_of(zone_id)) return std::move(o->short_name);
    auto z = find(zone_id);
    return z ? z->short_name : std::string();
}

std::string zone_long_name(std::uint32_t zone_id) {
    if (auto o = override_of(zone_id)) return std::move(o->long_name);
    auto z = find(zone_id);
    return z ? z->long_name : std::string();
}

std::uint32_t zone_id_by_short_name(std::string_view short_name) {
    ZoneOverrides& o = overrides();
    const bool any = o.any.load(std::memory_order_acquire);
    if (any) {
        std::lock_guard lock(o.mutex);
        // The lowest id of several rows with one name, so the answer does not depend on the map's order.
        std::uint32_t found = 0;
        for (const auto& [id, row] : o.rows)
            if (same_name(row.short_name, short_name) && (!found || id < found)) found = id;
        if (found) return found;
    }
    for (const auto& z : kZones) {
        if (!same_name(z.short_name, short_name)) continue;
        if (any) {
            // The server renamed this id: the table's name is no longer its.
            std::lock_guard lock(o.mutex);
            if (o.rows.contains(z.id)) continue;
        }
        return z.id;
    }
    return 0;
}

std::uint32_t zone_flags(std::uint32_t zone_id) {
    auto z = find(zone_id);
    return z ? z->flags : 0;
}

std::uint32_t zone_expansion(std::uint32_t zone_id) {
    if (zone_id > 1000) zone_id &= 0x7fff;
    if (auto o = override_of(zone_id)) return o->expansion;
    auto z = find(zone_id);
    return z ? z->expansion : 0;
}

std::uint32_t no_game_time_string(std::uint32_t zone_id) {
    if (zone_id == 219 || zone_id == 223) return 4036; // potimea, potimeb
    return zone_expansion(zone_id) == 3 ? 12388 : 0;
}

bool is_newbie_zone(std::uint32_t zone_id) {
    if (zone_id > 1000) zone_id &= 0x7fff;
    return (zone_flags(zone_id) & 0x2) != 0;
}

bool set_zone_name_override(std::uint32_t zone_id, std::string_view short_name, std::string_view long_name,
                            std::uint32_t expansion) {
    if (zone_id == 0 || short_name.empty() || !printable(short_name) || !printable(long_name)) return false;
    ZoneOverrides& o = overrides();
    std::lock_guard lock(o.mutex);
    o.rows.insert_or_assign(zone_id, ZoneOverride{std::string(short_name), std::string(long_name), expansion});
    o.any.store(true, std::memory_order_release);
    o.revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

void erase_zone_name_override(std::uint32_t zone_id) {
    ZoneOverrides& o = overrides();
    std::lock_guard lock(o.mutex);
    if (!o.rows.erase(zone_id)) return;
    o.any.store(!o.rows.empty(), std::memory_order_release);
    o.revision.fetch_add(1, std::memory_order_acq_rel);
}

void clear_zone_name_overrides() {
    ZoneOverrides& o = overrides();
    std::lock_guard lock(o.mutex);
    if (o.rows.empty()) return;
    o.rows.clear();
    o.any.store(false, std::memory_order_release);
    o.revision.fetch_add(1, std::memory_order_acq_rel);
}

std::size_t zone_name_override_count() {
    ZoneOverrides& o = overrides();
    std::lock_guard lock(o.mutex);
    return o.rows.size();
}

std::uint64_t zone_names_revision() { return overrides().revision.load(std::memory_order_acquire); }

} // namespace hailstone::game
