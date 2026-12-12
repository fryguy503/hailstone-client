#include "game/real_estate.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>
#include <utility>

#include "core/byte_io.h"
#include "core/ascii_case.h"
#include "core/sha256.h"
#include "game/coords.h"

namespace hailstone::game {
namespace {

bool valid(const HousingPose& pose) {
    const auto p = pose.position;
    return pose.item != kReNone && pose.kind && pose.serial.size() == 16 &&
           pose.serial.find_first_not_of('0') != std::string::npos && pose.serial.find(char{}) == std::string::npos &&
           std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
           std::isfinite(pose.heading) && std::isfinite(pose.pitch) && std::isfinite(pose.roll) &&
           std::isfinite(pose.scale) && pose.scale > 0;
}

bool movable(const net::RePlacedItem& obj) {
    return !obj.npc_item && !obj.no_free_mode && !obj.wall_only;
}

void write_layout(ByteWriter& out, const HousingLayout& layout) {
    out.le(layout.scope.yard);
    out.le(layout.scope.estate);
    out.le(layout.scope.definition);
    for (const auto b : layout.scope.identity) out.le(b);
    out.le(static_cast<std::uint32_t>(layout.poses.size()));
    for (const auto& p : layout.poses) {
        out.le(p.item);
        out.le(p.kind);
        out.fixed_string(p.serial, 17);
        out.f32(p.heading);
        out.f32(p.pitch);
        out.f32(p.roll);
        out.f32(p.scale);
        out.f32(p.position.x);
        out.f32(p.position.y);
        out.f32(p.position.z);
    }
}

bool read_layout(ByteReader& in, HousingLayout& layout) {
    layout.scope.yard = in.le<std::uint32_t>();
    layout.scope.estate = in.le<std::uint32_t>();
    layout.scope.definition = in.le<std::uint32_t>();
    for (auto& b : layout.scope.identity) b = in.le<std::uint8_t>();
    const auto count = in.le<std::uint32_t>();
    if (!count || count > HousingLayouts::max_objects) return false;
    std::set<std::string> serials;
    for (std::uint32_t i = 0; i < count; ++i) {
        HousingPose p;
        p.item = in.le<std::uint32_t>();
        p.kind = in.le<std::uint32_t>();
        p.serial = in.fixed_string(17);
        p.heading = in.f32();
        p.pitch = in.f32();
        p.roll = in.f32();
        p.scale = in.f32();
        p.position = {in.f32(), in.f32(), in.f32()};
        if (!valid(p) || !serials.insert(p.serial).second ||
            (!layout.poses.empty() && layout.poses.back().item >= p.item)) return false;
        layout.poses.push_back(std::move(p));
    }
    return true;
}

bool same_instance(const HousingPose& a, const HousingPose& b) {
    return a.item == b.item && a.kind == b.kind && a.serial == b.serial;
}

} // namespace

std::optional<HousingScope> housing_scope(const RealEstateManager& manager, const glm::vec3& world,
                                          std::uint16_t zone, std::uint16_t instance, std::string_view character,
                                          std::optional<std::uint32_t> guild) {
    const auto& occ = manager.occupancy();
    const auto* plot = manager.record(occ.yard);
    const auto* room = manager.record(occ.current);
    if (!plot || !room || !zone || character.empty() || occ.root == kReNone ||
        occ.current != manager.current_at(true, world_to_server(world)) ||
        manager.find_up(room, kReOwnerMask) != plot ||
        (occ.current != occ.yard && (occ.current != occ.house || !re_is_house_type(manager.record_type(occ.current)))))
        return {};
    const auto type = manager.record_type(occ.yard);
    if (!re_is_owner_type(type)) return {};
    if (type == net::ReType::GuildPlot &&
        (!guild || plot->guild_id < 0 || static_cast<std::uint32_t>(plot->guild_id) != *guild)) return {};
    bool allowed = iequals(plot->owner, character);
    // As for /outputfile guildhall, with Move Item specifically. Do not infer extra permissions from guild rank.
    if (!allowed) {
        if (const auto* access = manager.access(occ.yard)) {
            std::uint32_t group = 0;
            for (const auto& member : access->members)
                if (iequals(member.name, character)) group = member.group;
            for (const auto& entry : access->groups)
                if (entry.group == group && (entry.bits & net::kReAccessMoveItem)) allowed = true;
        }
    }
    if (!allowed) return {};
    // Numeric ids can be reused. Include both the plot and the room's stable identifiers, never a mutable title.
    ByteWriter key;
    key.le(zone);
    key.le(instance);
    key.le(occ.root);
    for (const auto* record : {plot, room}) {
        key.le(record->parent);
        key.le(record->definition);
        key.le(record->guild_id);
        key.le(static_cast<std::uint32_t>(manager.record_type(record->id)));
        key.fixed_string(record->owner, record->owner.size() + 1);
        key.fixed_string(record->address, record->address.size() + 1);
    }
    return HousingScope{occ.yard, occ.current, room->definition, sha256(key.data())};
}

bool HousingPose::matches(const net::RePlacedItem& obj) const {
    return obj.item_id == item && obj.key == serial && obj.heading == heading && obj.pitch == pitch &&
           obj.roll == roll && obj.scale == scale && obj.server_pos == position;
}

bool housing_pose_current(const RealEstateManager& manager, HousingScope scope, const HousingPose& pose) {
    const auto* placed = manager.placed(scope.estate, pose.item);
    const auto* rows = manager.summary(scope.estate);
    if (!placed || !rows || !movable(*placed) || !pose.matches(*placed)) return false;
    bool found = false;
    for (const auto& row : rows->rows) {
        if (row.re != scope.estate || (row.item_id != pose.item && row.item.serial != pose.serial)) continue;
        if (found || !row.placed || row.item_id != pose.item || row.item.id != pose.kind ||
            row.item.serial != pose.serial || !row.item.placeable_flags()) return false;
        found = true;
    }
    return found;
}

HousingLayout capture_housing(const RealEstateManager& manager, HousingScope scope) {
    HousingLayout layout{scope, {}};
    const auto* summary = manager.summary(scope.estate);
    if (!summary) return layout;
    std::map<std::uint32_t, const net::ReItemRow*> rows;
    std::set<std::string> serials;
    for (const auto& row : summary->rows) {
        if (row.re != scope.estate || row.item.serial.empty()) continue;
        if (!rows.emplace(row.item_id, &row).second || !serials.insert(row.item.serial).second) return {scope, {}};
    }
    for (const auto& obj : manager.placed_items()) {
        if (obj.re != scope.estate || !movable(obj)) continue;
        const auto found = rows.find(obj.item_id);
        if (found == rows.end()) continue;
        const auto& row = *found->second;
        if (!row.placed || !row.item.placeable_flags() || row.item.serial != obj.key) continue;
        HousingPose pose{obj.item_id, row.item.id, obj.key, obj.heading, obj.pitch, obj.roll, obj.scale, obj.server_pos};
        if (valid(pose)) layout.poses.push_back(std::move(pose));
        if (layout.poses.size() > HousingLayouts::max_objects) return {scope, {}};
    }
    std::sort(layout.poses.begin(), layout.poses.end(), [](const auto& a, const auto& b) { return a.item < b.item; });
    return layout;
}

HousingPlan HousingLayouts::plan(std::string_view name, const HousingLayout& current) const {
    HousingPlan result;
    const auto entry = named.find(std::string(name));
    const auto* target = name.empty() && undo ? &undo->before : entry != named.end() ? &entry->second : nullptr;
    if (!target || target->scope != current.scope) return result;
    result.before.scope = result.after.scope = current.scope;
    for (std::size_t i = 0; i < target->poses.size(); ++i) {
        const auto& pose = target->poses[i];
        const auto it = std::lower_bound(current.poses.begin(), current.poses.end(), pose.item,
                                         [](const auto& p, auto id) { return p.item < id; });
        if (it != current.poses.end() && *it == pose) continue;
        if (it == current.poses.end() || !same_instance(*it, pose) || (name.empty() && *it != undo->after.poses[i])) {
            ++result.skipped;
            continue;
        }
        result.before.poses.push_back(*it);
        result.after.poses.push_back(pose);
    }
    return result;
}

bool HousingLayouts::valid_name(std::string_view name) {
    return !name.empty() && name.size() <= 32 && name.front() != ' ' && name.back() != ' ' &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_") == name.npos;
}

std::string HousingLayouts::serialize() const {
    ByteWriter out;
    out.fixed_string("HSL1", 5);
    out.le(static_cast<std::uint32_t>(named.size()));
    for (const auto& [name, layout] : named) {
        out.fixed_string(name, 33);
        write_layout(out, layout);
    }
    out.le<std::uint8_t>(undo ? 1 : 0);
    if (undo) {
        write_layout(out, undo->before);
        write_layout(out, undo->after);
    }
    const auto bytes = out.take();
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::optional<HousingLayouts> HousingLayouts::parse(std::string_view bytes) {
    try {
        ByteReader in(bytes.data(), bytes.size());
        if (in.fixed_string(5) != "HSL1") return {};
        const auto count = in.le<std::uint32_t>();
        if (count > max_layouts) return {};
        HousingLayouts result;
        for (std::uint32_t i = 0; i < count; ++i) {
            auto name = in.fixed_string(33);
            if (!valid_name(name) || result.named.contains(name) || !read_layout(in, result.named[name])) return {};
        }
        const auto has_undo = in.le<std::uint8_t>();
        if (has_undo > 1) return {};
        if (has_undo) {
            auto& plan = result.undo.emplace();
            if (!read_layout(in, plan.before) || !read_layout(in, plan.after) ||
                plan.before.scope != plan.after.scope || plan.before.poses.size() != plan.after.poses.size()) return {};
            for (std::size_t i = 0; i < plan.before.poses.size(); ++i)
                if (!same_instance(plan.before.poses[i], plan.after.poses[i])) return {};
        }
        if (!in.empty()) return {};
        return result;
    } catch (const std::out_of_range&) {
        return {};
    }
}

} // namespace hailstone::game
