// Written from EQEmu rof2.cpp / rof2_structs.h (read as reference, no code
// copied) and the original's readers and writers
// (EQSwitch::LoadSwitchSounds, EQSwitch::UseSwitch, CEverQuest::LMouseUp).

#include "net/door_packets.h"

#include <algorithm>
#include <cmath>

#include "net/opcodes.h"
#include "net/packet_io.h"

namespace hailstone::net {

using detail::decode_with;
using detail::write_cstring;

namespace {

bool valid_actor_name(std::string_view name) {
    return !name.empty() && std::ranges::all_of(name, [](unsigned char c) {
        return c >= 32 && c < 127 && c != '/' && c != '\\' && c != ':';
    });
}

bool valid_coordinate(float v) { return std::isfinite(v) && std::abs(v) <= 1.0e6f; }

DoorRecord read_door(ByteReader& r) {
    DoorRecord d;
    d.name = r.fixed_string(32);
    d.y = r.f32();
    d.x = r.f32();
    d.z = r.f32();
    d.heading = r.f32();
    d.incline = r.le<std::int32_t>();
    d.size = r.le<std::uint16_t>();
    d.unknown54 = r.le<std::uint16_t>();
    d.unknown56 = r.le<std::uint32_t>();
    d.door_id = r.le<std::uint8_t>();
    d.open_type = r.le<std::uint8_t>();
    d.state_at_spawn = r.le<std::uint8_t>();
    d.invert_state = r.le<std::uint8_t>();
    d.door_param = r.le<std::int32_t>();
    d.adventure_door_id = r.le<std::int32_t>();
    d.dyn_door_id = r.le<std::int32_t>();
    d.real_estate_door_id = r.le<std::int32_t>();
    d.has_script = r.le<std::uint8_t>();
    d.usable = r.le<std::uint8_t>();
    d.remain_open = r.le<std::uint8_t>();
    d.visible = r.le<std::uint8_t>();
    d.heading_changed = r.le<std::uint8_t>();
    d.unknown85 = r.le<std::uint8_t>();
    d.unknown86 = r.le<std::uint8_t>();
    d.unknown87 = r.le<std::uint8_t>();
    d.top_speed1 = r.f32();
    d.top_speed2 = r.f32();
    d.stamp_time = r.le<std::uint8_t>();
    for (auto& b : d.unknown97) b = r.le<std::uint8_t>();
    return d;
}

void write_door(ByteWriter& w, const DoorRecord& d) {
    w.fixed_string(d.name, 32);
    w.f32(d.y);
    w.f32(d.x);
    w.f32(d.z);
    w.f32(d.heading);
    w.le(d.incline);
    w.le(d.size);
    w.le(d.unknown54);
    w.le(d.unknown56);
    w.le(d.door_id);
    w.le(d.open_type);
    w.le(d.state_at_spawn);
    w.le(d.invert_state);
    w.le(d.door_param);
    w.le(d.adventure_door_id);
    w.le(d.dyn_door_id);
    w.le(d.real_estate_door_id);
    w.le(d.has_script);
    w.le(d.usable);
    w.le(d.remain_open);
    w.le(d.visible);
    w.le(d.heading_changed);
    w.le(d.unknown85);
    w.le(d.unknown86);
    w.le(d.unknown87);
    w.f32(d.top_speed1);
    w.f32(d.top_speed2);
    w.le(d.stamp_time);
    for (auto b : d.unknown97) w.le(b);
}

} // namespace

std::optional<std::vector<DoorRecord>> decode_spawn_doors(const AppPacket& p) {
    return decode_with(p, [&](ByteReader& r) {
        std::vector<DoorRecord> out;
        std::size_t count = p.data.size() / kDoorRecordSize;
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i) out.push_back(read_door(r));
        return out;
    });
}

AppPacket encode_spawn_doors(const std::vector<DoorRecord>& doors) {
    ByteWriter w;
    for (const auto& d : doors) write_door(w, d);
    return make_packet(Op::SpawnDoor, std::move(w));
}

