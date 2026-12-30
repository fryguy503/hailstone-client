#pragma once

// The performance window (developer UI, Ctrl+Shift+P or ui.perf_window=1 in hailstone.ini): the frame rate and
// frame times, where each frame's time goes (the main loop's phases), frame generation's rates and costs, the
// renderers' counts, GPU and process memory, and the world and zone sessions' traffic.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "app/hud_refresh.h"
#include "render/device_status.h"
#include "render/frame_gen_logic.h"
#include "render/frame_waits.h"
#include "render/gpu_timer.h"
#include "render/swapchain_size.h"

namespace hailstone::net { class GameConnection; struct SessionStats; }
namespace hailstone::render {
struct ZoneRenderStats;
struct ActorRenderStats;
struct ObjectRenderStats;
struct FloraStats;
class Display;
struct PresentStats;
}
namespace hailstone { class SharedFileCache; }
namespace hailstone::ui::lua { class LuaUi; }

namespace hailstone::app {

// The main loop's phases, in the order run() marks them.
enum class FramePhase : std::uint8_t {
    Sleep,   // the --max-fps wait
    Update,  // login, connection, player movement, spawn smoothing
    Ui,      // ImGui and Lua windows
    Prepare, // setup before a frame: sky clock, pre-game, environment, weather, audio, particles, fog, haze
    Wait,    // Display::frame before recording, including setup and any waits for a frame slot and image
    Record,  // drawing the zone, actors and UI into the command buffer
    Present, // VkContext::end_frame: submit and present
    Count
};
inline constexpr std::size_t kFramePhases = static_cast<std::size_t>(FramePhase::Count);
using PhaseTimes = std::array<float, kFramePhases>;

// A frame that took this long against the typical frame time (`typical_ms`, 0 while unknown) is a hitch:
// kHitchScale times the typical frame, kHitchFloorMs at least.
inline constexpr float kHitchScale = 1.5f, kHitchFloorMs = 10.0f;
bool is_hitch(float frame_ms, float typical_ms);
// The same for a frame the background's cap held to `held_ms`: its wait does not count, but no more of it than the cap
// asks for, so a wake that came late does. A frame that keeps the cap's pace is none. Such frames stay out of the
// typical time (0, no other frame yet: the cap's own).
bool is_held_hitch(float frame_ms, float slept_ms, float held_ms, float typical_ms);
// The typical frame time hitches are measured against: a running average of the frames that were not hitches. A run
// of kHitchRunReset hitches in a row means the frame time itself changed (a heavier zone, a slower power state, a
// lower refresh): the average starts again from the frame that ends the run, so it does not call every frame a hitch
// for good.
inline constexpr int kHitchRunReset = 30;
struct HitchBaseline {
    float typical_ms = 0.0f; // 0 while unknown
    int run = 0;             // hitches in a row
    // Takes a frame's time; true when it was a hitch.
    bool add(float frame_ms);
};
// The log line for a hitch: its time, the typical time, then the phases that took 1 ms or more, longest first
// ("other" is the time no phase was charged with: events, the window system).
// `sections` (core/frame_sections.h) of 1 ms or more follow, longest first.
std::string hitch_text(float frame_ms, float typical_ms, const PhaseTimes& phases,
                       std::vector<std::pair<const char*, float>> sections = {});

struct SceneSplitSummary {
    std::uint64_t first = 0, last = 0;
    std::size_t frames = 0;
    std::array<std::size_t, render::SceneSplits::Count> occurrences{};
    std::array<std::uint64_t, render::SceneSplits::Count> pixels{};
};

// The frame sections (core/frame_sections.h) of the last `frames` frames: each one's average per frame and its
// slowest frame, longest average first, with the bytes each allocated a frame on average (frame_sections::add_bytes;
// a section with bytes and no time is listed too). A section missing from a frame counts 0 there. Names are compared
// by address, as frame_sections::add does (literals and frame_sections::intern).
class SectionAverages {
public:
    using Sections = std::vector<std::pair<const char*, float>>;
    using Allocations = std::vector<std::pair<const char*, std::size_t>>;
    struct Row {
        const char* name;
        float avg_ms;
        float max_ms;
        float avg_bytes = 0.0f;
        bool has_bytes = false;  // bytes were counted for it (the Lua windows), so 0 means none allocated
        std::size_t frames = 0;  // the frames it has time in: a part that waits (a delayed script) is in fewer
        float run_ms = 0.0f;     // its average in those frames
    };
    explicit SectionAverages(std::size_t frames = 60) : frames_(frames == 0 ? 1 : frames) { history_.reserve(frames_); }
    void add(Sections sections, Allocations bytes = {}) { add_swap(sections, bytes); }
    // add() without a copy: the frame's vectors go into the ring and come back holding the dropped frame's (or
    // empty), whose storage the caller reuses (frame_sections::take_into), so the steady state allocates nothing.
    void add_swap(Sections& sections, Allocations& bytes, float command_ms = 0.0f,
                  const render::SceneSplits& splits = {});
    float command_mean_ms() const;
    SceneSplitSummary split_summary() const;
    void clear() {
        history_.clear();
        head_ = 0;
    }
    std::vector<Row> rows() const;
    std::size_t frames() const { return history_.size(); }

private:
    struct Frame {
        Sections sections;
        Allocations bytes;
        float command_ms = 0.0f;
        render::SceneSplits splits;
    };
    std::size_t frames_;
    std::vector<Frame> history_; // a ring of up to frames_ frames
    std::size_t head_ = 0;       // next slot to write once full
};

// Each section's slowest frame since the last take (/debug_perfdump), its total and the frames it ran in, over every
// frame meanwhile: a part that runs a frame now and then (a lamp cache's occluder, a look put up) shows though it fell
// outside the 60 frames SectionAverages keeps. A name is in a frame's sections once (frame_sections::add adds up).
// add() looks each up by address and allocates only for a name it has not seen.
class SectionPeaks {
public:
    struct Row {
        const char* name = nullptr;
        float max_ms = 0.0f, total_ms = 0.0f;
        std::uint64_t frames = 0; // the frames it ran in
    };
    void add(const SectionAverages::Sections& sections);
    // The rows, slowest first, and the frames counted; then a new count starts (the names stay, at zero).
    std::vector<Row> take();
    std::uint64_t frames() const { return frames_; }

private:
    std::unordered_map<const char*, Row> rows_;
    std::uint64_t frames_ = 0;
};

// The "Frame sections" table's selector: every row, or the rows of one kind (core/frame_sections.h kind_of: the
// plugins', the scripts', the Lua UI's windows, or the client's own, every name without those prefixes).
enum class SectionShow : std::uint8_t { All, Plugins, Scripts, LuaWindows, Client };
bool section_shown(SectionShow show, const char* name);
// The rows' total average per frame, or nothing where rows nest (All, Client: "Lua UI frame" holds the Lua windows).
// A plugin's parts (frame_sections::is_plugin_part) are in its own rows, so not added.
std::optional<float> section_total_ms(SectionShow show, const std::vector<SectionAverages::Row>& rows);
// The table's columns, as it sorts by them: 0 the name, 1 the average, 2 the average in the frames it ran, 3 the
// slowest, 4 the frames it ran in, 5 the bytes. Ties keep their order.
void sort_section_rows(std::vector<SectionAverages::Row>& rows, int column, bool ascending);

// The "Frame sections" table is worked out again this often, not every frame: SectionAverages::rows goes over every
// section of 60 frames and sorts them (hundreds with plugin windows), and numbers that change every frame cannot be
// read anyway.
inline constexpr std::chrono::milliseconds kSectionsRefresh{500};
// Whether a view last worked out at `last` (the clock's epoch: never) is due again at `now`.
inline bool refresh_due(std::chrono::steady_clock::time_point last, std::chrono::steady_clock::time_point now,
                        std::chrono::steady_clock::duration every) {
    return last == std::chrono::steady_clock::time_point{} || now - last >= every;
}

// Keep skipped updates in elapsed time. A submission and its two possible presentations can succeed separately.
struct FrameRates {
    std::size_t submitted = 0;
    float rendered_fps = 0.0f;
    float displayed_fps = 0.0f;
    float generated_share = 0.0f;
    float real_fps = 0.0f;
    float repeated_fps = 0.0f;
};
FrameRates frame_rates(const std::vector<float>& ms, const std::vector<render::FrameOutcome>& outcomes);

struct PerfInputs {
    const render::ZoneRenderStats* zone = nullptr;
    const render::ActorRenderStats* actors = nullptr;
    const render::ObjectRenderStats* objects = nullptr;
    const render::FloraStats* grass = nullptr;
    const net::GameConnection* conn = nullptr;
    const render::Display* gpu = nullptr; // the GPU's name and memory heaps
    const SharedFileCache* shared_files = nullptr;
    std::string zone_name;
    std::size_t spawns = 0;
    glm::vec3 camera{0.0f};
    glm::vec2 display{0.0f};
    // The HUD's refreshes and kept windows ("HUD refresh"): the last seconds' counts, and the Lua UI's windows.
    const HudRefreshMeter* hud = nullptr;
    const ui::lua::LuaUi* lua_ui = nullptr;
    int ui_refresh_fps = 0; // ui.refresh_fps (0: Uncapped)
    bool hud_cached = false; // the HUD kept as an image between repaints this frame (hud_cache_used)
};

// A GPU sample can arrive after a zone transition or graphics change. Keep the history to a single setup.
struct MetalProfile {
    std::uint32_t world = 0;
    render::Extent scene, output;
    std::uint32_t samples = 0;
    std::string upscaler;
    std::string_view smaa;
    float sharpness = 0.0f;
    bool generation = false, focused = false;
    int updates = 0, draws = 0;
    bool operator==(const MetalProfile&) const = default;
};
MetalProfile metal_profile(const render::Display& display, std::uint32_t world, bool focused, int updates, int draws);

// /debug_perfdump's report: everything the window shows of where the time goes, as log lines. `frame_ms` and `phases`
// the same frames, oldest first. GPU readbacks have their own count and can lag the CPU frames.
struct PerfReport {
    std::string renderer, zone;
    std::size_t spawns = 0;
    std::vector<float> frame_ms;
    std::vector<PhaseTimes> phases;
    std::vector<SectionAverages::Row> sections, gpu_sections;
    std::size_t section_frames = 0;
    std::uint64_t cpu_first = 0, cpu_last = 0, cpu_age = 0, section_first = 0;
    std::optional<MetalProfile> metal;
    std::size_t gpu_frames = 0;
    std::uint64_t gpu_age = 0;
    float command_mean_ms = 0.0f;
    SceneSplitSummary splits;
    std::string present_mode; // empty: not known
    render::FrameWaits waits;
    // Since the last dump (SectionPeaks::take): each section's and GPU pass's slowest, over these many frames.
    std::vector<SectionPeaks::Row> peaks, gpu_peaks;
    std::uint64_t peak_frames = 0, gpu_peak_frames = 0;
};
// The lines: what was measured, and how it was presented; the frame rate (average, 1% low: the slowest 1% of frames' rate, and the frame times'
// median, p99 and slowest); each phase's average and slowest ("other": no phase's); then every section by average,
// with its slowest frame and the frames it ran in, and the GPU's passes when timed.
std::vector<std::string> perf_report_lines(const PerfReport& report);
// /debug_perfdump's lines for a module's presents since the last dump (render::Renderer::take_present_stats), as a
// frame-rate overlay counts them: the rate and 1% low of the intervals between presents, their p99 and slowest, the
// intervals of 10 ms and more, and the frames shown for more than one refresh.
std::vector<std::string> present_report_lines(const render::PresentStats& stats);
// /debug_perfdump's line for the zone in play, for comparing runs in different places: its time type (OP_NewZone) and
// whether the client lights it as outdoors (1, 2 and 5), whether it has water (unknown where the renderer cannot
// tell: a module without the GPU path, render::PortableZone::has_water), and whether the modern lighting needs the
// sun's shadow map there (render/sun_shadow_need.h).
struct ZoneTraits {
    int time_type = 0;
    bool outdoor = false;
    std::optional<bool> water;
    bool modern = false;
};
std::string zone_traits_line(const ZoneTraits& zone);
// /debug_perfdump's view: where the camera stands and looks (yaw and pitch in degrees, render/camera.h's: 0 along +X,
// positive turning toward +Y and looking up), its field of view (the game's units) and the window's pixels, so two
// dumps can be told to have seen the same scene, or not.
struct ViewTraits {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float yaw = 0.0f, pitch = 0.0f;
    float fov_units = 0.0f;
    std::uint32_t width = 0, height = 0;
};
std::string view_traits_line(const ViewTraits& view);
// /debug_perfdump's memory lines (render::MemoryReport, Display::memory_report): each heap's use and budget (and
// what the renderer's own allocations hold in it, where it counts them), then the renderer's named parts. A renderer
// that reports nothing says so.
std::vector<std::string> memory_report_lines(const render::MemoryReport& memory);
// /debug_perfdump's file under <data>/debug: perfdump-<renderer>-<zone>-<time>.txt ("none" without a zone), the time
// to the second, so dumps in several places and with each renderer sort and compare side by side.
std::string perf_dump_file_name(std::string_view renderer, std::string_view zone,
                                std::chrono::system_clock::time_point at);

class PerfUi {
public:
    using Clock = std::chrono::steady_clock;
    // At the top of each main-loop iteration; the time since the last call is the previous frame's time.
    void begin_frame();
    // The time source begin_frame and mark read (the steady clock; tests hold and advance a ManualClock).
    void set_clock(std::function<Clock::time_point()> clock) { clock_ = std::move(clock); }
    // At the end of `phase`: the time since the last mark (or begin_frame) is charged to it.
    void mark(FramePhase phase);
    // This frame is held to `cap` a second by the background's or a minimised window's cap, not the player's own
    // (0: it is not): that wait does not make it a hitch (is_held_hitch).
    void set_held_cap(int cap) { held_ms_ = cap > 0 ? 1000.0f / static_cast<float>(cap) : 0.0f; }
    void set_outcome(const render::FrameOutcome& outcome) { current_outcome_ = outcome; }
    float real_fps() const { return real_fps_; }
    float real_frame_ms() const { return real_frame_ms_; }
    void draw(const PerfInputs& in);

