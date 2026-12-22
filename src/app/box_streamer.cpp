#include "app/box_streamer.h"

#include <algorithm>
#include <limits>

#include "game/spells.h"
#include "net/aa_packets.h"
#include "net/forwarding.h"
#include "net/game_connection.h"
#include "net/notice_packets.h"
#include "net/opcodes.h"
#include "net/spell_packets.h"
#include "net/tribute_packets.h"
#include "net/zone_packets.h"

namespace hailstone::app {

namespace {

// The spawn a position update moves, for the opcodes coalesced while unattached.
std::optional<std::uint16_t> position_spawn(const net::AppPacket& p) {
    switch (net::from_wire(p.opcode)) {
    case net::Op::ClientUpdate:
    case net::Op::MobUpdate:
        if (auto u = net::decode_spawn_position_update(p)) return u->spawn_id;
        return std::nullopt;
    case net::Op::NPCMoveUpdate:
        if (auto u = net::decode_npc_move_update(p)) return u->spawn_id;
        return std::nullopt;
    default: return std::nullopt;
    }
}

} // namespace

void BoxStreamer::packet(net::box::Stream stream, const net::AppPacket& p, std::uint32_t zone_generation) {
    if (!opt_.send) return;
    // A new zone: what was gathered in the old one goes in its own generation, and its positions are dropped. (Kept
    // with no watch too: the own state's header carries it.)
    if (zone_generation != generation_) {
        send_batch();
        clear_positions();
        generation_ = zone_generation;
    }
    if (watch_ == net::box::Watch::None) return;
    if (!net::forwarded(net::forward_rule_for_wire(p.opcode), attached())) return;
    if (!attached()) {
        if (const auto spawn = position_spawn(p)) {
            hold_position(*spawn, stream, p);
            return;
        }
        // A spawn gone (or its id given to a new one) takes its held position with it: a later update of the old
        // spawn must not move the new one.
        if (net::from_wire(p.opcode) == net::Op::DeleteSpawn)
            if (const auto id = net::decode_delete_spawn(p)) drop_position(static_cast<std::uint16_t>(*id));
    }
    batch_.push_back({stream, p});
}

void BoxStreamer::set_watch(net::box::Watch watch) {
    if (watch == watch_) return;
    watch_ = watch;
    // Attached: the ring first, which holds whatever was made before; not attached, no chat goes.
    ring_pending_ = attached();
    chat_pending_.clear();
    if (watch_ == net::box::Watch::None) {
        batch_.clear();
        clear_positions();
    }
    // Attaching: the held positions go now, ahead of what comes uncoalesced.
    if (attached()) take_positions();
}

void BoxStreamer::take_positions() {
    for (auto& h : positions_) batch_.push_back(std::move(h.packet));
    clear_positions();
}

void BoxStreamer::hold_position(std::uint16_t spawn, net::box::Stream stream, const net::AppPacket& p) {
    if (position_at_.empty()) position_at_.assign(std::size_t{65536}, kNoPosition);
    const std::uint16_t at = position_at_[spawn];
    if (at != kNoPosition) {
        HeldPosition& h = positions_[at];
        h.packet.stream = stream;
        h.packet.packet = p; // (into the held one's buffer)
        return;
    }
    if (positions_.size() >= kNoPosition) return; // (more held than spawns can be: not reached)
    position_at_[spawn] = static_cast<std::uint16_t>(positions_.size());
    positions_.push_back({spawn, {stream, p}});
}

void BoxStreamer::drop_position(std::uint16_t spawn) {
    if (position_at_.empty()) return;
    const std::uint16_t at = position_at_[spawn];
    if (at == kNoPosition) return;
    // The last one takes its place.
    if (at + std::size_t{1} != positions_.size()) {
        positions_[at] = std::move(positions_.back());
        position_at_[positions_[at].spawn] = at;
    }
    positions_.pop_back();
    position_at_[spawn] = kNoPosition;
}

void BoxStreamer::clear_positions() {
    for (const auto& h : positions_) position_at_[h.spawn] = kNoPosition;
    positions_.clear();
}

void BoxStreamer::send_batch() {
    if (batch_.empty() || !opt_.send) {
        batch_.clear();
        return;
    }
    net::box::Header h;
    h.epoch = opt_.epoch;
    h.zone_generation = generation_;
    // Split where one message would pass the limit; a packet larger than a whole message cannot arrive (the session
    // refuses payloads that size), but is sent alone rather than lost.
    std::size_t start = 0;
    while (start < batch_.size()) {
        std::size_t end = start;
        std::size_t size = net::box::kHeaderSize + 4;
        while (end < batch_.size()) {
            const std::size_t add = net::box::kPacketOverhead + batch_[end].packet.data.size();
            if (end > start && size + add > net::box::kMaxMessage) break;
            size += add;
            ++end;
        }
        h.sequence = sequence_++;
        opt_.send(net::box::encode_packets(h, std::span(batch_).subspan(start, end - start)));
        start = end;
    }
    batch_.clear();
}

void BoxStreamer::send_catchup(Clock::time_point now, const net::box::OwnState& own,
                               std::span<const net::box::StreamPacket> packets, std::uint32_t zone_generation) {
    if (!opt_.send) return;
    // What was gathered before it goes first, numbered before the catch-up's end; nothing is held back after it.
    // The possessions wait for after it: ahead of the catch-up a display has no copy to give them to, and takes them
    // for a gap (a resync). They are sent again right after it.
    possessions_pending_ = false;
    own_sent_ = own; // (the own state likewise: a watch asks for it again, and it goes after the catch-up)
    // And the chat: ahead of the catch-up a display has nothing to give it to. The ring goes after it.
    ring_pending_ = false;
    chat_pending_.clear();
    take_positions();
    flush(now, own);
    net::box::Header h;
    h.epoch = opt_.epoch;
    h.zone_generation = zone_generation;
    for (auto& m : net::box::encode_catchup(h, packets, sequence_)) opt_.send(std::move(m));
    generation_ = zone_generation;
    own_sent_.reset(); // a copy built from nothing has none, and has it at once
    own_due_ = {};
    possessions_pending_ = possessions_.has_value(); // nor the possessions
    possessions_due_ = {};
    ring_pending_ = attached(); // nor the chat it was shown
    flush(now, own);
}

void BoxStreamer::chat(net::ChatEvent line) {
    const std::uint64_t number = ++chat_number_;
    auto& ring = chat_ring_[static_cast<std::size_t>(line.kind)];
    if (ring.size() >= kChatRingPerKind) ring.pop_front();
    net::box::ChatLine kept{number, line};
    kept.event.speech = {};
    ring.push_back(std::move(kept));
    // (the ring, when it is due, already holds this one)
    if (attached() && opt_.send && !ring_pending_) chat_pending_.push_back({number, std::move(line)});
}

std::vector<net::box::ChatLine> BoxStreamer::chat_ring() const {
    std::vector<net::box::ChatLine> out;
    for (const auto& ring : chat_ring_) out.insert(out.end(), ring.begin(), ring.end());
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.number < b.number; });
    return out;
}

