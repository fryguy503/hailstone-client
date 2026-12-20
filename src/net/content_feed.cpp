#include "net/content_feed.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <stdexcept>

#include <zlib.h>

#include "core/byte_io.h"
#include "core/log.h"

namespace hailstone::net {

namespace {

std::optional<std::uint32_t> plain_u32(std::string_view text) {
    if (text.empty() || text.size() > 10 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return std::nullopt;
    std::uint32_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc() || end != text.data() + text.size()) return std::nullopt;
    return value;
}

std::uint32_t cache_crc(std::string_view bytes) {
    // The 32 header bytes before the CRC, then the rows after the header.
    auto sum = [](uLong crc, std::string_view part) {
        // zlib takes 32-bit lengths; the cache may be larger than one call's.
        while (!part.empty()) {
            const std::size_t n = std::min<std::size_t>(part.size(), 1u << 30);
            crc = crc32(crc, reinterpret_cast<const Bytef*>(part.data()), static_cast<uInt>(n));
            part.remove_prefix(n);
        }
        return crc;
    };
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = sum(crc, bytes.substr(0, 32));
    crc = sum(crc, bytes.substr(kContentCacheHeaderSize));
    return static_cast<std::uint32_t>(crc);
}

std::span<const std::byte> as_bytes(std::string_view text) {
    return {reinterpret_cast<const std::byte*>(text.data()), text.size()};
}

} // namespace

std::optional<std::uint32_t> content_key_id(std::string_view key) { return plain_u32(key); }

std::optional<std::pair<std::uint32_t, std::uint32_t>> content_key_pair(std::string_view key) {
    const auto colon = key.find(':');
    if (colon == std::string_view::npos) return std::nullopt;
    const auto a = plain_u32(key.substr(0, colon));
    const auto b = plain_u32(key.substr(colon + 1));
    if (!a || !b) return std::nullopt;
    return std::pair{*a, *b};
}

// ---------------------------------------------------------------- ContentStore

void ContentStore::clear() {
    set_ = 0;
    version_ = 0;
    rows_.clear();
}

bool ContentStore::fits(const ContentBody& body) const {
    return body.from == 0 || (body.set == set_ && body.from <= version_ && version_ <= body.to);
}

void ContentStore::apply(const ContentBody& body) {
    if (body.from == 0) rows_.clear();
    for (const auto& rec : body.records) {
        Key key{rec.domain, rec.key};
        if (rec.op == kContentDelete) rows_.erase(key);
        else rows_.insert_or_assign(std::move(key), rec.payload);
    }
    set_ = body.set;
    version_ = body.to;
}

std::string ContentStore::encode(bool sealed) const {
    std::size_t size = 0;
    for (const auto& [key, payload] : rows_) size += 8 + key.second.size() + payload.size();
    ByteWriter w;
    w.reserve(kContentCacheHeaderSize + size);
    w.le(kContentCacheMagic);
    w.le(kContentCacheFormat);
    w.le<std::uint16_t>(0);
    w.le(set_);
    w.le(version_);
    w.le(static_cast<std::uint32_t>(rows_.size()));
    w.le(static_cast<std::uint64_t>(size));
    w.le<std::uint32_t>(0); // the CRC (seal)
    w.le<std::uint32_t>(0);
    for (const auto& [key, payload] : rows_) {
        w.le(key.first);
        w.le<std::uint8_t>(0);
        w.le(static_cast<std::uint16_t>(key.second.size()));
        w.bytes(as_bytes(key.second));
        w.le(static_cast<std::uint32_t>(payload.size()));
        w.bytes(as_bytes(payload));
    }
    const auto& data = w.data();
    std::string out(reinterpret_cast<const char*>(data.data()), data.size());
    if (sealed) seal(out);
    return out;
}

void ContentStore::seal(std::string& bytes) {
    if (bytes.size() < kContentCacheHeaderSize) return;
    const std::uint32_t crc = cache_crc(bytes);
    for (std::size_t i = 0; i < 4; ++i) bytes[32 + i] = static_cast<char>((crc >> (8 * i)) & 0xff);
}

std::optional<std::pair<std::uint64_t, std::uint32_t>> ContentStore::peek(std::string_view head,
                                                                          std::uint64_t file_size) {
    if (head.size() < kContentCacheHeaderSize) return std::nullopt;
    ByteReader r(as_bytes(head.substr(0, kContentCacheHeaderSize)));
    if (r.le<std::uint32_t>() != kContentCacheMagic || r.le<std::uint16_t>() != kContentCacheFormat) return std::nullopt;
    r.skip(2);
    const auto set = r.le<std::uint64_t>();
    const auto version = r.le<std::uint32_t>();
    r.skip(4);
    if (file_size < kContentCacheHeaderSize || r.le<std::uint64_t>() != file_size - kContentCacheHeaderSize)
        return std::nullopt;
    return std::pair{set, version};
}

std::optional<ContentStore> ContentStore::decode(std::string_view bytes) {
    try {
        ByteReader r(as_bytes(bytes));
        if (r.le<std::uint32_t>() != kContentCacheMagic || r.le<std::uint16_t>() != kContentCacheFormat)
            return std::nullopt;
        r.skip(2);
        ContentStore store;
        store.set_ = r.le<std::uint64_t>();
        store.version_ = r.le<std::uint32_t>();
        const auto count = r.le<std::uint32_t>();
        const auto size = r.le<std::uint64_t>();
        const auto crc = r.le<std::uint32_t>();
        r.skip(4);
        if (size != r.remaining() || count > r.remaining() / 8 || crc != cache_crc(bytes)) return std::nullopt;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto domain = r.le<std::uint8_t>();
            r.skip(1);
            const auto key_length = r.le<std::uint16_t>();
            if (key_length > kContentMaxKey) return std::nullopt;
            const auto key = r.bytes(key_length);
            const auto length = r.le<std::uint32_t>();
            if (length > kContentMaxPayload) return std::nullopt;
            const auto payload = r.bytes(length);
            store.rows_.insert_or_assign(Key{domain, std::string(reinterpret_cast<const char*>(key.data()), key.size())},
                                         std::string(reinterpret_cast<const char*>(payload.data()), payload.size()));
        }
        if (!r.empty()) return std::nullopt;
        return store;
    } catch (const std::out_of_range&) {
        return std::nullopt;
    } catch (const std::length_error&) {
        return std::nullopt;
    } catch (const std::bad_alloc&) {
        return std::nullopt;
    }
}

