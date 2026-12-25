#include "net/achievement_packets.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

#include <zlib.h>

#include "net/packet_io.h"

namespace hailstone::net {
namespace {
// Where read_catalog is, for the reason a list is refused: the entry (its number counts from 1) and, inside an
// achievement, its component. An id is there once it has been read.
struct CatalogPlace {
    std::string_view kind;
    std::size_t number = 0, total = 0, component = 0, components = 0;
    unsigned component_type = 0;
    std::optional<std::uint32_t> id, component_id;
    void entry(std::string_view what, std::size_t index, std::size_t count) {
        *this = {};
        kind = what; number = index + 1; total = count;
    }
    std::string text() const {
        if (kind.empty()) return {};
        const auto with_id = [](const std::optional<std::uint32_t>& value) {
            return value ? std::format(" (id {})", *value) : std::string();
        };
        auto result = std::format(" in {} {} of {}{}", kind, number, total, with_id(id));
        if (component)
            result += std::format(", type {} component {} of {}{}", component_type, component, components,
                                  with_id(component_id));
        return result;
    }
};
struct CatalogBudget { std::size_t components = 0, associations = 0, children = 0, text = 0; };
void count(std::size_t value, std::size_t maximum, std::size_t& used, const ByteReader& r, std::size_t minimum) {
    if (value > maximum - used || value > r.remaining() / minimum)
        throw std::out_of_range(std::format("achievement count {} exceeds its bounds", value));
    used += value;
}
std::string string(ByteReader& r, std::size_t maximum, std::size_t& used, std::size_t total = 32u << 20) {
    std::string value;
    while (true) {
        const auto c = r.le<std::uint8_t>();
        if (!c) return value;
        if (value.size() == maximum || used == total) throw std::out_of_range("achievement string exceeds its bounds");
        value.push_back(static_cast<char>(c)); ++used;
    }
}
// A text of the list. Like RoF2 (0x7af9f0, 0x405ac0, which keep 4095 bytes), one that is too long is cut and the rest
// of it stepped over; all texts together stay bounded.
std::string list_text(ByteReader& r, std::size_t maximum, std::size_t& used, std::size_t total = 32u << 20) {
    std::string value;
    while (const auto c = r.le<std::uint8_t>()) {
        if (value.size() == maximum) continue;
        if (used == total) throw std::out_of_range("achievement texts exceed their bounds");
        value.push_back(static_cast<char>(c)); ++used;
    }
    return value;
}
bool boolean(ByteReader& r) {
    const auto value = r.le<std::uint8_t>();
    if (value > 1) throw std::out_of_range(std::format("achievement flag is {}, not 0 or 1", value));
    return value != 0;
}
AchievementStatus status(std::int16_t value) {
    if (value < 0 || value > 3) throw std::out_of_range("invalid achievement status");
    return static_cast<AchievementStatus>(value);
}
bool valid_player_name(std::string_view value) {
    if (value.empty() || value.size() > 63) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return c >= 0x20 && c != 0x7f && c != '^' && c != '\'';
    });
}
// Keeps of the categories what RoF2 shows. Its tree (0x60ece0, 0x60e9b0) starts at the categories without a parent and
// follows the child ids, never the parent ids; an id is looked up as the first category that has it (0x405140), an
// unknown one is passed over, and so is an achievement that is not in the list (0x402570, 0x60da30). Here a category is
// in the tree once, at the highest place that names it, so a loop ends where RoF2 would follow it for ever; its parent
// id is set to that place, and a category in no place goes. The achievements stay in the list either way.
void keep_shown_categories(AchievementCatalog& catalog) {
    auto& categories = catalog.categories;
    std::vector<bool> placed(categories.size());
    std::vector<std::size_t> pending;
    for (std::size_t i = 0; i < categories.size(); ++i) {
        const auto& category = categories[i];
        // The root's own id cannot name a category: every category without a parent would be below it.
        if (category.id == kAchievementRootCategory || category.parent_id != kAchievementRootCategory ||
            catalog.category_indices.at(category.id) != i) continue;
        placed[i] = true; pending.push_back(i);
    }
    for (std::size_t next = 0; next < pending.size(); ++next) {
        auto& category = categories[pending[next]];
        std::erase_if(category.child_ids, [&](std::uint32_t id) {
            const auto child = catalog.category_indices.find(id);
            if (id == kAchievementRootCategory || child == catalog.category_indices.end() || placed[child->second])
                return true;
            placed[child->second] = true; pending.push_back(child->second);
            categories[child->second].parent_id = category.id;
            return false;
        });
        std::erase_if(category.associations, [&](const AchievementAssociation& association) {
            return !catalog.definition_indices.contains(association.achievement_id);
        });
    }
    std::vector<AchievementCategory> kept;
    catalog.category_indices.clear();
    for (std::size_t i = 0; i < categories.size(); ++i) {
        if (!placed[i]) continue;
        catalog.category_indices.emplace(categories[i].id, kept.size());
        kept.push_back(std::move(categories[i]));
    }
    categories = std::move(kept);
}
AchievementCatalog read_catalog(ByteReader& r, CatalogPlace& place) {
    AchievementCatalog result;
    CatalogBudget budget;
    const auto categories = r.le<std::uint32_t>();
    std::size_t used = 0; count(categories, kMaxAchievementCategories, used, r, 23);
    result.categories.reserve(categories);
    for (std::uint32_t i = 0; i < categories; ++i) {
        AchievementCategory category;
        place.entry("category", i, categories);
        category.id = r.le<std::uint32_t>(); place.id = category.id;
        category.parent_id = r.le<std::uint32_t>();
        result.category_indices.emplace(category.id, result.categories.size()); // the first keeps the id
        category.name = list_text(r, 4096, budget.text);
        category.description = list_text(r, 16384, budget.text);
        category.icon = list_text(r, 4096, budget.text);
        category.display_order = r.le<std::uint32_t>();
        const auto associations = r.le<std::uint32_t>();
        count(associations, kMaxAchievementAssociations, budget.associations, r, 9);
        category.associations.reserve(associations);
        for (std::uint32_t j = 0; j < associations; ++j) {
            AchievementAssociation association;
            association.achievement_id = r.le<std::uint32_t>();
            association.text = list_text(r, 16384, budget.text);
            association.display_order = r.le<std::uint32_t>();
            category.associations.push_back(std::move(association));
        }
        const auto children = r.le<std::uint32_t>();
        count(children, kMaxAchievementCategories, budget.children, r, 4);
        category.child_ids.reserve(children);
        for (std::uint32_t j = 0; j < children; ++j) category.child_ids.push_back(r.le<std::uint32_t>());
        result.categories.push_back(std::move(category));
    }
    place = {};
    const auto definitions = r.le<std::uint32_t>();
    used = 0; count(definitions, kMaxAchievementDefinitions, used, r, 39);
    result.definitions.reserve(definitions);
    for (std::uint32_t i = 0; i < definitions; ++i) {
        AchievementDefinition definition;
        place.entry("achievement", i, definitions);
        definition.id = r.le<std::uint32_t>(); place.id = definition.id;
        // Of two with one id both keep their place, which the state packets count by, and the first is found by the
        // id (RoF2's 0x4026e0).
        result.definition_indices.emplace(definition.id, result.definitions.size());
        definition.name = list_text(r, 4096, budget.text);
        definition.description = list_text(r, 16384, budget.text);
        definition.icon_id = r.le<std::uint32_t>();
        definition.persistent = r.le<std::uint8_t>() != 0; definition.version = r.le<std::uint32_t>();
        std::size_t local_components = 0;
        for (std::uint8_t type = 0; type < 4; ++type) {
            const auto components = r.le<std::uint32_t>();
            count(components, kMaxAchievementComponents, budget.components, r, 12);
            if (components > kMaxAchievementComponentsPerDefinition - local_components)
                throw std::out_of_range("too many components in one achievement");
            local_components += components;
            definition.components[type].reserve(components);
            place.component_type = type; place.components = components;
            for (std::uint32_t j = 0; j < components; ++j) {
                AchievementComponent component;
                place.component = j + 1; place.component_id.reset();
                component.id = r.le<std::uint32_t>(); place.component_id = component.id;
                r.skip(1); // its own type byte: RoF2 stores it, but the vector it is in decides (0x405ac0)
                component.type = type;
                // As with the achievements: both of one id keep their place, for the state's bits, and progress goes
                // to the first in each vector (RoF2's 0x403020).
                definition.component_indices[type].emplace(component.id, j);
                component.required_count = r.le<std::uint32_t>();
                component.name = list_text(r, 4096, budget.text);
                component.description = list_text(r, 16384, budget.text);
                component.display_order = r.le<std::uint8_t>();
                definition.components[type].push_back(std::move(component));
            }
            place.component = 0; place.component_id.reset();
        }
        definition.points = r.le<std::uint32_t>();
        definition.has_reward = r.le<std::uint32_t>() != 0;
        result.definitions.push_back(std::move(definition));
    }
    place = {};
    if (!r.empty()) throw std::out_of_range("trailing achievement catalog bytes");
    return result;
}
AchievementCatalog catalog_body(std::span<const std::byte> bytes) {
    ByteReader r(bytes);
    CatalogPlace place;
    AchievementCatalog result;
    try {
        result = read_catalog(r, place);
    } catch (const std::out_of_range& error) {
        throw std::out_of_range(std::format("{}{}, byte {} of {}", error.what(), place.text(), r.position(), r.size()));
    }
    keep_shown_categories(result);
    return result;
}
std::vector<std::byte> inflate_catalog(ByteReader& r) {
    const auto size = r.le<std::uint32_t>();
    if (size < 8 || size > kMaxAchievementCatalogBytes || r.empty())
        throw std::out_of_range("invalid achievement inflate size");
    const auto compressed = r.bytes(r.remaining());
    // A forged size alone must not allocate tens of MiB. Grow only for bytes actually
    // produced by the bounded inflater, and require exact input and output consumption.
    std::vector<std::byte> inflated;
    inflated.reserve(std::min<std::size_t>(size, 32768));
    z_stream stream{};
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(compressed.data()));
    stream.avail_in = static_cast<uInt>(compressed.size());
    if (inflateInit(&stream) != Z_OK) throw std::out_of_range("cannot initialize achievement inflater");
    struct End { z_stream* value; ~End() { inflateEnd(value); } } end{&stream};
    std::array<std::byte, 32768> chunk{};
    while (true) {
        stream.next_out = reinterpret_cast<Bytef*>(chunk.data()); stream.avail_out = static_cast<uInt>(chunk.size());
        const auto result = inflate(&stream, Z_NO_FLUSH);
        const auto produced = chunk.size() - stream.avail_out;
        if (produced > size - inflated.size()) throw std::out_of_range("achievement inflate exceeds declared size");
        inflated.insert(inflated.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(produced));
        if (result == Z_STREAM_END) break;
        if (result != Z_OK || (produced == 0 && stream.avail_in == 0))
            throw std::out_of_range("invalid achievement compressed stream");
    }
    if (stream.total_out != size || stream.avail_in != 0)
        throw std::out_of_range("invalid achievement compressed stream");
    return inflated;
}
AchievementState read_state(ByteReader& r, const AchievementDefinition& definition, bool counts) {
    AchievementState result;
    result.status = status(r.le<std::int16_t>());
    for (const auto type : {1u, 2u, 0u}) {
        const auto n = definition.components[type].size();
        result.satisfied[type].resize(n); result.counts[type].resize(n);
        for (std::size_t first = 0; first < n; first += 16) {
            const auto word = r.le<std::uint16_t>();
            for (std::size_t bit = 0; bit < 16 && first + bit < n; ++bit)
                result.satisfied[type][first + bit] = static_cast<std::uint8_t>((word >> bit) & 1u);
        }
    }
    if (result.status == AchievementStatus::Completed) result.completed_at = r.le<std::uint32_t>();
    if (counts) for (const auto type : {1u, 2u, 0u})
        for (auto& value : result.counts[type]) value = r.le<std::uint32_t>();
    return result;
}
template <class T> T decimal(std::string_view value) {
    T result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
        throw std::out_of_range("invalid achievement link number");
    return result;
}
bool packet(const AppPacket& p, std::uint16_t opcode) {
    return p.opcode == opcode && p.data.size() <= kMaxAchievementPacketBytes;
}
void exact(const ByteReader& r) {
    if (!r.empty()) throw std::out_of_range("trailing achievement bytes");
}
void write_state(ByteWriter& w, const AchievementState& state) {
    w.le(static_cast<std::int16_t>(state.status));
    std::size_t total = 0;
    for (const auto type : {1u, 2u, 0u}) {
        const auto n = state.satisfied[type].size();
        if (n > kMaxAchievementComponentsPerDefinition - total) throw std::out_of_range("achievement link too large");
        total += n;
        for (std::size_t first = 0; first < n; first += 16) {
            std::uint16_t word = 0;
            for (std::size_t bit = 0; bit < 16 && first + bit < n; ++bit)
                if (state.satisfied[type][first + bit]) word = static_cast<std::uint16_t>(word | (1u << bit));
            w.le(word);
        }
    }
    if (state.status == AchievementStatus::Completed) {
        if (!state.completed_at) throw std::out_of_range("missing achievement completion timestamp");
        w.le(*state.completed_at);
    }
    for (const auto type : {1u, 2u, 0u}) for (std::size_t i = 0; i < state.satisfied[type].size(); ++i) {
        const auto value = i < state.counts[type].size() ? state.counts[type][i].value_or(0) : 0;
        if (value > std::numeric_limits<std::uint32_t>::max()) throw std::out_of_range("achievement link count overflow");
        w.le(static_cast<std::uint32_t>(value));
    }
}
} // namespace

