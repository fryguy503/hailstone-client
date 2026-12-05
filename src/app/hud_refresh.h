#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::app {

// Why the in-game HUD was painted on a frame (ClientApp::run, --bench's log). Deadline: only the HUD refresh rate's
// own deadline (ui::RefreshSchedule) asks; every other reason repaints at once.
// QuietInput: an input that changes only the windows a cached HUD draws again anyway; KeyInput: a key no text field
// takes or a button over the world, which also draws the windows that read it (ui::detail::InputRefresh).
enum class HudPaintReason {
    FreeRunning, Deadline, Cache, Window, Cursor, Input, GameRequest, QuietInput, KeyInput, Count
};

// What decides whether the HUD is kept as a cached image between repaints at all.
struct HudCacheInputs {
    int refresh_fps = 0;          // ui.refresh_fps, normalised (0: uncapped, painted every frame)
    bool ui_visible = false;
    bool in_game = false;         // Screen::InGame with the player ready
    bool settling = false;        // the loading overlay after zone-in
    bool modal = false;           // a client confirmation or a native plugin's consent question
    bool cache_supported = false; // VkContext::hud_cache_supported
};

// The cache serves only a settled in-game screen with no modal question; login, loading and the questions are
// painted every frame.
constexpr bool hud_cache_used(const HudCacheInputs& in) {
    return in.refresh_fps > 0 && in.ui_visible && in.in_game && !in.settling && !in.modal && in.cache_supported;
}

// What can make a cached HUD repaint before its deadline, in the order it is checked.
struct HudPaintInputs {
    bool cache_valid = false;         // VkContext::hud_cache_valid
    bool refresh_unsubmitted = false; // a repaint was recorded on a frame that was not submitted
    bool refresh_pending = false;     // VkContext::hud_cache_refresh_pending (the swapchain or targets were rebuilt)
    std::uint32_t framebuffer_width = 0, framebuffer_height = 0; // the window's
    // The window size the swapchain was made for (VkContext::swapchain_made_for), not its extent: a surface may
    // keep another currentExtent for good, which must not repaint every frame.
    std::uint32_t swapchain_width = 0, swapchain_height = 0;
    bool dragging = false;            // an item, coins, a spell or a hot button on the cursor
    bool close_top_window = false;    // the game asked to close the top window (Escape)
    bool input = false;               // a pad press or release, or ImGuiLayer::needs_refresh
    bool quiet_input = false;         // with input: only a Quiet one (ImGuiLayer::input_refresh)
    bool key_input = false;           // with input: a Keys one at most (a key, a click on the world)
    bool replay_stale = false;        // the font atlas changed under a kept Lua window (LuaUi::replay_stale)
};

constexpr HudPaintReason hud_paint_reason(const HudPaintInputs& in) {
    if (!in.cache_valid || in.refresh_unsubmitted || in.replay_stale) return HudPaintReason::Cache;
    if (in.refresh_pending || in.framebuffer_width != in.swapchain_width ||
        in.framebuffer_height != in.swapchain_height)
        return HudPaintReason::Window;
    if (in.dragging) return HudPaintReason::Cursor;
    if (in.close_top_window) return HudPaintReason::GameRequest;
    if (in.input)
        return in.quiet_input ? HudPaintReason::QuietInput
             : in.key_input   ? HudPaintReason::KeyInput
                              : HudPaintReason::Input;
    return HudPaintReason::Deadline;
}

// A routine refresh (Deadline) that would show nothing new is skipped (LuaUi::paint_needed), but the HUD still
// repaints at least this often: the client's own per-repaint work (ClientApp::draw_ui) keeps running.
inline constexpr std::chrono::milliseconds kMaxHudIdle{1000};

constexpr bool hud_deadline_paints(bool paint_needed, std::chrono::steady_clock::duration since_last_paint) {
    return paint_needed || since_last_paint >= kMaxHudIdle;
}

// Whether a routine refresh paints: always while skipping is off (ui.skip_unchanged_refreshes), else when
// hud_deadline_paints says so. Kept windows (hud_replay_allowed) do not depend on it.
constexpr bool hud_routine_paints(bool skipping, bool paint_needed, std::chrono::steady_clock::duration since_last_paint) {
    return !skipping || hud_deadline_paints(paint_needed, since_last_paint);
}