// ---------------------------------------------------------------- ContentFeed

void ContentFeed::start(Send send, std::uint64_t have_set, std::uint32_t have_version, Clock::time_point now) {
    send_ = std::move(send);
    have_set_ = have_set;
    have_version_ = have_set ? have_version : 0;
    ask_version_ = have_version_;
    restarts_ = 0;
    set_changed_ = false;
    body_.reset();
    error_.clear();
    current_set_ = 0;
    current_version_ = 0;
    ask_first(now);
}

void ContentFeed::cancel() {
    state_ = State::Idle;
    transfer_.reset();
    pieces_.clear();
    here_.clear();
    retries_.clear();
    next_ = asked_ = received_ = 0;
    body_.reset();
    send_ = nullptr;
}

std::optional<ContentBody> ContentFeed::take_body() {
    if (state_ != State::Ready) return std::nullopt;
    auto body = std::move(body_);
    cancel();
    return body;
}

void ContentFeed::fail(std::string message) {
    cancel();
    error_ = std::move(message);
    state_ = State::Failed;
}

void ContentFeed::request(std::uint32_t first, std::uint32_t count) {
    ContentRequest r;
    r.have_set = have_set_;
    r.have_version = ask_version_;
    r.want_version = transfer_ ? transfer_->to : 0;
    r.first_piece = first;
    r.piece_count = count;
    if (send_) send_(encode(r));
}

void ContentFeed::ask_first(Clock::time_point now) {
    transfer_.reset();
    pieces_.clear();
    here_.clear();
    retries_.clear();
    next_ = asked_ = received_ = 0;
    tries_ = 1;
    first_asked_ = now;
    state_ = State::Asking;
    request(0, kContentRequestPieces);
}

bool ContentFeed::fits(std::uint64_t set, std::uint32_t from, std::uint32_t to) const {
    return from == 0 || (set == have_set_ && from <= have_version_ && have_version_ <= to);
}

void ContentFeed::restart(bool from_nothing, std::string_view why, Clock::time_point now) {
    if (++restarts_ > kRestarts) {
        fail(std::format("the transfer kept starting over ({})", why));
        return;
    }
    log::info("content feed: starting over ({})", why);
    if (from_nothing) ask_version_ = 0;
    ask_first(now);
}

void ContentFeed::begin_transfer(const ContentHeader& header, Clock::time_point now) {
    transfer_ = header;
    transfer_->piece = 0;
    pieces_.assign(header.pieces, {});
    here_.assign(header.pieces, false);
    retries_.assign(header.pieces, 0);
    // The first request asked for the first 16, whatever the transfer's size turned out to be.
    next_ = asked_ = std::min(header.pieces, kContentRequestPieces);
    received_ = 0;
    // The wait for the first piece is the first gap seen: on a slow link it already says so.
    slowest_ = now - first_asked_;
    last_heard_ = last_asked_ = now;
    state_ = State::Fetching;
}

void ContentFeed::heard(Clock::time_point now) {
    slowest_ = std::max(slowest_, now - last_heard_);
    last_heard_ = last_asked_ = now;
}

ContentFeed::Clock::duration ContentFeed::retry_wait() const {
    return std::clamp<Clock::duration>(slowest_ * 2, kPieceRetry, kPieceRetryMost);
}

