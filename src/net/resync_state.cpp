#include "net/resync_state.h"

#include <algorithm>

namespace hailstone::net {

std::uint32_t resync_id_hash(std::vector<std::uint32_t> ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::uint32_t h = 2166136261u;
    for (const auto id : ids)
        for (int i = 0; i < 4; ++i) {
            h ^= (id >> (8 * i)) & 0xffu;
            h *= 16777619u;
        }
    return h;
}

const char* to_string(ResyncClose c) {
    switch (c) {
    case ResyncClose::End: return "end";
    case ResyncClose::TimedOut: return "timed out";
    case ResyncClose::Superseded: return "superseded";
    case ResyncClose::Left: return "left";
    }
    return "?";
}

std::optional<ResyncSummary> ResyncState::close(ResyncClose why) {
    if (!open_) return std::nullopt;
    ResyncSummary s = open_->summary;
    s.closed = why;
    open_.reset();
    return s;
}

std::optional<ResyncSummary> ResyncState::begin(const ResumePacket& v, Clock::time_point now) {
    auto old = close(ResyncClose::Superseded);
    Open o;
    o.summary.resync_id = v.resync_id;
    o.summary.scope = v.scope;
    o.summary.reason = v.resync_reason;
    o.summary.announced = v.spawn_count;
    o.opened = now;
    open_ = std::move(o);
    return old;
}

void ResyncState::spawn_record(std::uint32_t id, ResyncRecord how) {
    if (!open_) return;
    auto& s = open_->summary;
    ++s.records;
    switch (how) {
    case ResyncRecord::InPlace: ++s.in_place; break;
    case ResyncRecord::Replaced: ++s.replaced; break;
    case ResyncRecord::Added: ++s.added; break;
    }
    open_->spawns.insert(id);
}

void ResyncState::spawn_deleted(std::uint32_t id) {
    if (!open_) return;
    ++open_->summary.deleted;
    open_->spawns.erase(id);
}

void ResyncState::door(std::uint32_t id) {
    if (open_) open_->doors.insert(id);
}

void ResyncState::object(std::uint32_t drop_id) {
    if (open_) open_->objects.insert(drop_id);
}

std::optional<ResyncSummary> ResyncState::expire(Clock::time_point now) {
    if (!open_ || now - open_->opened < kOpenLimit) return std::nullopt;
    return close(ResyncClose::TimedOut);
}

std::optional<ResyncSummary> ResyncState::abandon() { return close(ResyncClose::Left); }

std::optional<ResyncState::Sweep> ResyncState::end(const ResumePacket& v, Clock::time_point now, const Tables& tables) {
    if (!open_ || v.resync_id != open_->summary.resync_id) return std::nullopt;
    Sweep out;
    if (auto timed_out = expire(now)) {
        out.summary = *timed_out;
        return out;
    }
    const Open& o = *open_;
    const std::uint32_t scope = o.summary.scope;
    std::vector<std::uint32_t> remaining;
    remaining.reserve(tables.spawns.size());
    for (const auto id : tables.spawns) {
        const bool keep = !(scope & kResyncScopeSpawns) || o.spawns.contains(id) || id == tables.own ||
                          (tables.eye != 0 && id == tables.eye);
        if (keep) remaining.push_back(id);
        else out.spawns.push_back(id);
    }
    if (scope & kResyncScopeDoors)
        for (const auto id : tables.doors)
            if (!o.doors.contains(id)) out.doors.push_back(id);
    if (scope & kResyncScopeObjects)
        for (const auto id : tables.objects)
            if (!o.objects.contains(id)) out.objects.push_back(id);
    out.summary = *close(ResyncClose::End);
    auto& s = out.summary;
    s.swept_spawns = static_cast<std::uint32_t>(out.spawns.size());
    s.swept_doors = static_cast<std::uint32_t>(out.doors.size());
    s.swept_objects = static_cast<std::uint32_t>(out.objects.size());
    s.spawns_sent = v.spawns_sent;
    s.server_hash = v.id_hash;
    s.client_hash = resync_id_hash(std::move(remaining));
    s.count_matches = s.spawns_sent == s.records;
    s.hash_matches = s.server_hash == s.client_hash;
    return out;
}

} // namespace hailstone::net