    void toggle() { set_open(!open_); }
    void set_open(bool open) {
        if (open_ && !open) reset_gpu_history();
        open_ = open;
    }
    void begin_metal_sample(std::uint64_t first_frame, const MetalProfile& profile);
    // Record completed frames even when a cached HUD does not redraw the performance window.
    void record_gpu(std::span<const render::GpuSection> passes, float command_ms,
                    const render::SceneSplits& splits = {});
    void reset_gpu_history();
    bool open() const { return open_; }
    // Each hitch (is_hitch) is logged with its phases (ui.perf_log_hitches).
    void set_log_hitches(bool on) { log_hitches_ = on; }
    // perf_report_lines of the history this window keeps (kept with the window closed too, unless paused), with each
    // section's slowest since the last report, whose count starts again.
    std::vector<std::string> report(std::string renderer, std::string zone, std::size_t spawns,
                                    std::string_view present_mode = {}, const render::FrameWaits& waits = {});
    bool log_hitches() const { return log_hitches_; }

private:
    static constexpr std::size_t kFrames = 300; // history kept for the graph and percentiles

    struct NetRate {
        Clock::time_point at{};
        std::uint64_t datagrams_sent = 0, datagrams_received = 0, bytes_sent = 0, bytes_received = 0;
        float sent_per_s = 0.0f, received_per_s = 0.0f, bytes_sent_per_s = 0.0f, bytes_received_per_s = 0.0f;
    };
    void session_section(const char* name, const std::optional<net::SessionStats>& stats, NetRate& rate);