// A repaint for this reason may keep Lua windows whose inputs did not change: a routine one, or a quiet input's or a
// key's (the windows it changes draw again anyway: the hovered, active and focused ones and the readers, can_replay).
constexpr bool hud_reason_keeps(HudPaintReason reason) {
    return reason == HudPaintReason::Deadline || reason == HudPaintReason::QuietInput ||
           reason == HudPaintReason::KeyInput;
}

// Whether a repaint may keep Lua windows whose inputs did not change (ui/lua/window_replay.h): one whose reason keeps,
// and not the first after a repaint for any other reason (the follow-up), so what a click, a key or a request changed
// reaches every window, whichever drew first on that repaint.
constexpr bool hud_replay_allowed(HudPaintReason reason, HudPaintReason previous) {
    return hud_reason_keeps(reason) && hud_reason_keeps(previous);
}

// The follow-up to a repaint that kept nothing is still owed: the next routine refresh paints, every window live,
// even when no window's inputs changed (a window that drew before a click changed shared state would show the old
// state). It stays owed until a repaint is made (`previous` is the last repaint's reason).
constexpr bool hud_follow_up_due(HudPaintReason previous) {
    return previous != HudPaintReason::FreeRunning && !hud_reason_keeps(previous);
}

// Why a routine refresh painted, or that it was skipped (the performance window's "HUD refresh", HudRefreshMeter).
enum class HudRoutineCause : std::uint8_t {
    Skipped,       // nothing it would show changed
    LuaWindows,    // a Lua window's inputs changed, or one reads what changes all the time
    OtherWindows,  // a window that is not a Lua window was drawn (a C++ window, a plugin's, a script's)
    PluginRequest, // a timed request: a plugin's (request_ui_refresh) or the performance window's
    FollowUp,      // the repaint after one that kept nothing (hud_follow_up_due)
    AddOnCallback, // an add-on that draws on every refresh (Automation::draws_every_refresh)
    Idle,          // the once-a-second repaint (kMaxHudIdle)
    NotSkipping,   // skipping is off (ui.skip_unchanged_refreshes): every routine refresh paints
    TextField,     // a text field has the keyboard: its caret blinks (ImGuiLayer::text_field_active)
    Count
};

// One frame of the HUD, as the performance window counts it.
struct HudFrameSample {
    bool painted = false;  // the HUD was drawn
    bool reused = false;   // the cached HUD image was shown instead
    HudPaintReason reason = HudPaintReason::FreeRunning; // why it was drawn
    bool routine = false;  // a routine refresh came due (painted for `cause`, or skipped)
    HudRoutineCause cause = HudRoutineCause::Skipped;
    std::size_t lua_drawn = 0, lua_kept = 0;     // on a painted frame: Lua windows run, and kept as drawn
    std::size_t other_drawn = 0, other_kept = 0; // other ImGui windows drawn, and kept (a plugin's, ImGui skip-refresh)
};

// The last few seconds of HudFrameSamples, in whole-second buckets: rates per second and per paint.
class HudRefreshMeter {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t kSeconds = 5;
    struct Rates {
        float seconds = 0.0f; // the time the rates cover
        float frames = 0.0f, paints = 0.0f, reused = 0.0f, routine = 0.0f; // per second
        std::array<float, static_cast<std::size_t>(HudPaintReason::Count)> by_reason{};  // paints per second
        std::array<float, static_cast<std::size_t>(HudRoutineCause::Count)> by_cause{}; // routine refreshes per second
        float lua_drawn = 0.0f, lua_kept = 0.0f, other_drawn = 0.0f, other_kept = 0.0f; // per paint
    };
    void add(const HudFrameSample& s, Clock::time_point now);
    Rates rates(Clock::time_point now) const;

private:
    struct Bucket {
        std::int64_t second = -1;
        std::uint32_t frames = 0, paints = 0, reused = 0, routine = 0;
        std::array<std::uint32_t, static_cast<std::size_t>(HudPaintReason::Count)> by_reason{};
        std::array<std::uint32_t, static_cast<std::size_t>(HudRoutineCause::Count)> by_cause{};
        std::uint64_t lua_drawn = 0, lua_kept = 0, other_drawn = 0, other_kept = 0;
    };
    static std::int64_t second_of(Clock::time_point t) {
        return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
    }
    std::array<Bucket, kSeconds + 1> buckets_{}; // the seconds that ended, and the one running
};