void ContentFeed::handle(const ContentPacket& packet, Clock::time_point now) {
    if (!active()) return;
    const ContentHeader& h = packet.header;
    switch (h.kind) {
    case ContentKind::Notice:
    case ContentKind::Reset: // not the transfer's (GameConnection::handle_content)
        return;
    case ContentKind::Current:
        current_set_ = h.set;
        current_version_ = h.to;
        cancel();
        state_ = State::Current;
        return;
    case ContentKind::Restart:
        // The transfer asked for is no longer kept, or the set this client named is not the server's: then nothing
        // it holds counts. A first request names no transfer, so while its answer is awaited only the set can be
        // the reason; any other restart is the answer to a request of the fetch already given up (two may be out).
        if (!transfer_ && (have_set_ == 0 || h.set == have_set_)) return;
        if (h.set != have_set_) {
            set_changed_ = have_set_ != 0;
            have_set_ = 0;
            have_version_ = ask_version_ = 0;
        }
        restart(false, "the server asked", now);
        return;
    case ContentKind::Piece:
        break;
    }
    if (!transfer_) {
        // The first answer names the transfer. One that does not continue what is held is not applied: again, from 0.
        // Asked from nothing, only a whole copy is the answer; a change is a piece of a fetch given up.
        if (ask_version_ == 0 && h.from != 0) return;
        // A transfer that ends at the version this client named is never the answer (that answer is "current"): it
        // is a late second copy of a piece of the fetch just finished, and taking it would hide the real answer.
        if (ask_version_ != 0 && h.set == have_set_ && h.to == ask_version_) return;
        if (!fits(h.set, h.from, h.to)) {
            restart(true, std::format("a transfer from version {} does not follow version {}", h.from, have_version_), now);
            return;
        }
        begin_transfer(h, now);
    } else {
        ContentHeader same = h;
        same.piece = 0;
        if (same != *transfer_) return; // a piece of a transfer given up, still on its way
    }
    if (h.piece >= next_) return; // never asked for
    // One sent twice too: the server answers and the link carries it, so nothing outstanding is lost yet.
    heard(now);
    if (here_[h.piece]) return; // sent twice
    pieces_[h.piece] = packet.bytes;
    here_[h.piece] = true;
    ++received_;
    if (received_ == transfer_->pieces) finish(now);
    else ask_more();
}

void ContentFeed::ask_more() {
    // A request of 16 pieces (the transfer's last may be shorter) whenever that many more fit in the window: asking
    // for the one or two that fit sooner would cost a request for every piece.
    while (next_ < transfer_->pieces) {
        const std::uint32_t count = std::min(kContentRequestPieces, transfer_->pieces - next_);
        if (outstanding() + count > kWindow) break;
        request(next_, count);
        next_ += count;
        asked_ = next_;
    }
}

void ContentFeed::update(Clock::time_point now) {
    if (state_ == State::Asking) {
        if (now - first_asked_ < kAskRetry) return;
        if (tries_ >= kAskTries) {
            fail("the server did not answer");
            return;
        }
        ++tries_;
        first_asked_ = now;
        request(0, kContentRequestPieces);
        return;
    }
    if (state_ != State::Fetching) return;
    if (now - last_heard_ >= kStall) {
        fail(std::format("the transfer stopped at piece {} of {}", received_, transfer_->pieces));
        return;
    }
    // Nothing of the transfer for a while: what is outstanding was lost with its request (the streams lose no
    // packet, but the server drops a request its meter has no room to queue). A piece that is only late is not
    // timed by itself: it is queued behind the others, and asking again would queue a second copy behind it. Asked
    // for again in runs of neighbours; a piece asked kPieceRetries times is left to kStall, which ends a silent
    // server's fetch (the way net/server_files.cpp asks its chunks again).
    if (now - last_asked_ < retry_wait()) return;
    last_asked_ = now;
    for (std::uint32_t i = 0; i < next_;) {
        if (here_[i] || retries_[i] >= kPieceRetries) {
            ++i;
            continue;
        }
        std::uint32_t count = 0;
        while (i + count < next_ && count < kContentRequestPieces && !here_[i + count] &&
               retries_[i + count] < kPieceRetries) {
            ++retries_[i + count];
            ++count;
        }
        request(i, count);
        i += count;
    }
}

void ContentFeed::finish(Clock::time_point now) {
    std::vector<std::byte> joined;
    joined.reserve(transfer_->total_size);
    for (const auto& piece : pieces_) joined.insert(joined.end(), piece.begin(), piece.end());
    pieces_.clear();
    std::optional<ContentBody> body;
    if (auto raw = inflate_content(joined, transfer_->raw_size)) body = read_content_body(*raw);
    // Checked whole before anything is changed: a body that is damaged, is not the transfer its header named, or
    // does not continue what is held is not applied, and the fetch starts again from version 0.
    if (!body || body->set != transfer_->set || body->from != transfer_->from || body->to != transfer_->to ||
        !fits(body->set, body->from, body->to)) {
        restart(true, "a transfer that does not check out", now);
        return;
    }
    body_ = std::move(body);
    state_ = State::Ready;
}

std::string ContentFeed::status() const {
    switch (state_) {
    case State::Asking: return "Asking the server";
    case State::Fetching: return std::format("{} of {}", received_, transfer_->pieces);
    default: return {};
    }
}

float ContentFeed::progress() const {
    if (state_ != State::Fetching || transfer_->pieces == 0) return 0.0f;
    return static_cast<float>(received_) / static_cast<float>(transfer_->pieces);
}

} // namespace hailstone::net
