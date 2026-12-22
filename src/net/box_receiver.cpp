#include "net/box_receiver.h"

#include <utility>

namespace hailstone::net::box {

std::vector<std::byte> StreamReceiver::resync_message(Clock::time_point now) {
    Header h;
    h.epoch = epoch_.value_or(Epoch{});
    h.sequence = expected_ == 0 ? 0 : expected_ - 1; // the last good one
    h.zone_generation = zone_generation_;
    resync_at_ = now;
    ++resyncs_;
    return encode_resync(h);
}

void StreamReceiver::invalidate(Result& r, Clock::time_point now) {
    state_ = State::NoCopy;
    parts_.clear();
    parts_expected_ = 0;
    // One request until it is answered or kResyncRetry passes (tick).
    if (!resync_at_) r.resync = resync_message(now);
}

StreamReceiver::Result StreamReceiver::receive(std::span<const std::byte> bytes, Clock::time_point now) {
    Result r;
    auto m = parse_box_message(bytes); // (its packets and possessions are moved out, not copied)
    if (m && box_request(m->header.kind)) return r; // (a request to the display, not the stream's)
    if (!m || from_display(m->header.kind)) { // unreadable (or not the box's): as a gap
        invalidate(r, now);
        return r;
    }
    const Header& h = m->header;
    // Another epoch: the box started again, and a copy of the old one is no copy of this. Its catch-up is taken as
    // it comes; anything else waits for one.
    if (!epoch_ || *epoch_ != h.epoch) {
        const bool restarted = epoch_.has_value(); // (the first epoch heard: a catch-up expected stays expected)
        epoch_ = h.epoch;
        expected_ = 0;
        if (h.kind != Kind::CatchupBegin) {
            if (restarted) resync_at_.reset();
            invalidate(r, now);
            return r;
        }
    }
    switch (h.kind) {
    case Kind::CatchupBegin:
        state_ = State::CatchingUp;
        parts_.clear();
        parts_expected_ = m->catchup_parts;
        return r;
    case Kind::CatchupPart:
        if (state_ != State::CatchingUp || h.sequence != parts_.size() || parts_.size() >= parts_expected_) {
            invalidate(r, now);
            return r;
        }
        parts_.push_back(std::move(m->packets));
        return r;
    case Kind::CatchupEnd:
        if (state_ != State::CatchingUp || m->catchup_parts != parts_expected_ || parts_.size() != parts_expected_) {
            invalidate(r, now);
            return r;
        }
        r.reset = true;
        for (auto& part : parts_)
            for (auto& p : part) r.packets.push_back(std::move(p));
        parts_.clear();
        expected_ = m->live_sequence;
        zone_generation_ = h.zone_generation;
        state_ = State::Live;
        resync_at_.reset();
        return r;
    case Kind::Packets:
    case Kind::OwnState:
    case Kind::OwnPossessions:
    case Kind::ChatLines:
    case Kind::UiFrame:
    case Kind::UiTexture:
    case Kind::UiNames:
    case Kind::ChatLayout:
    case Kind::UiSettings:
    case Kind::DisplayRequest:
        if (state_ != State::Live) {
            // Waiting for a catch-up: nothing live applies to no copy. (Asked for already, or asked now.)
            if (!resync_at_) r.resync = resync_message(now);
            return r;
        }
        if (h.sequence < expected_) return r; // old: already applied, or of a catch-up's past
        if (h.sequence > expected_) {         // a gap: something was lost
            invalidate(r, now);
            return r;
        }
        ++expected_;
        // Of a zone the copy has left: dropped (the stream is in order, so only a bad box sends one).
        if (h.zone_generation < zone_generation_) return r;
        r.zone_changed = h.zone_generation > zone_generation_;
        zone_generation_ = h.zone_generation;
        if (h.kind == Kind::Packets) r.packets = std::move(m->packets);
        else if (h.kind == Kind::OwnState) r.own = std::move(m->own);
        else if (h.kind == Kind::ChatLines) r.chat = std::move(m->chat);
        else if (h.kind == Kind::UiFrame) r.ui_frame = std::move(m->ui_frame);
        else if (h.kind == Kind::UiTexture) r.ui_texture = std::move(m->ui_texture);
        else if (h.kind == Kind::UiNames) r.ui_names = std::move(m->ui_names);
        else if (h.kind == Kind::ChatLayout) r.chat_layout = std::move(m->chat_layout);
        else if (h.kind == Kind::UiSettings) {
            r.ui_settings = std::move(m->chat_layout);
            r.ui_settings_whole = m->ui_settings_whole;
        } else if (h.kind == Kind::DisplayRequest) r.display_request = std::move(m->display_request);
        else r.possessions = std::move(m->possessions);
        return r;
    case Kind::Resync:
    case Kind::Watch:
    case Kind::Command:
    case Kind::Motion:
    case Kind::UiSetup:
    case Kind::UiFrameRequest:
    case Kind::UiInput:
    case Kind::DisplayOptions:
    case Kind::AttachRequest: break; // (none reaches here: the requests and the display's kinds return above)
    }
    return r;
}

std::optional<std::vector<std::byte>> StreamReceiver::tick(Clock::time_point now) {
    if (state_ == State::Live) return std::nullopt;
    if (resync_at_ && now - *resync_at_ < kResyncRetry) return std::nullopt;
    if (!resync_at_ && !epoch_) return std::nullopt; // nothing heard from the box yet
    return resync_message(now);
}

} // namespace hailstone::net::box