    bool open_ = false;
    bool paused_ = false;
    bool log_hitches_ = false;
    HitchBaseline baseline_;
    float held_ms_ = 0.0f; // set_held_cap's frame time, for the frame under way
    std::function<Clock::time_point()> clock_ = Clock::now;
    Clock::time_point frame_start_{}, last_mark_{};
    std::uint64_t frames_ = 0;
    Clock::time_point started_ = Clock::now();
    std::array<float, kFrames> frame_ms_{};
    std::array<std::uint64_t, kFrames> frame_ids_{};
    std::array<PhaseTimes, kFrames> phase_ms_{};
    std::array<render::FrameOutcome, kFrames> outcomes_{};
    PhaseTimes current_{};
    SectionAverages sections_;
    SectionPeaks peaks_, gpu_peaks_; // since the last report
    SectionAverages::Sections taken_sections_; // the frame's sections, their storage recycled (add_swap)
    SectionAverages::Allocations taken_bytes_;
    // The GPU's passes (VkContext::gpu_sections, timed while the window is open), each frame read back once.
    SectionAverages gpu_sections_;
    SectionAverages::Sections gpu_taken_;
    SectionAverages::Allocations gpu_no_bytes_;
    std::uint64_t gpu_read_at_ = 0;
    std::optional<MetalProfile> metal_;
    std::uint64_t first_gpu_frame_ = 0;
    std::vector<SectionAverages::Row> section_rows_; // the table's rows, filtered, as of sections_at_
    std::optional<float> section_total_ms_;           // section_total_ms of them
    SectionShow section_show_ = SectionShow::All;
    int section_sort_column_ = 1; // the average, longest first, until a header is clicked
    bool section_sort_ascending_ = false;
    Clock::time_point sections_at_{};
    render::FrameOutcome current_outcome_{};
    Clock::time_point real_presented_at_{}, real_sample_at_{};
    unsigned real_frames_in_sample_ = 0;
    float real_fps_ = 0.0f, real_frame_ms_ = 0.0f;
    std::size_t head_ = 0;  // next slot to write
    std::size_t count_ = 0; // filled slots
    NetRate world_rate_, zone_rate_;
    // "HUD refresh": its lists worked out again with the sections (kSectionsRefresh).
    void hud_section(const PerfInputs& in);
    std::vector<std::pair<std::string, std::string>> volatile_windows_; // Lua window -> the call drawing it every time
    std::vector<std::pair<std::string, bool>> other_windows_;           // other ImGui window -> kept
    Clock::time_point hud_lists_at_{};
    // The window keeps its own drawing (ImGui's skip-refresh) between its updates, so that an open performance window
    // does not keep the HUD from skipping refreshes; "Update every refresh" draws it every time instead.
    bool update_every_refresh_ = false;
    Clock::time_point drawn_at_{};
    bool keep_drawing(Clock::time_point now) const;
};

} // namespace hailstone::app