bool BoxStreamer::send_ui(const std::function<std::vector<std::byte>(net::box::Header)>& encode) {
    if (!attached() || !opt_.send) return false;
    net::box::Header h;
    h.epoch = opt_.epoch;
    h.zone_generation = generation_;
    h.sequence = sequence_++;
    opt_.send(encode(h));
    return true;
}

void BoxStreamer::send_chat() {
    std::vector<net::box::ChatLine> lines;
    if (std::exchange(ring_pending_, false)) {
        lines = chat_ring();
        chat_pending_.clear();
    } else {
        lines.swap(chat_pending_);
    }
    if (lines.empty()) return;
    net::box::Header h;
    h.epoch = opt_.epoch;
    h.zone_generation = generation_;
    // Split where one message would pass the limit (a line alone never does: its strings are bounded).
    std::size_t start = 0;
    while (start < lines.size()) {
        std::size_t end = start;
        std::size_t size = net::box::kHeaderSize + 4;
        while (end < lines.size()) {
            const std::size_t add = net::box::chat_line_size(lines[end]);
            if (end > start && size + add > net::box::kMaxMessage) break;
            size += add;
            ++end;
        }
        h.sequence = sequence_++;
        opt_.send(net::box::encode_chat_lines(h, std::span(lines).subspan(start, end - start)));
        start = end;
    }
}