std::optional<DoorRecord> decode_door_definition(const AppPacket& p) {
    if (p.data.size() != kDoorRecordSize) return std::nullopt;
    auto d = decode_with(p, read_door);
    if (!d || (p.opcode == kOpDoorDefinition && d->visible == 0)) return d;
    if ((!valid_actor_name(d->name) && !(d->open_type == 0x35 && d->name.empty())) ||
        !valid_coordinate(d->x) || !valid_coordinate(d->y) || !valid_coordinate(d->z) ||
        !valid_coordinate(d->heading) || !valid_coordinate(d->top_speed1) || !valid_coordinate(d->top_speed2) ||
        d->state_at_spawn > 4 || d->invert_state > 4) return std::nullopt;
    return d;
}

std::optional<DoorSpell> decode_door_spell(const AppPacket& p) {
    if (p.data.size() != 8) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        const auto id = r.le<std::uint32_t>();
        if (id > 255) throw std::out_of_range("invalid door id");
        return DoorSpell{static_cast<std::uint8_t>(id), r.le<std::int32_t>()};
    });
}

std::optional<std::string> decode_door_text(const AppPacket& p) {
    if (p.data.empty() || p.data.size() > 1024) return std::nullopt;
    return decode_with(p, [](ByteReader& r) { return r.cstring(); });
}

AppPacket encode(const ClickDoor& v) {
    ByteWriter w;
    w.le(v.door_id);
    w.zeros(3);
    w.le(v.pick_skill);
    w.le(v.item_id);
    w.le(v.player_id);
    return make_packet(Op::ClickDoor, std::move(w));
}

std::optional<ClickDoor> decode_click_door(const AppPacket& p) {
    if (p.data.size() != kClickDoorSize) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        ClickDoor v;
        v.door_id = r.le<std::uint8_t>();
        r.skip(3);
        v.pick_skill = r.le<std::int32_t>();
        v.item_id = r.le<std::uint32_t>();
        v.player_id = r.le<std::uint32_t>();
        return v;
    });
}

AppPacket encode(const MoveDoor& v) {
    ByteWriter w;
    w.le(v.door_id);
    w.le(v.action);
    return make_packet(Op::MoveDoor, std::move(w));
}

std::optional<MoveDoor> decode_move_door(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        MoveDoor v;
        v.door_id = r.le<std::uint8_t>();
        v.action = r.le<std::uint8_t>();
        return v;
    });
}

AppPacket encode(const GroundObject& v) {
    ByteWriter w;
    w.le(v.drop_id);
    write_cstring(w, v.name);
    w.le(v.zone_id);
    w.le(v.zone_instance);
    w.le(v.drop_id2);
    w.le(v.unknown);
    w.f32(v.heading);
    w.f32(v.tilt_x);
    w.f32(v.tilt_y);
    w.f32(v.size);
    w.f32(v.y);
    w.f32(v.x);
    w.f32(v.z);
    w.le(v.object_type);
    return make_packet(Op::GroundSpawn, std::move(w));
}

std::optional<GroundObject> decode_ground_object(const AppPacket& p) {
    return decode_with(p, [](ByteReader& r) {
        GroundObject v;
        v.drop_id = r.le<std::uint32_t>();
        v.name = r.cstring();
        v.zone_id = r.le<std::uint16_t>();
        v.zone_instance = r.le<std::uint16_t>();
        v.drop_id2 = r.le<std::uint32_t>();
        v.unknown = r.le<std::uint32_t>();
        v.heading = r.f32();
        v.tilt_x = r.f32();
        v.tilt_y = r.f32();
        v.size = r.f32();
        v.y = r.f32();
        v.x = r.f32();
        v.z = r.f32();
        v.object_type = r.le<std::int32_t>();
        return v;
    });
}

std::optional<LooseCoin> decode_loose_coin(const AppPacket& p) {
    if (p.data.size() != 112) return std::nullopt;
    auto coin = decode_with(p, [](ByteReader& r) {
        LooseCoin v;
        r.skip(8);
        for (auto& count : v.denominations) count = r.le<std::uint32_t>();
        v.pile_id = r.le<std::uint32_t>();
        r.skip(28);
        v.y = r.f32();
        v.x = r.f32();
        v.z = r.f32();
        v.heading = r.f32();
        r.skip(8);
        v.actor = r.fixed_string(32);
        return v;
    });
    if (!coin || !coin->pile_id || coin->actor.size() == 32 || !valid_actor_name(coin->actor) ||
        !valid_coordinate(coin->x) || !valid_coordinate(coin->y) || !valid_coordinate(coin->z) ||
        !valid_coordinate(coin->heading)) return std::nullopt;
    return coin;
}

