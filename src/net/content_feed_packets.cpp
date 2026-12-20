#include "net/content_feed_packets.h"

#include <algorithm>
#include <array>
#include <stdexcept>

#include <zlib.h>

#include "net/packet_io.h"

namespace hailstone::net {

using detail::decode_with;

AppPacket encode(const ContentRequest& v) {
    ByteWriter w;
    w.le(kContentRequestMagic);
    w.le(kContentFormat);
    w.le<std::uint16_t>(0);
    w.le(v.have_set);
    w.le(v.have_version);
    w.le(v.want_version);
    w.le(v.first_piece);
    w.le(v.piece_count);
    w.le<std::uint32_t>(0);
    return AppPacket(kOpHailstoneContentRequest, w.take());
}

std::optional<ContentRequest> decode_content_request(const AppPacket& p) {
    if (p.opcode != kOpHailstoneContentRequest || p.data.size() != kContentRequestSize) return std::nullopt;
    auto got = decode_with(p, [](ByteReader& r) -> std::optional<ContentRequest> {
        if (r.le<std::uint32_t>() != kContentRequestMagic || r.le<std::uint16_t>() != kContentFormat) return std::nullopt;
        r.skip(2);
        ContentRequest v;
        v.have_set = r.le<std::uint64_t>();
        v.have_version = r.le<std::uint32_t>();
        v.want_version = r.le<std::uint32_t>();
        v.first_piece = r.le<std::uint32_t>();
        v.piece_count = r.le<std::uint32_t>();
        if (v.piece_count < 1 || v.piece_count > kContentRequestPieces) return std::nullopt;
        return v;
    });
    return got ? *got : std::nullopt;
}

std::uint32_t content_piece_count(std::uint32_t total_size) {
    return total_size / kContentPieceSize + (total_size % kContentPieceSize ? 1 : 0);
}

std::uint32_t content_piece_length(std::uint32_t total_size, std::uint32_t piece) {
    const std::uint32_t pieces = content_piece_count(total_size);
    if (piece >= pieces) return 0;
    return piece + 1 < pieces ? kContentPieceSize : total_size - piece * kContentPieceSize;
}

std::optional<ContentPacket> decode_content(const AppPacket& p) {
    if (p.opcode != kOpHailstoneContent) return std::nullopt;
    auto got = decode_with(p, [](ByteReader& r) -> std::optional<ContentPacket> {
        if (r.le<std::uint32_t>() != kContentMagic || r.le<std::uint16_t>() != kContentFormat) return std::nullopt;
        const auto kind = r.le<std::uint16_t>();
        if (kind < 1 || kind > 5) return std::nullopt;
        ContentPacket v;
        ContentHeader& h = v.header;
        h.kind = static_cast<ContentKind>(kind);
        h.set = r.le<std::uint64_t>();
        h.from = r.le<std::uint32_t>();
        h.to = r.le<std::uint32_t>();
        h.piece = r.le<std::uint32_t>();
        h.pieces = r.le<std::uint32_t>();
        h.total_size = r.le<std::uint32_t>();
        h.raw_size = r.le<std::uint32_t>();
        if (h.kind == ContentKind::Reset) {
            if (r.remaining() != 4) return std::nullopt;
            v.tables = r.le<std::uint32_t>();
            return v;
        }
        if (h.kind != ContentKind::Piece) {
            if (!r.empty()) return std::nullopt;
            return v;
        }
        if (h.from > h.to || h.total_size == 0 || h.total_size > kContentMaxTotalSize ||
            h.raw_size < kContentBodyHeaderSize || h.raw_size > kContentMaxRawSize ||
            h.pieces != content_piece_count(h.total_size) || h.piece >= h.pieces ||
            r.remaining() != content_piece_length(h.total_size, h.piece))
            return std::nullopt;
        const auto bytes = r.bytes(r.remaining());
        v.bytes.assign(bytes.begin(), bytes.end());
        return v;
    });
    return got ? *got : std::nullopt;
}

AppPacket encode(const ContentHeader& h, std::span<const std::byte> bytes) {
    ByteWriter w;
    w.le(kContentMagic);
    w.le(kContentFormat);
    w.le(static_cast<std::uint16_t>(h.kind));
    w.le(h.set);
    w.le(h.from);
    w.le(h.to);
    w.le(h.piece);
    w.le(h.pieces);
    w.le(h.total_size);
    w.le(h.raw_size);
    w.bytes(bytes);
    return AppPacket(kOpHailstoneContent, w.take());
}

AppPacket encode_content_reset(std::uint64_t set, std::uint32_t version, std::uint32_t tables) {
    ByteWriter w;
    w.le(tables);
    const auto bytes = w.take();
    return encode(ContentHeader{.kind = ContentKind::Reset, .set = set, .to = version}, bytes);
}

std::optional<std::vector<std::byte>> inflate_content(std::span<const std::byte> compressed, std::uint32_t raw_size) {
    if (raw_size > kContentMaxRawSize || compressed.empty() || compressed.size() > kContentMaxTotalSize)
        return std::nullopt;
    // A forged size alone must not allocate: the buffer grows only by bytes the bounded inflater produced (the
    // pattern of net/achievement_packets.cpp), and input and output must both be used up exactly.
    try {
        std::vector<std::byte> inflated;
        inflated.reserve(std::min<std::size_t>(raw_size, kContentPieceSize));
        z_stream stream{};
        stream.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(compressed.data()));
        stream.avail_in = static_cast<uInt>(compressed.size());
        if (inflateInit(&stream) != Z_OK) return std::nullopt;
        struct End {
            z_stream* value;
            ~End() { inflateEnd(value); }
        } end{&stream};
        std::array<std::byte, 32768> chunk{};
        while (true) {
            stream.next_out = reinterpret_cast<Bytef*>(chunk.data());
            stream.avail_out = static_cast<uInt>(chunk.size());
            const auto result = inflate(&stream, Z_NO_FLUSH);
            const auto produced = chunk.size() - stream.avail_out;
            if (produced > raw_size - inflated.size()) return std::nullopt;
            inflated.insert(inflated.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(produced));
            if (result == Z_STREAM_END) break;
            if (result != Z_OK || (produced == 0 && stream.avail_in == 0)) return std::nullopt;
        }
        if (inflated.size() != raw_size || stream.avail_in != 0) return std::nullopt;
        return inflated;
    } catch (const std::bad_alloc&) {
        return std::nullopt;
    } catch (const std::length_error&) {
        return std::nullopt;
    }
}

