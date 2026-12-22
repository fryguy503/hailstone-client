#include "app/box_console_stats.h"

#include <algorithm>
#include <format>
#include <string_view>

#include "net/box_link.h"
#include "net/box_stream.h"

namespace hailstone::app {

void BoxConsoleStats::sent(std::span<const std::byte> message) {
    ++sent_.messages;
    sent_.bytes += message.size();
    const auto kind = net::box::message_kind(message);
    if (!kind) return;
    using K = net::box::Kind;
    const auto k = static_cast<K>(*kind);
    if (k == K::UiFrame || k == K::UiTexture || k == K::UiNames) {
        ++sent_ui_.messages;
        sent_ui_.bytes += message.size();
    } else if (k == K::CatchupBegin) {
        ++catchups_;
    }
}

void BoxConsoleStats::received(std::span<const std::byte> message) {
    ++received_.messages;
    received_.bytes += message.size();
}

void BoxConsoleStats::pass(Clock::duration took) {
    pass_total_ += took;
    if (took > pass_worst_) pass_worst_ = took;
    ++passes_;
}

std::optional<BoxConsoleStats::Lines> BoxConsoleStats::lines(Clock::time_point now, const Now& state) {
    const auto keep = [&] {
        at_ = now;
        sent_at_ = sent_;
        sent_ui_at_ = sent_ui_;
        received_at_ = received_;
        catchups_at_ = catchups_;
        ui_frames_at_ = state.ui_frames;
        zone_at_ = state.zone;
        pass_total_ = pass_worst_ = {};
        passes_ = 0;
    };
    if (!at_) {
        keep();
        return std::nullopt;
    }
    if (now - *at_ < kEvery) return std::nullopt;
    const double seconds = std::chrono::duration<double>(now - *at_).count();
    const auto per_s = [&](std::uint64_t now_count, std::uint64_t then) {
        return static_cast<double>(now_count >= then ? now_count - then : 0) / seconds;
    };
    const auto kb_s = [&](std::uint64_t now_bytes, std::uint64_t then) { return per_s(now_bytes, then) / 1024.0; };
    // The colours (SGR): a connection's name, a label, a number, and a number that wants a look.
    enum class Tone { Title, Label, Value, Good, Warn, Bad, Dim };
    const auto paint = [&](Tone t, std::string text) {
        if (!colors_) return text;
        const char* code = "";
        switch (t) {
        case Tone::Title: code = "\033[1;36m"; break;
        case Tone::Label: code = "\033[2;37m"; break;
        case Tone::Value: code = "\033[1;37m"; break;
        case Tone::Good: code = "\033[1;32m"; break;
        case Tone::Warn: code = "\033[1;33m"; break;
        case Tone::Bad: code = "\033[1;31m"; break;
        case Tone::Dim: code = "\033[2m"; break;
        }
        return code + text + "\033[0m";
    };
    const auto label = [&](std::string_view l) { return paint(Tone::Label, std::string(l)); };
    const auto value = [&](std::string v) { return paint(Tone::Value, std::move(v)); };
    const auto rate = [&](double messages, double kb) {
        return value(std::format("{:.0f}", messages)) + label(" msg/s  ") + value(std::format("{:.1f}", kb)) + label(" KB/s");
    };
    const std::string bar = label(" | ");
    Lines out;
    std::string& link = out[0];
    std::string& game = out[1];
    std::string& box = out[2];
    link = paint(Tone::Title, "display connection") + "  ";
    if (!state.linked) {
        link += paint(Tone::Dim, "none");
    } else {
        link += label("out: ") + rate(per_s(sent_.messages, sent_at_.messages), kb_s(sent_.bytes, sent_at_.bytes)) +
                label(" (ui ") + value(std::format("{:.1f}", kb_s(sent_ui_.bytes, sent_ui_at_.bytes))) + label(" KB/s)") +
                label("   in: ") +
                rate(per_s(received_.messages, received_at_.messages), kb_s(received_.bytes, received_at_.bytes));
    }
    game = paint(Tone::Title, "eq/zone connection") + "  ";
    if (state.zone) {
        const net::SessionStats& z = *state.zone;
        const net::SessionStats was = zone_at_.value_or(net::SessionStats{});
        const auto resends = std::max<std::int64_t>(0, (z.timeout_resends + z.fast_resends) -
                                                           (was.timeout_resends + was.fast_resends));
        game += label("out: ") + rate(per_s(z.datagrams_sent, was.datagrams_sent), kb_s(z.bytes_sent, was.bytes_sent)) +
                label("   in: ") +
                rate(per_s(z.datagrams_received, was.datagrams_received), kb_s(z.bytes_received, was.bytes_received));
        const Tone rtt = z.rtt_ms < 150 ? Tone::Good : z.rtt_ms < 400 ? Tone::Warn : Tone::Bad;
        game += bar + label("rtt: ") + paint(rtt, std::to_string(z.rtt_ms)) + label(" ms");
        game += bar + label("resends: ") + paint(resends > 0 ? Tone::Bad : Tone::Value, std::to_string(resends));
    } else {
        game += paint(Tone::Dim, "none");
    }
    box = paint(Tone::Title, "box") + "  " + label("shown: ") +
          (state.attached ? value("yes") + label(", ui ") +
                                value(std::format("{:.0f}", per_s(state.ui_frames, ui_frames_at_))) + label(" fps")
                          : paint(Tone::Dim, "no"));
    // A resync this second wants a look (the display lost messages); the count since the start alone does not.
    box += bar + label("resyncs: ") + paint(catchups_ > catchups_at_ ? Tone::Bad : Tone::Value, std::to_string(catchups_));
    if (passes_ > 0) {
        const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
        const double worst = ms(pass_worst_);
        const Tone w = worst < 33.0 ? Tone::Value : worst < 100.0 ? Tone::Warn : Tone::Bad;
        box += bar + label("pass: ") + value(std::format("{:.1f}", ms(pass_total_) / static_cast<double>(passes_))) +
               label(" ms avg, ") + paint(w, std::format("{:.1f}", worst)) + label(" ms worst");
    }
    keep();
    return out;
}

} // namespace hailstone::app