std::optional<LooseCoinRemoved> decode_loose_coin_removed(const AppPacket& p) {
    if (p.data.size() != 8) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        return LooseCoinRemoved{r.le<std::uint32_t>(), r.le<std::uint32_t>()};
    });
}

std::optional<NamedSceneObject> decode_named_scene_object(const AppPacket& p) {
    if (p.data.size() != 88 && p.data.size() != 92) return std::nullopt;
    auto object = decode_with(p, [](ByteReader& r) {
        NamedSceneObject v;
        r.skip(16);
        v.name = r.fixed_string(20);
        v.actor = r.fixed_string(28);
        v.scale = r.f32();
        v.y = r.f32();
        v.x = r.f32();
        v.z = r.f32();
        v.heading = r.f32();
        v.pitch = r.f32();
        return v;
    });
    if (!object || object->name.size() == 20 || object->actor.size() == 28 || !valid_actor_name(object->actor) ||
        !valid_coordinate(object->x) || !valid_coordinate(object->y) || !valid_coordinate(object->z) ||
        !valid_coordinate(object->heading) || !valid_coordinate(object->pitch) || !std::isfinite(object->scale) ||
        object->scale > 1000.0f) return std::nullopt;
    if (object->scale <= 0.0f) object->scale = 1.0f;
    if (object->scale < 0.001f) return std::nullopt;
    return object;
}

std::optional<SplineControl> decode_spline_control(const AppPacket& p) {
    if (p.data.size() < 12 || p.data.size() > 56) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        SplineControl v;
        v.action = static_cast<SplineAction>(r.le<std::uint32_t>());
        v.target = r.le<std::uint32_t>();
        v.spline_id = r.le<std::uint32_t>();
        switch (v.action) {
        case SplineAction::Bind:
            v.option = r.le<std::uint8_t>();
            v.use_path_origin = r.le<std::uint8_t>() != 0;
            r.skip(2);
            v.binding_flags = r.le<std::uint32_t>();
            r.skip(4);
            v.distance = r.f32();
            break;
        case SplineAction::Unbind:
            break;
        case SplineAction::ShowSamples:
        case SplineAction::ShowControlPoints:
            v.option = r.le<std::uint8_t>();
            r.skip(7);
            v.sample = r.le<std::uint32_t>();
            r.skip(8);
            for (float& point : v.origin) point = r.f32();
            for (float& angle : v.rotation) angle = r.f32();
            if (!std::ranges::all_of(v.origin, valid_coordinate) || !std::ranges::all_of(v.rotation, valid_coordinate))
                throw std::out_of_range("invalid spline transform");
            break;
        case SplineAction::SetPaused:
        case SplineAction::SetDistance:
            r.skip(12);
            v.distance = r.f32();
            if (v.action == SplineAction::SetPaused) v.paused = r.le<std::uint8_t>() != 0;
            break;
        default:
            throw std::out_of_range("invalid spline action");
        }
        if (!valid_coordinate(v.distance)) throw std::out_of_range("invalid spline distance");
        return v;
    });
}