bool content_key_ok(std::string_view key) {
    return !key.empty() && key.size() <= kContentMaxKey &&
           std::all_of(key.begin(), key.end(), [](char c) { return (c >= '0' && c <= '9') || c == ':'; });
}

std::optional<ContentBody> read_content_body(std::span<const std::byte> raw) {
    try {
        ByteReader r(raw);
        if (r.le<std::uint32_t>() != kContentBodyMagic || r.le<std::uint16_t>() != kContentFormat) return std::nullopt;
        r.skip(2);
        ContentBody body;
        body.set = r.le<std::uint64_t>();
        body.from = r.le<std::uint32_t>();
        body.to = r.le<std::uint32_t>();
        const auto count = r.le<std::uint32_t>();
        // The least a record takes is its 8 bytes of lengths and tags and a key of one byte.
        if (body.from > body.to || count > kContentMaxRecords || count > r.remaining() / 9) return std::nullopt;
        // Not the count's worth at once: a record in memory is several times its least size on the wire, so the
        // list grows with the records really read.
        body.records.reserve(std::min<std::uint32_t>(count, 4096));
        std::uint8_t last_domain = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            ContentRecord rec;
            rec.domain = r.le<std::uint8_t>();
            rec.op = r.le<std::uint8_t>();
            if (rec.domain < last_domain || (rec.op != kContentUpsert && rec.op != kContentDelete)) return std::nullopt;
            last_domain = rec.domain;
            const auto key_length = r.le<std::uint16_t>();
            if (key_length == 0 || key_length > kContentMaxKey) return std::nullopt;
            const auto key = r.bytes(key_length);
            rec.key.assign(reinterpret_cast<const char*>(key.data()), key.size());
            if (!content_key_ok(rec.key)) return std::nullopt;
            const auto length = r.le<std::uint32_t>();
            if (length > kContentMaxPayload || (rec.op == kContentDelete && length != 0)) return std::nullopt;
            const auto payload = r.bytes(length);
            rec.payload.assign(reinterpret_cast<const char*>(payload.data()), payload.size());
            body.records.push_back(std::move(rec));
        }
        if (!r.empty()) return std::nullopt;
        return body;
    } catch (const std::out_of_range&) {
        return std::nullopt;
    } catch (const std::length_error&) {
        return std::nullopt;
    } catch (const std::bad_alloc&) {
        return std::nullopt;
    }
}

std::optional<ContentBody> decode_content_transfer(const AppPacket& p) {
    const auto packet = decode_content(p);
    if (!packet || packet->header.kind != ContentKind::Piece || packet->header.pieces != 1) return std::nullopt;
    const auto raw = inflate_content(packet->bytes, packet->header.raw_size);
    if (!raw) return std::nullopt;
    auto body = read_content_body(*raw);
    if (!body || body->set != packet->header.set || body->from != packet->header.from || body->to != packet->header.to)
        return std::nullopt;
    return body;
}

std::vector<std::byte> encode_content_body(const ContentBody& body) {
    ByteWriter w;
    w.le(kContentBodyMagic);
    w.le(kContentFormat);
    w.le<std::uint16_t>(0);
    w.le(body.set);
    w.le(body.from);
    w.le(body.to);
    w.le(static_cast<std::uint32_t>(body.records.size()));
    for (const auto& rec : body.records) {
        w.le(rec.domain);
        w.le(rec.op);
        w.le(static_cast<std::uint16_t>(rec.key.size()));
        w.bytes({reinterpret_cast<const std::byte*>(rec.key.data()), rec.key.size()});
        w.le(static_cast<std::uint32_t>(rec.payload.size()));
        w.bytes({reinterpret_cast<const std::byte*>(rec.payload.data()), rec.payload.size()});
    }
    return w.take();
}

std::vector<std::byte> deflate_content(std::span<const std::byte> raw) {
    uLongf size = compressBound(static_cast<uLong>(raw.size()));
    std::vector<std::byte> out(size);
    if (compress2(reinterpret_cast<Bytef*>(out.data()), &size, reinterpret_cast<const Bytef*>(raw.data()),
                  static_cast<uLong>(raw.size()), Z_DEFAULT_COMPRESSION) != Z_OK)
        return {};
    out.resize(size);
    return out;
}

} // namespace hailstone::net