inline void HudRefreshMeter::add(const HudFrameSample& s, Clock::time_point now) {
    const std::int64_t second = second_of(now);
    Bucket& b = buckets_[static_cast<std::size_t>(second % static_cast<std::int64_t>(buckets_.size()))];
    if (b.second != second) b = Bucket{second};
    ++b.frames;
    b.reused += s.reused;
    if (s.painted) {
        ++b.paints;
        ++b.by_reason[static_cast<std::size_t>(s.reason)];
        b.lua_drawn += s.lua_drawn;
        b.lua_kept += s.lua_kept;
        b.other_drawn += s.other_drawn;
        b.other_kept += s.other_kept;
    }
    if (s.routine) {
        ++b.routine;
        ++b.by_cause[static_cast<std::size_t>(s.cause)];
    }
}

// The whole seconds before the running one (up to kSeconds of them).
inline HudRefreshMeter::Rates HudRefreshMeter::rates(Clock::time_point now) const {
    Rates r;
    const std::int64_t current = second_of(now);
    Bucket sum;
    int seconds = 0;
    for (const Bucket& b : buckets_) {
        if (b.second < 0 || b.second >= current || current - b.second > static_cast<std::int64_t>(kSeconds)) continue;
        ++seconds;
        sum.frames += b.frames;
        sum.paints += b.paints;
        sum.reused += b.reused;
        sum.routine += b.routine;
        for (std::size_t i = 0; i < sum.by_reason.size(); ++i) sum.by_reason[i] += b.by_reason[i];
        for (std::size_t i = 0; i < sum.by_cause.size(); ++i) sum.by_cause[i] += b.by_cause[i];
        sum.lua_drawn += b.lua_drawn;
        sum.lua_kept += b.lua_kept;
        sum.other_drawn += b.other_drawn;
        sum.other_kept += b.other_kept;
    }
    if (seconds == 0) return r;
    const float s = static_cast<float>(seconds);
    r.seconds = s;
    r.frames = static_cast<float>(sum.frames) / s;
    r.paints = static_cast<float>(sum.paints) / s;
    r.reused = static_cast<float>(sum.reused) / s;
    r.routine = static_cast<float>(sum.routine) / s;
    for (std::size_t i = 0; i < r.by_reason.size(); ++i) r.by_reason[i] = static_cast<float>(sum.by_reason[i]) / s;
    for (std::size_t i = 0; i < r.by_cause.size(); ++i) r.by_cause[i] = static_cast<float>(sum.by_cause[i]) / s;
    if (sum.paints) {
        const float p = static_cast<float>(sum.paints);
        r.lua_drawn = static_cast<float>(sum.lua_drawn) / p;
        r.lua_kept = static_cast<float>(sum.lua_kept) / p;
        r.other_drawn = static_cast<float>(sum.other_drawn) / p;
        r.other_kept = static_cast<float>(sum.other_kept) / p;
    }
    return r;
}

inline constexpr const char* kHudPaintReasonNames[] = {"free running", "the refresh rate", "the cache", "the window",
                                                       "the cursor", "input", "a game request", "quiet input",
                                                       "a key or a click on the world"};
static_assert(std::size(kHudPaintReasonNames) == static_cast<std::size_t>(HudPaintReason::Count));
inline constexpr const char* kHudRoutineCauseNames[] = {"skipped", "a Lua window's inputs", "other windows",
                                                        "a timed request", "the follow-up to an input",
                                                        "an add-on drawing every refresh",
                                                        "the once-a-second repaint", "skipping off",
                                                        "a text field's caret"};
static_assert(std::size(kHudRoutineCauseNames) == static_cast<std::size_t>(HudRoutineCause::Count));

