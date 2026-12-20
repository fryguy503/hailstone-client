#include "net/resume_packets.h"

#include <algorithm>
#include <span>

#include "core/byte_io.h"
#include "net/packet_io.h"

namespace hailstone::net {

using detail::decode_with;

namespace {

// nullopt for a host of 0 or more than 63 bytes (client-resume.md 4.1).
std::optional<ResumeTarget> read_target(ByteReader& r) {
    ResumeTarget t;
    t.role = r.le<std::uint8_t>();
    const auto len = r.le<std::uint8_t>();
    t.port = r.le<std::uint16_t>();
    if (len == 0 || len > kResumeHostMax) return std::nullopt;
    t.host = r.fixed_string(len);
    // client-resume.md 4.1: the host is 1-63 bytes with no NUL. fixed_string stops at the
    // first NUL, so a shorter string means the host held one: the target is bad.
    if (t.host.size() != len) return std::nullopt;
    return t;
}

void write_target(ByteWriter& w, const ResumeTarget& t) {
    const auto len = static_cast<std::uint8_t>(std::min(t.host.size(), kResumeHostMax));
    w.le<std::uint8_t>(t.role);
    w.le<std::uint8_t>(len);
    w.le<std::uint16_t>(t.port);
    w.bytes(std::as_bytes(std::span(t.host.data(), len)));
}

void read_token(ByteReader& r, ResumeToken& out) {
    const auto token = r.bytes(kResumeTokenSize);
    std::copy(token.begin(), token.end(), out.begin());
}

} // namespace

std::optional<ResumePacket> decode_resume(const AppPacket& p) {
    if (p.opcode != kOpHailstoneResume) return std::nullopt;
    auto got = decode_with(p, [](ByteReader& r) -> std::optional<ResumePacket> {
        if (r.le<std::uint32_t>() != kResumeMagic) return std::nullopt;
        ResumePacket v;
        v.format = r.le<std::uint16_t>();
        v.kind = r.le<std::uint16_t>();
        if (v.format != kResumeFormat || v.kind < 1 || v.kind > 6) {
            v.known = false;
            return v;
        }
        switch (static_cast<ResumeKind>(v.kind)) {
        case ResumeKind::Offer:
        case ResumeKind::Move: {
            if (v.kind == static_cast<std::uint16_t>(ResumeKind::Offer)) {
                v.flags = r.le<std::uint32_t>();
                v.silence_ms = r.le<std::uint16_t>();
                v.window_s = r.le<std::uint16_t>();
                v.refresh_s = r.le<std::uint16_t>();
            } else {
                v.move_id = r.le<std::uint32_t>();
                v.flags = r.le<std::uint32_t>();
                v.deadline_s = r.le<std::uint16_t>();
            }
            const auto count = r.le<std::uint8_t>();
            r.skip(1);
            read_token(r, v.token);
            for (std::uint8_t i = 0; i < count; ++i) {
                auto t = read_target(r);
                if (!t) return std::nullopt;
                v.targets.push_back(std::move(*t));
            }
            break;
        }
        case ResumeKind::Accepted:
            v.flags = r.le<std::uint32_t>();
            v.player_id = r.le<std::uint32_t>();
            v.resync_id = r.le<std::uint32_t>();
            r.skip(4);
            break;
        case ResumeKind::Refused: {
            v.reason = r.le<std::uint16_t>();
            v.retry_ms = r.le<std::uint16_t>();
            const auto has_target = r.le<std::uint8_t>();
            r.skip(3);
            if (has_target) {
                auto t = read_target(r);
                if (!t) return std::nullopt;
                v.targets.push_back(std::move(*t));
            }
            break;
        }
        case ResumeKind::ResyncBegin:
            v.resync_id = r.le<std::uint32_t>();
            v.scope = r.le<std::uint32_t>();
            v.resync_reason = r.le<std::uint32_t>();
            v.spawn_count = r.le<std::uint32_t>();
            break;
        case ResumeKind::ResyncEnd:
            v.resync_id = r.le<std::uint32_t>();
            v.spawns_sent = r.le<std::uint32_t>();
            v.id_hash = r.le<std::uint32_t>();
            break;
        }
        return v;
    });
    return got ? *got : std::nullopt;
}

AppPacket encode(const ResumePacket& v) {
    ByteWriter w;
    w.le<std::uint32_t>(kResumeMagic);
    w.le<std::uint16_t>(v.format);
    w.le<std::uint16_t>(v.kind);
    switch (static_cast<ResumeKind>(v.kind)) {
    case ResumeKind::Offer:
    case ResumeKind::Move:
        if (v.kind == static_cast<std::uint16_t>(ResumeKind::Offer)) {
            w.le<std::uint32_t>(v.flags);
            w.le<std::uint16_t>(v.silence_ms);
            w.le<std::uint16_t>(v.window_s);
            w.le<std::uint16_t>(v.refresh_s);
        } else {
            w.le<std::uint32_t>(v.move_id);
            w.le<std::uint32_t>(v.flags);
            w.le<std::uint16_t>(v.deadline_s);
        }
        w.le<std::uint8_t>(static_cast<std::uint8_t>(v.targets.size()));
        w.le<std::uint8_t>(0);
        w.bytes(v.token);
        for (const auto& t : v.targets) write_target(w, t);
        break;
    case ResumeKind::Accepted:
        w.le<std::uint32_t>(v.flags);
        w.le<std::uint32_t>(v.player_id);
        w.le<std::uint32_t>(v.resync_id);
        w.le<std::uint32_t>(0);
        break;
    case ResumeKind::Refused:
        w.le<std::uint16_t>(v.reason);
        w.le<std::uint16_t>(v.retry_ms);
        w.le<std::uint8_t>(v.targets.empty() ? 0 : 1);
        w.zeros(3);
        if (!v.targets.empty()) write_target(w, v.targets.front());
        break;
    case ResumeKind::ResyncBegin:
        w.le<std::uint32_t>(v.resync_id);
        w.le<std::uint32_t>(v.scope);
        w.le<std::uint32_t>(v.resync_reason);
        w.le<std::uint32_t>(v.spawn_count);
        break;
    case ResumeKind::ResyncEnd:
        w.le<std::uint32_t>(v.resync_id);
        w.le<std::uint32_t>(v.spawns_sent);
        w.le<std::uint32_t>(v.id_hash);
        break;
    }
    return AppPacket(kOpHailstoneResume, w.take());
}

AppPacket encode(const ResumeRequest& v) {
    ByteWriter w;
    w.le<std::uint32_t>(kResumeRequestMagic);
    w.le<std::uint16_t>(kResumeFormat);
    w.le<std::uint16_t>(v.kind);
    switch (static_cast<ResumeRequestKind>(v.kind)) {
    case ResumeRequestKind::Hello:
        w.le<std::uint32_t>(v.flags);
        w.le<std::uint16_t>(v.attempt);
        w.le<std::uint16_t>(0);
        w.le<std::uint32_t>(v.move_id);
        w.f32(v.x);
        w.f32(v.y);
        w.f32(v.z);
        w.f32(v.heading);
        w.le<std::uint32_t>(v.target_id);
        w.bytes(v.token);
        break;
    case ResumeRequestKind::Fence:
        w.le<std::uint32_t>(v.move_id);
        break;
    case ResumeRequestKind::ResyncRequest:
        w.le<std::uint32_t>(v.reason);
        break;
    }
    return AppPacket(kOpHailstoneResumeRequest, w.take());
}

std::optional<ResumeRequest> decode_resume_request(const AppPacket& p) {
    if (p.opcode != kOpHailstoneResumeRequest) return std::nullopt;
    auto got = decode_with(p, [&p](ByteReader& r) -> std::optional<ResumeRequest> {
        if (r.le<std::uint32_t>() != kResumeRequestMagic || r.le<std::uint16_t>() != kResumeFormat) return std::nullopt;
        ResumeRequest v;
        v.kind = r.le<std::uint16_t>();
        switch (static_cast<ResumeRequestKind>(v.kind)) {
        case ResumeRequestKind::Hello:
            if (p.data.size() != kResumeHelloSize) return std::nullopt;
            v.flags = r.le<std::uint32_t>();
            v.attempt = r.le<std::uint16_t>();
            r.skip(2);
            v.move_id = r.le<std::uint32_t>();
            v.x = r.f32();
            v.y = r.f32();
            v.z = r.f32();
            v.heading = r.f32();
            v.target_id = r.le<std::uint32_t>();
            read_token(r, v.token);
            return v;
        case ResumeRequestKind::Fence:
            v.move_id = r.le<std::uint32_t>();
            return v;
        case ResumeRequestKind::ResyncRequest:
            v.reason = r.le<std::uint32_t>();
            return v;
        }
        return std::nullopt;
    });
    return got ? *got : std::nullopt;
}

} // namespace hailstone::net