const AchievementDefinition* AchievementCatalog::find(std::uint32_t id) const {
    const auto found = definition_indices.find(id);
    return found == definition_indices.end() ? nullptr : &definitions[found->second];
}
std::optional<AchievementCatalog> decode_achievement_catalog(const AppPacket& p, std::string* reason) {
    if (!packet(p, kOpAchievementDefinitions)) {
        if (reason) *reason = "not an achievement list, or a larger packet than is read";
        return std::nullopt;
    }
    return detail::decode_with(p, [&](ByteReader& r) {
        try {
            return catalog_body(inflate_catalog(r));
        } catch (const std::exception& error) {
            if (reason) *reason = error.what();
            throw;
        }
    });
}
std::optional<AchievementPrimary> decode_achievement_primary(const AppPacket& p, const AchievementCatalog* catalog) {
    if (!catalog || !packet(p, kOpAchievementPrimary)) return std::nullopt;
    return detail::decode_with(p, [&](ByteReader& r) {
        AchievementPrimary result;
        result.serial = r.le<std::uint32_t>(); result.dense = boolean(r);
        const auto n = r.le<std::uint32_t>();
        if (n > catalog->definitions.size() || n > r.remaining() / (result.dense ? 2 : 6))
            throw std::out_of_range("invalid achievement primary count");
        result.updates.reserve(n); std::set<std::uint32_t> indices;
        for (std::uint32_t i = 0; i < n; ++i) {
            const auto index = result.dense ? i : r.le<std::uint32_t>();
            if (index >= catalog->definitions.size() || !indices.insert(index).second)
                throw std::out_of_range("invalid achievement state index");
            result.updates.push_back({index, read_state(r, catalog->definitions[index], false)});
        }
        exact(r); return result;
    });
}
std::optional<std::vector<AchievementProgress>> decode_achievement_progress(const AppPacket& p) {
    if (!packet(p, kOpAchievementProgress)) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        const auto n = r.le<std::uint32_t>();
        if (n > kMaxAchievementRequirements || n != r.remaining() / 20 || r.remaining() % 20)
            throw std::out_of_range("invalid achievement progress count");
        std::vector<AchievementProgress> result; result.reserve(n);
        for (std::uint32_t i = 0; i < n; ++i) {
            AchievementProgress value;
            value.achievement_id = r.le<std::uint32_t>(); value.component_id = r.le<std::uint32_t>();
            value.requirement_id = r.le<std::uint32_t>(); value.requirement_type = r.le<std::uint32_t>();
            value.current_count = r.le<std::uint32_t>();
            result.push_back(value);
        }
        return result;
    });
}
std::optional<std::vector<AchievementState>> decode_achievement_snapshot(const AppPacket& p, const AchievementCatalog* catalog) {
    if (!catalog || !packet(p, kOpAchievementSnapshot)) return std::nullopt;
    return detail::decode_with(p, [&](ByteReader& r) {
        if (catalog->definitions.size() > r.remaining() / 2) throw std::out_of_range("truncated achievement snapshot");
        std::vector<AchievementState> result; result.reserve(catalog->definitions.size());
        for (const auto& definition : catalog->definitions) result.push_back(read_state(r, definition, false));
        exact(r); return result;
    });
}
std::optional<AchievementInspect> decode_achievement_inspect(const AppPacket& p, const AchievementCatalog* catalog) {
    if (!catalog || !packet(p, kOpAchievementInspect)) return std::nullopt;
    return detail::decode_with(p, [&](ByteReader& r) {
        AchievementInspect result; std::size_t used = 0;
        result.player_name = string(r, 63, used);
        if (result.player_name.empty()) throw std::out_of_range("empty achievement player name");
        result.achievement_id = r.le<std::uint32_t>();
        const auto* definition = catalog->find(result.achievement_id);
        if (!definition) throw std::out_of_range("unknown inspected achievement");
        result.state = read_state(r, *definition, true); result.trailing = r.le<std::uint8_t>();
        exact(r); return result;
    });
}
std::optional<AchievementLink> parse_achievement_link(std::string_view metadata, const AchievementCatalog& catalog) {
    if (metadata.empty() || metadata.size() > kMaxAchievementLinkBytes) return std::nullopt;
    try {
        std::size_t at = 0;
        const auto take = [&]() {
            const auto end = metadata.find('^', at);
            if (end == std::string_view::npos) throw std::out_of_range("truncated achievement link");
            const auto value = metadata.substr(at, end - at); at = end + 1; return value;
        };
        AchievementLink result;
        result.player_name = take();
        if (!valid_player_name(result.player_name))
            throw std::out_of_range("invalid achievement link player");
        result.achievement_id = decimal<std::uint32_t>(take());
        const auto* definition = catalog.find(result.achievement_id);
        if (!definition) throw std::out_of_range("unknown linked achievement");
        result.state.status = status(decimal<std::int16_t>(take()));
        for (const auto type : {1u, 2u, 0u}) {
            const auto n = definition->components[type].size();
            result.state.satisfied[type].resize(n); result.state.counts[type].resize(n);
            for (std::size_t first = 0; first < n; first += 16) {
                const auto word = static_cast<std::uint16_t>(decimal<std::int16_t>(take()));
                for (std::size_t bit = 0; bit < 16 && first + bit < n; ++bit)
                    result.state.satisfied[type][first + bit] = static_cast<std::uint8_t>((word >> bit) & 1u);
            }
        }
        if (result.state.status == AchievementStatus::Completed)
            result.state.completed_at = decimal<std::uint32_t>(take());
        for (const auto type : {1u, 2u, 0u}) for (auto& value : result.state.counts[type])
            value = decimal<std::uint32_t>(take());
        if (at != metadata.size()) throw std::out_of_range("trailing achievement link values");
        result.metadata = metadata;
        return result;
    } catch (const std::out_of_range&) { return std::nullopt; }
}
std::optional<AchievementEarned> decode_achievement_earned(const AppPacket& p, const AchievementCatalog* catalog) {
    if (!catalog || !packet(p, kOpAchievementEarned)) return std::nullopt;
    return detail::decode_with(p, [&](ByteReader& r) {
        AchievementEarned result;
        result.spawn_id = r.le<std::uint32_t>(); result.achievement_id = r.le<std::uint32_t>();
        result.sound_id = r.le<std::uint32_t>(); std::size_t used = 0;
        const auto metadata = string(r, kMaxAchievementLinkBytes, used);
        const auto link = parse_achievement_link(metadata, *catalog);
        if (!link || link->achievement_id != result.achievement_id)
            throw std::out_of_range("invalid earned achievement link");
        result.link = *link; exact(r); return result;
    });
}
std::optional<AchievementWindow> decode_achievement_window(const AppPacket& p) {
    // CEverQuest::HandleWorldMessage's 0x171e case (@0x4ccfc5) reads no body: it calls pinstCAchievementsWnd's
    // vf+0xd8 with (1, 1, 1), the window's show.
    if (p.opcode != kOpAchievementWindow) return std::nullopt;
    return AchievementWindow{};
}
std::optional<AchievementGuild> decode_achievement_guild(const AppPacket& p, const AchievementCatalog* catalog) {
    if (!catalog || !packet(p, to_wire(Op::GuildUpdate))) return std::nullopt;
    return detail::decode_with(p, [&](ByteReader& r) {
        if (r.le<std::uint32_t>() != 3) throw std::out_of_range("not a guild achievement update");
        r.skip(8); // verified player name starts at 0x0c, not 0x10
        const auto name = r.bytes(64);
        const auto end = std::find(name.begin(), name.end(), std::byte{0});
        if (end == name.end()) throw std::out_of_range("unterminated guild achievement name");
        AchievementGuild result;
        result.player_name.assign(reinterpret_cast<const char*>(name.data()), static_cast<std::size_t>(end - name.begin()));
        if (!valid_player_name(result.player_name)) throw std::out_of_range("invalid guild achievement name");
        r.skip(4); result.achievement_id = r.le<std::uint32_t>();
        std::size_t used = 0;
        const auto metadata = string(r, kMaxAchievementLinkBytes, used);
        const auto link = parse_achievement_link(metadata, *catalog);
        if (!link || link->achievement_id != result.achievement_id || link->player_name != result.player_name)
            throw std::out_of_range("guild achievement metadata mismatch");
        result.link = *link; exact(r); return result;
    });
}
std::optional<AchievementLink> make_achievement_link(std::string_view player_name,
    const AchievementDefinition& definition, const AchievementState& state) {
    if (!valid_player_name(player_name))
        return std::nullopt;
    const auto value = static_cast<std::int16_t>(state.status);
    if (value < 0 || value > 3 || (state.status == AchievementStatus::Completed && !state.completed_at)) return std::nullopt;
    std::string metadata(player_name); metadata.push_back('^');
    const auto append = [&](auto number) { metadata += std::to_string(number); metadata.push_back('^'); };
    append(definition.id); append(value);
    for (const auto type : {1u, 2u, 0u}) {
        const auto n = definition.components[type].size();
        if (n != state.satisfied[type].size() || n != state.counts[type].size()) return std::nullopt;
        for (std::size_t first = 0; first < n; first += 16) {
            std::uint16_t word = 0;
            for (std::size_t bit = 0; bit < 16 && first + bit < n; ++bit)
                if (state.satisfied[type][first + bit]) word = static_cast<std::uint16_t>(word | (1u << bit));
            // Explicit signed conversion avoids implementation-defined unsigned->signed narrowing.
            append(word < 0x8000 ? static_cast<std::int32_t>(word) : static_cast<std::int32_t>(word) - 65536);
        }
    }
    if (state.status == AchievementStatus::Completed) append(*state.completed_at);
    for (const auto type : {1u, 2u, 0u}) for (const auto count_value : state.counts[type]) {
        if (!count_value || *count_value > std::numeric_limits<std::uint32_t>::max()) return std::nullopt;
        append(static_cast<std::uint32_t>(*count_value));
        if (metadata.size() > kMaxAchievementLinkBytes) return std::nullopt;
    }
    if (metadata.size() > kMaxAchievementLinkBytes) return std::nullopt;
    return AchievementLink{std::string(player_name), definition.id, state, std::move(metadata)};
}
AppPacket encode_achievement_window_request() {
    ByteWriter w; w.le<std::uint8_t>(0x30); return {kOpAchievementWindowRequest, w.take()};
}
AppPacket encode_achievement_link_request(const AchievementLink& link, bool shift) {
    ByteWriter w;
    if (!valid_player_name(link.player_name))
        throw std::out_of_range("invalid achievement link player");
    detail::write_cstring(w, link.player_name); w.le(link.achievement_id); write_state(w, link.state);
    w.le<std::uint8_t>(shift ? 1 : 0); return {kOpAchievementLinkRequest, w.take()};
}

} // namespace hailstone::net