// The rates as /debug_hudstats prints them: how often the HUD is drawn and why, the routine refreshes skipped, and
// per paint the Lua and other windows drawn and kept.
inline std::vector<std::string> hud_rates_text(const HudRefreshMeter::Rates& r) {
    std::vector<std::string> lines;
    if (r.seconds <= 0.0f) {
        lines.emplace_back("no HUD frames counted yet");
        return lines;
    }
    auto share = [](float part, float whole) { return whole > 0.0f ? 100.0f * part / whole : 0.0f; };
    lines.push_back(std::format("last {:.0f} s: {:.1f} HUD paints/s of {:.1f} frames/s ({:.0f}%), cached HUD shown "
                                "{:.1f}/s",
                                r.seconds, r.paints, r.frames, share(r.paints, r.frames), r.reused));
    const float skipped = r.by_cause[static_cast<std::size_t>(HudRoutineCause::Skipped)];
    std::string causes;
    for (std::size_t i = 1; i < r.by_cause.size(); ++i)
        if (r.by_cause[i] > 0.0f)
            causes += std::format("{}{} {:.1f}/s", causes.empty() ? "" : ", ", kHudRoutineCauseNames[i], r.by_cause[i]);
    lines.push_back(std::format("routine refreshes {:.1f}/s, {:.1f} skipped ({:.0f}%){}{}", r.routine, skipped,
                                share(skipped, r.routine), causes.empty() ? "" : "; painted for ", causes));
    std::string reasons;
    for (std::size_t i = 0; i < r.by_reason.size(); ++i)
        if (r.by_reason[i] > 0.0f && i != static_cast<std::size_t>(HudPaintReason::Deadline))
            reasons += std::format("{}{} {:.1f}/s", reasons.empty() ? "" : ", ", kHudPaintReasonNames[i], r.by_reason[i]);
    if (!reasons.empty()) lines.push_back("other paints: " + reasons);
    lines.push_back(std::format("per paint: Lua windows {:.1f} drawn, {:.1f} kept ({:.0f}% kept); other windows {:.1f} "
                                "drawn, {:.1f} kept",
                                r.lua_drawn, r.lua_kept, share(r.lua_kept, r.lua_drawn + r.lua_kept), r.other_drawn,
                                r.other_kept));
    return lines;
}

// The other windows (the client's, plugins', scripts') each paint drew or kept, by name, over the same seconds as
// HudRefreshMeter: a window that comes and goes between paints (a stock window whose replacement lapses) shows here,
// where the last paint's list misses it. /debug_hudstats.
class HudWindowTally {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t kSeconds = HudRefreshMeter::kSeconds;
    static constexpr std::size_t kMaxNames = 64; // per second: names past it are not counted
    struct Count {
        std::uint32_t drawn = 0, kept = 0;
    };
    struct Totals {
        std::uint32_t paints = 0;
        std::map<std::string, Count, std::less<>> windows;
    };
    void paint(Clock::time_point now) { bucket(now).paints += 1; }
    void add(std::string_view name, bool kept, Clock::time_point now) {
        Bucket& b = bucket(now);
        auto it = b.windows.find(name);
        if (it == b.windows.end()) {
            if (b.windows.size() >= kMaxNames) return;
            it = b.windows.emplace(std::string(name), Count{}).first;
        }
        ++(kept ? it->second.kept : it->second.drawn);
    }
    // The whole seconds before the running one, as HudRefreshMeter::rates.
    Totals totals(Clock::time_point now) const {
        Totals t;
        const std::int64_t current = second_of(now);
        for (const Bucket& b : buckets_) {
            if (b.second < 0 || b.second >= current || current - b.second > static_cast<std::int64_t>(kSeconds)) continue;
            t.paints += b.paints;
            for (const auto& [name, c] : b.windows) {
                Count& sum = t.windows[name];
                sum.drawn += c.drawn;
                sum.kept += c.kept;
            }
        }
        return t;
    }

private:
    struct Bucket {
        std::int64_t second = -1;
        std::uint32_t paints = 0;
        std::map<std::string, Count, std::less<>> windows;
    };
    static std::int64_t second_of(Clock::time_point t) {
        return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
    }
    Bucket& bucket(Clock::time_point now) {
        const std::int64_t second = second_of(now);
        Bucket& b = buckets_[static_cast<std::size_t>(second % static_cast<std::int64_t>(buckets_.size()))];
        if (b.second != second) b = Bucket{second, 0, {}};
        return b;
    }
    std::array<Bucket, kSeconds + 1> buckets_{};
};

// "Name drawn 40, kept 110 of 150 paints, ..." (empty: no paints counted).
inline std::string hud_window_tally_text(const HudWindowTally::Totals& t) {
    if (t.paints == 0) return {};
    std::string text;
    for (const auto& [name, c] : t.windows) {
        text += std::format("{}{} drawn {}", text.empty() ? "" : ", ", name, c.drawn);
        if (c.kept) text += std::format(", kept {}", c.kept);
    }
    return std::format("other windows over {} paints: {}", t.paints, text.empty() ? "none" : text);
}

} // namespace hailstone::app
