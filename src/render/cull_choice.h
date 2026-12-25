#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

// The Adaptive culling setting's choice between the CPU's and the GPU's chunk selection (render/zone_visibility.h).
// It weighs triangle counts, not frame times: at a frame cap or with VSync every frame takes the same time.
namespace hailstone::render {

struct CullLoad { std::uint64_t triangles = 0, pixels = 0; };     // the last depth pre-pass drawn
struct CullResult { std::uint64_t frame = 0, sent = 0, kept = 0; }; // a finished GPU selection's triangles

// The selection's cost in triangles of one pass, from Umbral at 4K on an RX 7900 GRE: 0.122 ms with 40,803 chunks, at
// the 0.32 ns a hidden triangle saved there.
inline constexpr double kCullPerPixel = 0.018, kCullPerChunk = 5.8;
// Times the selection's cost. kCullStart: the load (pre-pass triangles times their weight) that lets a try start.
// kCullStop: the hidden triangles times their weight, both to stay on after a try and while on. kCullStartShare and
// kCullStopShare: the share of the triangles sent that were hidden, to stay on after a try and while on.
inline constexpr double kCullStart = 1.5, kCullStop = 0.75, kCullStartShare = 0.5, kCullStopShare = 0.4;
// Where the pre-pass leaves hidden blocks out too (the second round, render/zone_renderer.h): a triangle saved there
// weighs this much of one saved in the light or colour pass, and the second round costs this many triangles a chunk
// (0.04 ms at the umbral figures above).
inline constexpr double kCullPrepassWeight = 0.6, kCullLatePerChunk = 3.1;
inline constexpr std::uint64_t kCullSmallestPixels = 1280ull * 720;
inline constexpr unsigned kCullPasses = 2;                    // the light and the colour pass
inline constexpr double kCullRetry = 2.0, kCullRetryGrown = 0.25; // seconds after a failed try
inline constexpr double kCullGrowth = 1.25; // a load this much above the failed try's is tried again sooner
inline constexpr unsigned kCullPoorResults = 30;  // in a row, before it stops
inline constexpr std::uint64_t kCullTryFrames = 8; // a try without a result by then has failed

inline double cull_cost(std::uint64_t pixels, std::size_t chunks) {
    return kCullPerPixel * static_cast<double>(pixels) + kCullPerChunk * static_cast<double>(chunks);
}

// Whether hiding all of a zone's `zone_triangles` could ever pay: without that the buffers are not made.
inline bool cull_can_pay(std::uint64_t zone_triangles, std::size_t chunks) {
    return kCullPasses * static_cast<double>(zone_triangles) >= kCullStart * cull_cost(kCullSmallestPixels, chunks);
}

// Off until the load could pay, then a try of a few frames; on while what the GPU hides pays.
class CullChoice {
public:
    // What the last call of next() settled.
    enum class Event : std::uint8_t { None, On, Off, Failed };

    // Whether this frame uses the GPU; asked again in the same frame, the same answer and no event. `passes`: how many
    // draw the selection; `frame`: this frame's number, counting from 1; `seconds`: a steady clock. `second_round`: the
    // pre-pass leaves hidden blocks out too.
    bool next(CullLoad load, std::size_t chunks, unsigned passes, const std::optional<CullResult>& result,
              std::uint64_t frame, double seconds, bool second_round = false) {
        event_ = Event::None;
        if (frame == asked_) return answer_;
        asked_ = frame;
        answer_ = choose(load, chunks, passes, result, frame, seconds, second_round);
        return answer_;
    }

    Event event() const { return event_; }
    // The result that settled event(); all zero for a try that got none.
    const CullResult& judged() const { return judged_; }

private:
    enum class State : std::uint8_t { Off, Try, On };

    bool choose(CullLoad load, std::size_t chunks, unsigned passes, const std::optional<CullResult>& result,
                std::uint64_t frame, double seconds, bool second_round) {
        const double cost = cull_cost(load.pixels, chunks) +
                            (second_round ? kCullLatePerChunk * static_cast<double>(chunks) : 0.0);
        const double weight = passes + (second_round ? kCullPrepassWeight : 0.0);
        const double drawn = static_cast<double>(load.triangles) * weight;
        if (state_ == State::Off) {
            if (drawn < kCullStart * cost || !may_try(drawn, seconds)) return false;
            state_ = State::Try;
            since_ = frame;
            return true;
        }
        if (state_ == State::Try) {
            if (result && result->frame >= since_) {
                judged_ = *result;
                since_ = result->frame;
                if (hidden_share(*result) >= kCullStartShare && hidden(*result, weight) >= kCullStop * cost) {
                    state_ = State::On;
                    poor_ = 0;
                    event_ = Event::On;
                    return true;
                }
            } else if (frame - since_ < kCullTryFrames) {
                return true;
            } else {
                judged_ = {};
            }
            stop(Event::Failed, drawn, seconds);
            return false;
        }
        if (result && result->frame > since_) {
            since_ = result->frame;
            const bool poor = hidden_share(*result) < kCullStopShare || hidden(*result, weight) < kCullStop * cost;
            poor_ = poor ? poor_ + 1 : 0;
            if (poor_ >= kCullPoorResults) {
                judged_ = *result;
                stop(Event::Off, drawn, seconds);
                return false;
            }
        }
        return true;
    }

    static double hidden_share(const CullResult& r) {
        return r.sent && r.kept < r.sent ? static_cast<double>(r.sent - r.kept) / static_cast<double>(r.sent) : 0.0;
    }
    static double hidden(const CullResult& r, double weight) {
        return r.sent > r.kept ? static_cast<double>(r.sent - r.kept) * weight : 0.0;
    }
    bool may_try(double drawn, double seconds) const {
        if (!stopped_) return true;
        const double wait = drawn >= kCullGrowth * stopped_load_ ? kCullRetryGrown : kCullRetry;
        return seconds - *stopped_ >= wait;
    }
    void stop(Event event, double drawn, double seconds) {
        state_ = State::Off;
        event_ = event;
        stopped_ = seconds;
        stopped_load_ = drawn;
    }

    State state_ = State::Off;
    std::uint64_t asked_ = 0;
    bool answer_ = false;
    Event event_ = Event::None;
    CullResult judged_;
    std::uint64_t since_ = 0; // the try's first frame, then the last result counted
    unsigned poor_ = 0;
    std::optional<double> stopped_; // when it last stopped or a try failed, and the load then
    double stopped_load_ = 0.0;
};

} // namespace hailstone::render