std::optional<std::vector<SplinePath>> decode_spline_paths(const AppPacket& p) {
    constexpr std::size_t kPointBytes = 36, kAttachmentBytes = 39;
    return decode_with(p, [](ByteReader& r) {
        const auto vector = [&] {
            std::array<float, 3> v{r.f32(), r.f32(), r.f32()};
            if (!std::ranges::all_of(v, valid_coordinate)) throw std::out_of_range("invalid spline vector");
            return v;
        };
        const auto count = [&](std::size_t minimum_bytes, std::uint32_t limit) {
            const auto value = r.le<std::uint32_t>();
            if (value > limit || value > r.remaining() / minimum_bytes) throw std::out_of_range("invalid spline count");
            return value;
        };
        const auto path_count = count(30, 256);
        std::vector<SplinePath> paths;
        paths.reserve(path_count);
        for (std::uint32_t i = 0; i < path_count; ++i) {
            if (r.cstring().size() > 127) throw std::out_of_range("invalid spline name");
            SplinePath path;
            path.id = r.le<std::uint32_t>();
            if (!path.id || std::ranges::find(paths, path.id, &SplinePath::id) != paths.end())
                throw std::out_of_range("invalid spline id");
            path.origin = vector();
            path.closing_distance = r.f32();
            path.loop = r.le<std::uint8_t>() != 0;
            if (!valid_coordinate(path.closing_distance) || path.closing_distance < 0)
                throw std::out_of_range("invalid spline loop length");
            const auto point_count = count(kPointBytes, 4096);
            path.points.reserve(point_count);
            for (std::uint32_t j = 0; j < point_count; ++j) {
                SplinePoint point;
                point.position = vector();
                point.speed = r.f32();
                r.skip(8);
                point.heading = r.f32();
                point.distance = r.f32();
                r.skip(4);
                if (!valid_coordinate(point.speed) || !valid_coordinate(point.heading) ||
                    !valid_coordinate(point.distance) || point.distance < 0 ||
                    (!path.points.empty() && point.distance < path.points.back().distance))
                    throw std::out_of_range("invalid spline point");
                path.points.push_back(point);
            }
            const auto mover_count = count(kAttachmentBytes, 4096);
            path.attachments.reserve(mover_count);
            for (std::uint32_t j = 0; j < mover_count; ++j) {
                SplineAttachment attachment;
                attachment.spawn_id = r.le<std::uint32_t>();
                attachment.use_path_origin = r.le<std::uint8_t>() != 0;
                r.skip(4);
                attachment.paused = r.le<std::uint8_t>() != 0;
                attachment.face_travel = r.le<std::uint8_t>() != 0;
                attachment.distance = r.f32();
                attachment.origin = vector();
                attachment.rotation = vector();
                if (!valid_coordinate(attachment.distance)) throw std::out_of_range("invalid spline start");
                path.attachments.push_back(attachment);
            }
            paths.push_back(std::move(path));
        }
        if (r.remaining() != 0) throw std::out_of_range("trailing spline data");
        return paths;
    });
}

AppPacket encode(const ClickObject& v) {
    ByteWriter w;
    w.le(v.drop_id);
    w.le(v.player_id);
    return make_packet(Op::ClickObject, std::move(w));
}

std::optional<ClickObject> decode_click_object(const AppPacket& p) {
    if (p.data.size() < kClickObjectSize) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        ClickObject v;
        v.drop_id = r.le<std::uint32_t>();
        v.player_id = r.le<std::uint32_t>();
        return v;
    });
}

AppPacket encode(const ClickObjectAction& v) {
    ByteWriter w;
    w.le(v.drop_id);
    w.le(v.unknown04);
    w.le(v.unknown08);
    w.le(v.type);
    w.le(v.unknown16);
    w.le(v.icon);
    w.le(v.unknown24);
    w.fixed_string(std::string_view(v.name).substr(0, 63), 64);
    return make_packet(Op::ClickObjectAction, std::move(w));
}

AppPacket encode(const ClearObject& v) {
    ByteWriter w;
    w.le(v.clear);
    for (int i = 0; i < 3; ++i) w.le(std::uint8_t{0});
    w.le(v.slot);
    return make_packet(Op::ClearObject, std::move(w));
}

std::optional<ClearObject> decode_clear_object(const AppPacket& p) {
    if (p.data.size() < kClearObjectSize) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        ClearObject v;
        v.clear = r.le<std::uint8_t>();
        r.skip(3);
        v.slot = r.le<std::int32_t>();
        return v;
    });
}

std::optional<ClickObjectAction> decode_click_object_action(const AppPacket& p) {
    if (p.data.size() != kClickObjectActionSize) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        ClickObjectAction v;
        v.drop_id = r.le<std::uint32_t>();
        v.unknown04 = r.le<std::int32_t>();
        v.unknown08 = r.le<std::int32_t>();
        v.type = r.le<std::uint32_t>();
        v.unknown16 = r.le<std::uint32_t>();
        v.icon = r.le<std::uint32_t>();
        v.unknown24 = r.le<std::uint32_t>();
        v.name = r.fixed_string(64);
        return v;
    });
}

AppPacket encode_close_object() { return make_empty(Op::ClickObjectAction); }

AppPacket encode(const TradeSkillCombine& v) {
    ByteWriter w;
    write_slot(w, v.container_slot);
    write_slot(w, v.guildtribute_slot);
    return make_packet(Op::TradeSkillCombine, std::move(w));
}

AppPacket encode(const RecipeFavorites& v) {
    ByteWriter w;
    w.le(v.object_type);
    w.le(v.container_id);
    for (std::size_t n = 0; n < 500; ++n) w.le<std::uint32_t>(n < v.recipes.size() ? v.recipes[n] : 0);
    return make_packet(Op::RecipesFavorite, std::move(w));
}

