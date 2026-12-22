#include "net/box_catchup.h"

#include "net/group_packets.h"
#include "net/opcodes.h"
#include "net/zone_packets.h"

namespace hailstone::net::box {

namespace {

// opcode (16 bits) | spawn or slot (32) | sub-key (16): one key space for every opcode.
std::uint64_t make_key(std::uint16_t opcode, std::uint32_t a, std::uint16_t b = 0) {
    return (static_cast<std::uint64_t>(opcode) << 48) | (static_cast<std::uint64_t>(a) << 16) | b;
}

std::optional<std::uint32_t> spawn_of(const AppPacket& p) {
    switch (from_wire(p.opcode)) {
    case Op::ClientUpdate:
    case Op::MobUpdate:
        if (auto u = decode_spawn_position_update(p)) return u->spawn_id;
        break;
    case Op::NPCMoveUpdate:
        if (auto u = decode_npc_move_update(p)) return u->spawn_id;
        break;
    case Op::HPUpdate:
        if (auto u = decode_hp_update(p)) return static_cast<std::uint16_t>(u->spawn_id);
        break;
    case Op::MobHealth:
        if (auto u = decode_mob_health(p)) return u->spawn_id;
        break;
    case Op::Death:
        if (auto u = decode_death(p)) return u->spawn_id;
        break;
    case Op::Illusion:
        if (auto u = decode_illusion(p)) return u->spawn_id;
        break;
    case Op::ChangeSize:
        if (auto u = decode_change_size(p)) return u->spawn_id;
        break;
    default: break;
    }
    return std::nullopt;
}

} // namespace

std::optional<LogKeyValue> log_key(const AppPacket& p, const ForwardRule& rule) {
    switch (rule.key) {
    case LogKey::None: return std::nullopt;
    case LogKey::Connection: return LogKeyValue{make_key(p.opcode, 0), std::nullopt};
    case LogKey::Spawn:
        if (auto s = spawn_of(p)) return LogKeyValue{make_key(p.opcode, *s), *s};
        return std::nullopt;
    case LogKey::SpawnType:
        if (auto a = decode_spawn_appearance(p)) return LogKeyValue{make_key(p.opcode, a->spawn_id, a->type), a->spawn_id};
        return std::nullopt;
    case LogKey::SpawnSlot:
        if (auto w = decode_wear_change(p)) return LogKeyValue{make_key(p.opcode, w->spawn_id, w->slot), w->spawn_id};
        return std::nullopt;
    case LogKey::XTargetSlot:
        // EQEmu sends one slot at a time; a list of several is kept whole (it would wipe the others' keys).
        if (auto x = decode_xtarget_response(p); x && x->entries.size() == 1 && x->entries[0].slot >= 0)
            return LogKeyValue{make_key(p.opcode, static_cast<std::uint32_t>(x->entries[0].slot)), std::nullopt};
        return std::nullopt;
    }
    return std::nullopt;
}

void CatchupLog::erase(std::size_t i) {
    Entry& e = entries_[i];
    if (e.erased) return;
    e.erased = true;
    --live_;
    if (e.key) latest_.erase(*e.key);
}

void CatchupLog::compact() {
    // Erased entries are dropped once they are most of the list; the keys' indices follow.
    if (entries_.size() < 1024 || live_ * 2 > entries_.size()) return;
    std::vector<Entry> kept;
    kept.reserve(live_);
    latest_.clear();
    for (auto& e : entries_) {
        if (e.erased) continue;
        if (e.key) latest_[*e.key] = kept.size();
        kept.push_back(std::move(e));
    }
    entries_ = std::move(kept);
}

void CatchupLog::record(Stream stream, const AppPacket& p, std::uint32_t zone_generation) {
    if (any_ && zone_generation != generation_) {
        for (std::size_t i = 0; i < entries_.size(); ++i)
            if (entries_[i].scope == LogScope::Zone) erase(i);
    }
    any_ = true;
    generation_ = zone_generation;
    const ForwardRule rule = forward_rule_for_wire(p.opcode);
    if (rule.log != LogPolicy::Keep && rule.log != LogPolicy::Latest) return;
    if (rule.cls != ForwardClass::State && rule.cls != ForwardClass::Unknown) return;
    // A spawn gone: its keyed entries go too (its last position, hit points, appearance).
    if (from_wire(p.opcode) == Op::DeleteSpawn) {
        if (auto id = decode_delete_spawn(p))
            for (std::size_t i = 0; i < entries_.size(); ++i)
                if (!entries_[i].erased && entries_[i].spawn == *id) erase(i);
    }
    Entry e;
    e.packet = {stream, p};
    e.scope = rule.scope;
    if (rule.log == LogPolicy::Latest) {
        if (auto k = log_key(p, rule)) {
            e.key = k->key;
            e.spawn = k->spawn;
            if (auto it = latest_.find(k->key); it != latest_.end()) erase(it->second);
            latest_[k->key] = entries_.size();
        }
    }
    entries_.push_back(std::move(e));
    ++live_;
    compact();
}

std::vector<StreamPacket> CatchupLog::packets() const {
    std::vector<StreamPacket> out;
    out.reserve(live_);
    for (const auto& e : entries_)
        if (!e.erased) out.push_back(e.packet);
    return out;
}

void CatchupLog::clear() {
    entries_.clear();
    latest_.clear();
    live_ = 0;
    any_ = false;
}

} // namespace hailstone::net::box