void BoxStreamer::request_attach() {
    if (!opt_.send) return;
    net::box::Header h;
    h.epoch = opt_.epoch;
    h.zone_generation = generation_;
    opt_.send(net::box::encode_attach_request(h)); // (no sequence of the stream's spent: it is not one of its messages)
}

void BoxStreamer::flush(Clock::time_point now, const net::box::OwnState& own) {
    if (!opt_.send) return;
    if (!positions_.empty() && now >= positions_due_) {
        take_positions();
        positions_due_ = now + opt_.position_interval;
    }
    send_batch();
    send_chat();
    if (own_sent_ != own && (attached() || now >= own_due_)) {
        net::box::Header h;
        h.epoch = opt_.epoch;
        h.zone_generation = generation_;
        h.sequence = sequence_++;
        opt_.send(net::box::encode_own_state(h, own));
        own_sent_ = own;
        own_due_ = now + opt_.own_interval;
    }
    if (possessions_pending_ && possessions_ && watch_ != net::box::Watch::None &&
        (attached() || now >= possessions_due_)) {
        net::box::Header h;
        h.epoch = opt_.epoch;
        h.zone_generation = generation_;
        h.sequence = sequence_++;
        opt_.send(net::box::encode_possessions(h, *possessions_));
        possessions_pending_ = false;
        possessions_due_ = now + opt_.own_interval;
    }
}

void BoxStreamer::set_possessions(net::box::Possessions possessions) {
    if (possessions_ == possessions) return;
    possessions_ = std::move(possessions);
    possessions_pending_ = true;
}