AppPacket encode(const RecipesSearch& v) {
    ByteWriter w;
    w.le(v.object_type);
    w.le(v.container_id);
    w.le(v.min_trivial);
    w.le(v.max_trivial);
    w.fixed_string(v.text.substr(0, 55), 56);
    w.le<std::uint32_t>(0x300);
    w.le<std::uint32_t>(0);
    return make_packet(Op::RecipesSearch, std::move(w));
}

std::optional<RecipeReply> decode_recipe_reply(const AppPacket& p) {
    if (p.data.size() < 84) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        RecipeReply v;
        v.object_type = r.le<std::uint32_t>();
        v.container_id = r.le<std::uint32_t>();
        v.component_count = r.le<std::uint32_t>();
        v.recipe_id = r.le<std::uint32_t>();
        v.trivial = r.le<std::uint32_t>();
        v.name = r.fixed_string(64);
        return v;
    });
}

AppPacket encode(const RecipeReply& v) {
    ByteWriter w;
    w.le(v.object_type);
    w.le(v.container_id);
    w.le(v.component_count);
    w.le(v.recipe_id);
    w.le(v.trivial);
    w.fixed_string(v.name.substr(0, 63), 64);
    return make_packet(Op::RecipeReply, std::move(w));
}

AppPacket encode_recipe_details_request(std::uint32_t recipe_id) {
    ByteWriter w;
    w.le(recipe_id);
    return make_packet(Op::RecipeDetails, std::move(w));
}

AppPacket encode_recipe_inspect_request(std::uint32_t recipe_id) {
    ByteWriter w;
    w.le(recipe_id);
    w.zeros(17 * sizeof(std::uint32_t));
    return make_packet(Op::TradeSkillRecipeInspect, std::move(w));
}

std::optional<RecipeDetails> decode_recipe_details(const AppPacket& p) {
    if (p.data.size() < 4) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        RecipeDetails v;
        v.recipe_id = r.be<std::uint32_t>();
        // Ten entries, as CTradeSkillWnd_HandleRecipeDetails (0x77dfd0) reads them: a big-endian 0xffffffff for an
        // unused one, else {item id, icon, name}. Whatever follows them is not read: EQEmu since #5100 appends the
        // recipe's trivial (big-endian u32) for a later client, and the trivial already came in OP_RecipeReply.
        for (int n = 0; n < 10 && r.remaining() >= 4; ++n) {
            const auto item = r.be<std::uint32_t>();
            if (item == 0xffffffffu) continue;
            RecipeComponent c;
            c.item_id = item;
            c.icon = r.be<std::uint32_t>();
            c.name = r.cstring();
            v.components.push_back(std::move(c));
        }
        return v;
    });
}

AppPacket encode(const RecipeDetails& v) {
    ByteWriter w;
    w.be<std::uint32_t>(v.recipe_id);
    for (std::size_t n = v.components.size(); n < 10; ++n) w.le<std::uint32_t>(0xffffffff);
    for (const auto& c : v.components) {
        w.be<std::uint32_t>(c.item_id);
        w.be<std::uint32_t>(c.icon);
        write_cstring(w, c.name);
    }
    return make_packet(Op::RecipeDetails, std::move(w));
}

AppPacket encode(const RecipeAutoCombine& v) {
    ByteWriter w;
    w.le(v.object_type);
    w.le(v.container_id);
    write_slot(w, v.container_slot);
    write_slot(w, v.other_slot);
    w.le(v.recipe_id);
    w.le(v.reply_code);
    return make_packet(Op::RecipeAutoCombine, std::move(w));
}

std::optional<RecipeAutoCombine> decode_recipe_auto_combine(const AppPacket& p) {
    if (p.data.size() < kRecipeAutoCombineSize) return std::nullopt;
    return decode_with(p, [](ByteReader& r) {
        RecipeAutoCombine v;
        v.object_type = r.le<std::uint32_t>();
        v.container_id = r.le<std::uint32_t>();
        v.container_slot = read_slot(r);
        v.other_slot = read_slot(r);
        v.recipe_id = r.le<std::uint32_t>();
        v.reply_code = r.le<std::uint32_t>();
        return v;
    });
}

} // namespace hailstone::net