std::vector<net::box::StreamPacket> live_catchup_packets(const net::GameConnection& conn, std::int64_t unix_now,
                                                         std::int64_t now_ms) {
    std::vector<net::box::StreamPacket> out;
    auto add = [&](net::AppPacket p) { out.push_back({net::box::Stream::Zone, std::move(p)}); };
    if (const auto tod = conn.current_time_of_day()) add(net::encode(*tod));
    const game::AltAdvState& aa = conn.alt_adv();
    for (const auto& [id, ability] : aa.table) add(net::encode_send_aa_table(ability));
    if (!aa.owned.empty() || aa.spent != 0) {
        net::RespondAA r;
        r.spent = aa.spent;
        r.assigned = aa.assigned;
        r.owned = aa.owned;
        add(net::encode(r));
    }
    if (!aa.table.empty() || aa.points != 0 || aa.exp != 0 || aa.percent != 0) {
        net::AAExpUpdate u;
        u.exp = aa.exp;
        u.points = aa.points;
        u.percent = aa.percent;
        add(net::encode(u));
    }
    // A timer's start on our clock, as AltAdvState::set_timer reads it back: begin + (the copy's now - server_now).
    if (aa.timers_seen && unix_now >= 0 && unix_now <= std::numeric_limits<std::uint32_t>::max()) {
        for (std::size_t i = 0; i < aa.timers.size(); ++i) {
            const std::int64_t started = aa.timers[i];
            if (started <= 0 || started > std::numeric_limits<std::uint32_t>::max()) continue;
            net::AATimer t;
            t.timer = static_cast<std::uint32_t>(i);
            t.begin = static_cast<std::uint32_t>(started);
            t.server_now = static_cast<std::uint32_t>(unix_now);
            add(net::encode(t));
        }
    }
    // Every buff slot: the copy's profile may hold buffs that have since faded, so an empty slot is removed.
    const std::uint32_t me = conn.world().player_id;
    if (me != 0) {
        const auto& buffs = conn.spell_state().buffs;
        for (std::size_t slot = 0; slot < buffs.size(); ++slot) {
            const game::BuffSlot& b = buffs[slot];
            net::BuffPacket p;
            p.entity_id = me;
            p.slot = static_cast<std::uint32_t>(slot);
            if (b.empty()) {
                p.fade = 1;
                p.buff.spell_id = 0xffffffffu;
            } else {
                p.fade = 0;
                p.buff.effect_type = b.effect_type;
                p.buff.level = b.level;
                p.buff.bard_modifier = b.modifier;
                p.buff.spell_id = b.spell;
                p.buff.duration = game::buff_tics_left(b.tics, b.received_ms, now_ms);
                p.buff.caster_id = b.caster_id;
                p.buff.num_hits = b.num_hits;
                for (std::size_t k = 0; k < b.slot_data.size(); ++k) p.buff.slot_data[k] = b.slot_data[k];
            }
            add(net::encode(p));
        }
    }
    // The target's and the pet's buff windows, whole lists with each buff's time left now.
    auto buff_window = [&](std::uint32_t entity, const std::vector<std::pair<std::uint32_t, game::BuffSlot>>& list,
                           net::Op op) {
        net::BuffIcons icons;
        icons.entity_id = entity;
        icons.all_buffs = 1;
        for (const auto& [slot, b] : list) {
            net::BuffIconEntry e;
            e.slot = slot;
            e.spell_id = b.spell;
            e.tics = game::buff_tics_left(b.tics, b.received_ms, now_ms);
            e.num_hits = b.num_hits;
            e.caster = b.caster_name;
            icons.entries.push_back(std::move(e));
        }
        net::AppPacket p = net::encode(icons, true); // (OP_PetBuffWindow has OP_TargetBuffs' layout)
        p.opcode = net::to_wire(op);
        add(std::move(p));
    };
    const game::SpellState& spells = conn.spell_state();
    if (spells.target_buffs_entity != 0) buff_window(spells.target_buffs_entity, spells.target_buffs, net::Op::TargetBuffs);
    if (conn.pets().focused != 0) buff_window(conn.pets().focused, conn.pet_buffs(), net::Op::PetBuffWindow);
    // Timers kept as the Unix second they are ready: the seconds left now, which the copy adds to its own clock.
    if (unix_now >= 0 && unix_now <= std::numeric_limits<std::uint32_t>::max()) {
        const auto now_s = static_cast<std::uint32_t>(unix_now);
        for (std::size_t i = 0; i < spells.discipline_ready.size(); ++i)
            if (spells.discipline_ready[i] > now_s)
                add(net::encode(net::DisciplineTimer{static_cast<std::uint32_t>(i), spells.discipline_ready[i] - now_s}));
        // The copy reads it back as its now - start + end (game::mechanics::gems::linked_reuse_ready).
        for (std::size_t i = 1; i < spells.linked_ready.size(); ++i)
            if (spells.linked_ready[i] > now_s)
                add(net::encode(net::LinkedReuse{static_cast<std::uint32_t>(i), spells.linked_ready[i], now_s}));
        // The item recast types, with ignore_casting so the copy takes them with no item being cast. Each item's own
        // timer is in its inventory header, which the possessions carry.
        for (std::int32_t type = 0; type < 100; ++type) {
            const std::uint32_t ready = conn.item_recast_type_timer(type);
            if (ready <= now_s) continue;
            net::ItemRecastDelay d;
            d.delay_s = ready - now_s;
            d.type = static_cast<std::uint32_t>(type);
            d.ignore_casting = true;
            add(net::encode(d));
        }
    }
    const auto& tribute = conn.tribute();
    if (tribute.timer_ms != 0 || tribute.timer_at != 0) {
        const std::int64_t left = tribute.time_left(now_ms);
        add(net::encode_tribute_timer(static_cast<std::uint32_t>(
            std::clamp<std::int64_t>(left, 0, std::numeric_limits<std::uint32_t>::max()))));
    }
    return out;
}

} // namespace hailstone::app
