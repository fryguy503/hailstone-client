#include "app/perf_ui.h"

#include <imgui.h>
#include <imgui_internal.h> // the window's skip-refresh (keep_drawing)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <iterator>
#include <numeric>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/build_info.h"
#include "core/frame_sections.h"
#include "core/profile.h"
#include "core/ui_revision.h"
#include "ui/lua/lua_host.h"
#include "ui/lua/window_replay.h"
#include "core/log.h"
#include "core/shared_file_cache.h"
#include "net/game_connection.h"
#include "platform/process.h"
#include "render/actor_renderer.h"
#include "render/flora_selection.h"
#include "render/object_renderer.h"
#include "render/display.h"
#include "render/renderer.h"
#include "render/sun_shadow_need.h"
#include "render/upscaler_provider.h"
#include "render/zone_renderer.h"

namespace hailstone::app {

namespace {

constexpr const char* kPhaseNames[] = {"Sleep (--max-fps)", "Update", "UI", "Prepare", "Begin frame",
                                       "Record", "Present"};
static_assert(std::size(kPhaseNames) == static_cast<std::size_t>(FramePhase::Count));

std::string bytes_text(double b) {
    char buf[32];
    if (b >= 1024.0 * 1024.0 * 1024.0) std::snprintf(buf, sizeof buf, "%.2f GiB", b / (1024.0 * 1024.0 * 1024.0));
    else if (b >= 1024.0 * 1024.0) std::snprintf(buf, sizeof buf, "%.1f MiB", b / (1024.0 * 1024.0));
    else if (b >= 1024.0) std::snprintf(buf, sizeof buf, "%.1f KiB", b / 1024.0);
    else std::snprintf(buf, sizeof buf, "%.0f B", b);
    return buf;
}

void row(const char* label, const char* fmt, ...) IM_FMTARGS(2);
void row(const char* label, const char* fmt, ...) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted(label);
    ImGui::TableSetColumnIndex(1);
    va_list args;
    va_start(args, fmt);
    ImGui::TextV(fmt, args);
    va_end(args);
}

constexpr ImGuiTableFlags kTable = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;

// A failed counter read can leave one frame-only sample alongside good stage measurements.
bool has_elapsed_row(const std::vector<SectionAverages::Row>& rows) {
    return std::ranges::any_of(rows, [](const auto& r) { return std::string_view(r.name) == "Metal frame"; });
}

} // namespace

bool is_hitch(float frame_ms, float typical_ms) {
    // Half as long again as the typical frame, ten milliseconds at least: at 144 Hz a frame that misses one refresh
    // (13.9 ms) shows as a stutter, and a frame-rate overlay's 1% low counts it.
    return typical_ms > 0.0f && frame_ms >= std::max(kHitchFloorMs, typical_ms * kHitchScale);
}

bool is_held_hitch(float frame_ms, float slept_ms, float held_ms, float typical_ms) {
    const float late = frame_ms - std::min(slept_ms, held_ms);
    return late > held_ms && is_hitch(late, typical_ms > 0.0f ? typical_ms : held_ms);
}

bool HitchBaseline::add(float frame_ms) {
    if (!std::isfinite(frame_ms) || frame_ms < 0.0f) return false;
    if (is_hitch(frame_ms, typical_ms)) {
        if (++run < kHitchRunReset) return true;
        typical_ms = frame_ms; // (this frame is still logged as the hitch it was measured as)
        run = 0;
        return true;
    }
    run = 0;
    typical_ms = typical_ms > 0.0f ? typical_ms * 0.95f + frame_ms * 0.05f : frame_ms;
    return false;
}

MetalProfile metal_profile(const render::Display& display, std::uint32_t world, bool focused, int updates, int draws) {
    const auto& options = display.scene_options();
    const auto* provider = display.active_upscaler_provider();
    const auto samples = display.scene_samples();
    const auto smaa = render::smaa_running(options.smaa, samples, options.upscaler);
    return {world, display.scene_extent(), display.active_scene_rect().extent, samples,
            provider ? provider->name() : std::string(render::upscaler_name(options.upscaler)),
            render::smaa_preset_name(smaa), options.sharpness, display.frame_gen_stats().active,
            focused, updates, draws == 0 ? updates : draws};
}

std::vector<std::string> perf_report_lines(const PerfReport& r) {
    std::vector<std::string> lines;
    char buf[256];
    const auto line = [&](const char* format, auto... args) {
        std::snprintf(buf, sizeof buf, format, args...);
        lines.emplace_back(buf);
    };
    line("renderer %s, zone %s, %zu spawns", r.renderer.empty() ? "?" : r.renderer.c_str(),
         r.zone.empty() ? "none" : r.zone.c_str(), r.spawns);
    if (r.metal) {
        const auto& m = *r.metal;
        line("Metal profile, build %s, %s, update cap %d, draw cap %d (0 unlimited, -1 paused)",
             build_version(), m.focused ? "focused" : "background", m.updates, m.draws);
        line("Metal scene %ux%u to %ux%u, upscaler %s, samples %u, SMAA %s, sharpness %.2f, frame generation %s",
             m.scene.width, m.scene.height, m.output.width, m.output.height, m.upscaler.c_str(), m.samples,
             std::string(m.smaa).c_str(), static_cast<double>(m.sharpness), m.generation ? "on" : "off");
    }
    if (!r.present_mode.empty())
        line("present mode %s; a frame waits %.2f ms for the GPU and %.2f ms for the display (mean of the last frames)",
             r.present_mode.c_str(), static_cast<double>(r.waits.gpu_mean_ms),
             static_cast<double>(r.waits.display_mean_ms));
    if (!r.present_mode.empty() && r.waits.shown_mean < 0.995f)
        line("%.0f %% of frames acquired a drawable, the rest rendered offscreen (running mean)",
             static_cast<double>(r.waits.shown_mean) * 100.0);
    if (r.waits.no_drawable)
        line("frames skipped without a drawable since device start: %llu",
             static_cast<unsigned long long>(r.waits.no_drawable));
    const auto& presentation = r.waits.presentation;
    if (presentation.displayed || presentation.dropped) {
        line("Metal drawable callbacks this timing session: %llu displayed, %llu dropped",
             static_cast<unsigned long long>(presentation.displayed), static_cast<unsigned long long>(presentation.dropped));
        if (presentation.interval_ms > 0.0)
            line("Metal display cadence: %.1f FPS (%.3f ms between displays, running mean)",
                 1000.0 / presentation.interval_ms, presentation.interval_ms);
    }
    if (r.frame_ms.empty()) {
        lines.emplace_back("no frames measured yet");
        return lines;
    }
    if (r.cpu_first) {
        line("CPU update IDs %llu..%llu, sections %llu..%llu, last sample %llu updates ago",
             static_cast<unsigned long long>(r.cpu_first), static_cast<unsigned long long>(r.cpu_last),
             static_cast<unsigned long long>(r.section_first), static_cast<unsigned long long>(r.cpu_last),
             static_cast<unsigned long long>(r.cpu_age));
    }
    const auto n = r.frame_ms.size();
    std::vector<float> sorted = r.frame_ms;
    std::sort(sorted.begin(), sorted.end());
    const float sum = std::accumulate(sorted.begin(), sorted.end(), 0.0f);
    const float avg = sum / static_cast<float>(n);
    const std::size_t worst = std::max<std::size_t>(1, n / 100);
    const float worst_avg =
        std::accumulate(sorted.end() - static_cast<std::ptrdiff_t>(worst), sorted.end(), 0.0f) / static_cast<float>(worst);
    const auto fps = [](float ms) { return static_cast<double>(ms > 0.0f ? 1000.0f / ms : 0.0f); };
    line("%zu frames: %.1f FPS average (%.2f ms), 1%% low %.1f FPS; frame times p50 %.2f, p99 %.2f, slowest %.2f ms", n,
         fps(avg), static_cast<double>(avg), fps(worst_avg), static_cast<double>(sorted[n / 2]),
         static_cast<double>(sorted[std::min(n - 1, n * 99 / 100)]), static_cast<double>(sorted.back()));
    PhaseTimes total{}, slowest{};
    float other_total = 0.0f, other_slowest = 0.0f;
    const auto frames = std::min(n, r.phases.size());
    for (std::size_t f = 0; f < frames; ++f) {
        float marked = 0.0f;
        for (std::size_t p = 0; p < kFramePhases; ++p) {
            total[p] += r.phases[f][p];
            slowest[p] = std::max(slowest[p], r.phases[f][p]);
            marked += r.phases[f][p];
        }
        const float other = std::max(0.0f, r.frame_ms[n - frames + f] - marked);
        other_total += other;
        other_slowest = std::max(other_slowest, other);
    }
    if (frames) {
        lines.emplace_back("phases, ms a frame (average / slowest):");
        for (std::size_t p = 0; p < kFramePhases; ++p)
            line("  %s: %.3f / %.3f", kPhaseNames[p], static_cast<double>(total[p] / static_cast<float>(frames)),
                 static_cast<double>(slowest[p]));
        line("  other: %.3f / %.3f", static_cast<double>(other_total / static_cast<float>(frames)),
             static_cast<double>(other_slowest));
    }
    const auto rows = [&](const char* title, const std::vector<SectionAverages::Row>& list, std::size_t samples) {
        if (list.empty()) return;
        line("%s over the last %zu frames, ms (average / slowest, frames it ran in):", title, samples);
        for (const auto& row : list)
            line("  %s: %.3f / %.3f, %zu", row.name, static_cast<double>(row.avg_ms), static_cast<double>(row.max_ms),
                 row.frames);
    };
    rows("frame sections", r.sections, r.section_frames);
    if (r.gpu_frames)
        line("GPU samples: %zu, last readback %llu updates ago", r.gpu_frames,
             static_cast<unsigned long long>(r.gpu_age));
    if (r.command_mean_ms > 0.0f) {
        line("Metal command buffer elapsed: %.3f ms mean (separate from pass totals)",
             static_cast<double>(r.command_mean_ms));
        if (has_elapsed_row(r.gpu_sections)) {
            if (r.gpu_sections.size() > 1)
                lines.emplace_back("Metal stage span unavailable, some samples have only command buffer time");
        } else if (!r.gpu_sections.empty()) {
            double span_ms = 0.0, uncovered_ms = 0.0;
            for (const auto& row : r.gpu_sections) {
                span_ms += row.avg_ms;
                if (std::string_view(row.name).starts_with("unattributed ")) uncovered_ms += row.avg_ms;
            }
            line("Metal stage span: %.3f ms, %.3f attributed, %.3f uncovered (can include MetalFX and scheduling)",
                 span_ms, span_ms - uncovered_ms, uncovered_ms);
        }
    }
    if (r.splits.frames) {
        constexpr std::array names{
            "visibility (depth read)", "stationary capture (depth read)", "clouds (depth read)", "lamp light (depth test)",
            "world projectors (depth copy)", "  ring", "  decals", "translucent snapshot (depth copy)",
            "  color copy", "  water", "  flames", "  motes", "  bolts", "  particles", "snapshot omitted"};
        static_assert(names.size() == render::SceneSplits::Count);
        line("Metal scene splits over %zu samples (frame IDs %llu..%llu), reasons can overlap",
             r.splits.frames, static_cast<unsigned long long>(r.splits.first),
             static_cast<unsigned long long>(r.splits.last));
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (!r.splits.occurrences[i]) continue;
            line("  %s: %zu frame%s (%.1f %%), %llu scene pixels total", names[i], r.splits.occurrences[i],
                 r.splits.occurrences[i] == 1 ? "" : "s",
                 100.0 * static_cast<double>(r.splits.occurrences[i]) / static_cast<double>(r.splits.frames),
                 static_cast<unsigned long long>(r.splits.pixels[i]));
        }
    }
    rows("GPU passes", r.gpu_sections, r.gpu_frames);
    if (r.gpu_sections.empty())
        lines.emplace_back(r.metal ? "GPU passes: awaiting current Metal samples"
                                   : "GPU passes: not timed (they are while the performance window, /perf, is open)");
    const auto peaks = [&](const char* title, const std::vector<SectionPeaks::Row>& list, std::uint64_t counted) {
        if (list.empty()) return;
        line("%s since the last dump, over %llu frames, ms (slowest / average in the frames it ran in, frames it ran "
             "in):",
             title, static_cast<unsigned long long>(counted));
        for (const auto& p : list)
            line("  %s: %.3f / %.3f, %llu", p.name, static_cast<double>(p.max_ms),
                 static_cast<double>(p.total_ms / static_cast<float>(std::max<std::uint64_t>(p.frames, 1))),
                 static_cast<unsigned long long>(p.frames));
    };
    peaks("slowest frame sections", r.peaks, r.peak_frames);
    peaks("slowest GPU passes", r.gpu_peaks, r.gpu_peak_frames);
    return lines;
}

std::vector<std::string> present_report_lines(const render::PresentStats& p) {
    std::vector<std::string> lines;
    char buf[256];
    if (!p.presents) {
        lines.emplace_back("presents since the last dump: none timed");
        return lines;
    }
    const auto ms_of = [](std::size_t bucket) {
        return bucket + 1 == render::PresentStats::kBuckets ? 50.0 : (static_cast<double>(bucket) + 0.5) / 10.0;
    };
    // The slowest 1% of intervals, from the top bucket down.
    const std::uint64_t worst = std::max<std::uint64_t>(1, p.presents / 100);
    std::uint64_t left = worst;
    double worst_sum = 0.0;
    for (std::size_t b = render::PresentStats::kBuckets; b-- > 0 && left;) {
        const std::uint64_t take = std::min<std::uint64_t>(left, p.intervals[b]);
        worst_sum += static_cast<double>(take) * ms_of(b);
        left -= take;
    }
    std::uint64_t below = 0, over_10 = 0;
    double p99 = 0.0;
    for (std::size_t b = 0; b < render::PresentStats::kBuckets; ++b) {
        below += p.intervals[b];
        if (p99 == 0.0 && below * 100 >= p.presents * 99) p99 = ms_of(b);
        if (b >= 100) over_10 += p.intervals[b];
    }
    const double average = p.total_ms / static_cast<double>(p.presents);
    const double worst_avg = worst_sum / static_cast<double>(worst);
    std::snprintf(buf, sizeof buf,
                  "presents since the last dump: %llu over %.1f s, %.1f FPS average, 1%% low %.1f FPS; intervals p99 "
                  "%.2f ms, slowest %.2f ms, %llu of 10 ms or more",
                  static_cast<unsigned long long>(p.presents), p.total_ms / 1000.0, 1000.0 / average,
                  worst_avg > 0.0 ? 1000.0 / worst_avg : 0.0, p99, static_cast<double>(p.slowest_ms),
                  static_cast<unsigned long long>(over_10));
    lines.emplace_back(buf);
    std::snprintf(buf, sizeof buf,
                  "  shown for more than one refresh: %llu (most %.2f refreshes); the GPU's slowest frame %.2f ms",
                  static_cast<unsigned long long>(p.held), static_cast<double>(p.most_refreshes),
                  static_cast<double>(p.gpu_slowest_ms));
    lines.emplace_back(buf);
    if (p.slow_count) {
        lines.emplace_back("  the slowest presents, ms (interval: wait for GPU, prepare, record, execute and present; GPU "
                           "frame; refreshes):");
        for (std::size_t i = 0; i < p.slow_count; ++i) {
            const auto& s = p.slowest[i];
            std::snprintf(buf, sizeof buf, "    %.2f: %.2f, %.2f, %.2f, %.2f; %.2f; %.2f", static_cast<double>(s.interval),
                          static_cast<double>(s.wait), static_cast<double>(s.prepare), static_cast<double>(s.record),
                          static_cast<double>(s.present), static_cast<double>(s.gpu), static_cast<double>(s.refreshes));
            lines.emplace_back(buf);
        }
    }
    return lines;
}

std::string perf_dump_file_name(std::string_view renderer, std::string_view zone,
                                std::chrono::system_clock::time_point at) {
    return std::format("perfdump-{}-{}-{:%Y%m%d-%H%M%S}.txt", renderer.empty() ? "unknown" : renderer,
                       zone.empty() ? "none" : zone, std::chrono::floor<std::chrono::seconds>(at));
}

std::string zone_traits_line(const ZoneTraits& z) {
    const char* water = z.water ? (*z.water ? "yes" : "no") : "unknown";
    // render::sun_shadow_map_needed's answer; unknown where it would turn on the water alone and that is not known.
    const char* sun = !z.modern               ? "no (classic lighting)"
                      : !z.outdoor && !z.water ? "unknown"
                      : render::sun_shadow_map_needed(true, true, z.outdoor, z.water.value_or(false)) ? "yes"
                                                                                                     : "no";
    return std::format("zone: time type {} ({}), water {}, sun shadow map needed {}", z.time_type,
                       z.outdoor ? "outdoors" : "indoors", water, sun);
}

std::string view_traits_line(const ViewTraits& v) {
    return std::format("view: camera at {:.1f}, {:.1f}, {:.1f}, yaw {:.1f}, pitch {:.1f}, field of view {:.0f}, "
                       "window {} x {}",
                       v.x, v.y, v.z, v.yaw, v.pitch, v.fov_units, v.width, v.height);
}

std::vector<std::string> memory_report_lines(const render::MemoryReport& m) {
    std::vector<std::string> lines;
    if (m.heaps.empty() && m.items.empty()) {
        lines.emplace_back("memory: the renderer reports none");
        return lines;
    }
    const auto mib = [](std::uint64_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); };
    lines.push_back(std::format("memory, MiB ({}):", m.budget_known ? "the driver's figures" : "estimated"));
    for (std::size_t h = 0; h < m.heaps.size(); ++h) {
        const auto& b = m.heaps[h];
        std::string line = std::format("  heap {} ({}): {:.1f} of {:.1f} budget", h, b.device_local ? "VRAM" : "system",
                                       mib(b.usage), mib(b.budget));
        if (b.allocations) line += std::format("; {:.1f} in {} allocations", mib(b.allocated), b.allocations);
        lines.push_back(std::move(line));
    }
    for (const auto& item : m.items) lines.push_back(std::format("  {}: {:.1f}", item.name, mib(item.bytes)));
    return lines;
}

std::vector<std::string> PerfUi::report(std::string renderer, std::string zone, std::size_t spawns,
                                        std::string_view present_mode, const render::FrameWaits& waits) {
    PerfReport r;
    r.present_mode = present_mode;
    r.waits = waits;
    r.metal = metal_;
    r.renderer = std::move(renderer);
    r.zone = std::move(zone);
    r.spawns = spawns;
    for (std::size_t i = 0; i < count_; ++i) {
        const auto at = (head_ + kFrames - count_ + i) % kFrames;
        r.frame_ms.push_back(frame_ms_[at]);
        r.phases.push_back(phase_ms_[at]);
    }
    r.sections = sections_.rows();
    r.gpu_sections = gpu_sections_.rows();
    r.gpu_frames = gpu_sections_.frames();
    r.gpu_age = frames_ - gpu_read_at_;
    r.command_mean_ms = gpu_sections_.command_mean_ms();
    r.splits = gpu_sections_.split_summary();
    r.section_frames = sections_.frames();
    if (count_) {
        r.cpu_first = frame_ids_[(head_ + kFrames - count_) % kFrames];
        r.cpu_last = frame_ids_[(head_ + kFrames - 1) % kFrames];
        r.cpu_age = frames_ - 1 - r.cpu_last;
        r.section_first = frame_ids_[(head_ + kFrames - r.section_frames) % kFrames];
    }
    r.peak_frames = peaks_.frames();
    r.peaks = peaks_.take();
    r.gpu_peak_frames = gpu_peaks_.frames();
    r.gpu_peaks = gpu_peaks_.take();
    return perf_report_lines(r);
}

std::string hitch_text(float frame_ms, float typical_ms, const PhaseTimes& phases,
                       std::vector<std::pair<const char*, float>> sections) {
    std::vector<std::pair<float, const char*>> parts;
    float marked = 0.0f;
    for (std::size_t p = 0; p < kFramePhases; ++p) {
        marked += phases[p];
        parts.emplace_back(phases[p], kPhaseNames[p]);
    }
    parts.emplace_back(frame_ms - marked, "other");
    std::stable_sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    char buf[64];
    std::snprintf(buf, sizeof buf, "hitch %.1f ms (typical %.1f):", static_cast<double>(frame_ms),
                  static_cast<double>(typical_ms));
    std::string text = buf;
    for (const auto& [ms, name] : parts) {
        if (ms < 1.0f) break;
        std::snprintf(buf, sizeof buf, " %s %.1f", name, static_cast<double>(ms));
        text += buf;
    }
    std::stable_sort(sections.begin(), sections.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    const char* sep = "; in it:";
    for (const auto& [name, ms] : sections) {
        if (ms < 1.0f) break;
        std::snprintf(buf, sizeof buf, "%s %s %.1f", sep, name, static_cast<double>(ms));
        text += buf;
        sep = ",";
    }
    return text;
}

float SectionAverages::command_mean_ms() const {
    if (history_.empty()) return 0.0f;
    float sum = 0.0f;
    for (const auto& frame : history_) sum += frame.command_ms;
    return sum / static_cast<float>(history_.size());
}

SceneSplitSummary SectionAverages::split_summary() const {
    SceneSplitSummary summary;
    for (const auto& frame : history_) {
        const auto& splits = frame.splits;
        if (!splits.frame) continue;
        if (!summary.frames || splits.frame < summary.first) summary.first = splits.frame;
        summary.last = std::max(summary.last, splits.frame);
        ++summary.frames;
        for (std::size_t i = 0; i < splits.reasons.size(); ++i) {
            if (!splits.reasons[i]) continue;
            ++summary.occurrences[i];
            summary.pixels[i] += splits.pixels;
        }
    }
    return summary;
}

void SectionAverages::add_swap(Sections& sections, Allocations& bytes, float command_ms,
                               const render::SceneSplits& splits) {
    if (history_.size() < frames_) {
        history_.push_back(Frame{std::move(sections), std::move(bytes), command_ms, splits});
        sections.clear(); // (moved from: valid, its state unspecified)
        bytes.clear();
        return;
    }
    Frame& slot = history_[head_];
    slot.command_ms = command_ms;
    slot.splits = splits;
    slot.sections.swap(sections);
    slot.bytes.swap(bytes);
    head_ = (head_ + 1) % frames_;
}

void SectionPeaks::add(const SectionAverages::Sections& sections) {
    ++frames_;
    for (const auto& [name, ms] : sections) {
        Row& r = rows_[name];
        r.name = name;
        r.max_ms = std::max(r.max_ms, ms);
        r.total_ms += ms;
        ++r.frames;
    }
}

std::vector<SectionPeaks::Row> SectionPeaks::take() {
    std::vector<Row> out;
    out.reserve(rows_.size());
    for (auto& [name, r] : rows_) {
        if (r.frames) out.push_back(r);
        r = Row{name}; // kept, so the next count's frames allocate nothing for it
    }
    frames_ = 0;
    std::sort(out.begin(), out.end(), [](const Row& a, const Row& b) {
        return a.max_ms != b.max_ms ? a.max_ms > b.max_ms : std::string_view(a.name) < std::string_view(b.name);
    });
    return out;
}

std::vector<SectionAverages::Row> SectionAverages::rows() const {
    std::vector<Row> out;
    // Names match by address (frame_sections::add); an index keeps this linear in the entries, with hundreds of
    // sections (plugin windows', lua_host.cpp kPluginSections) over 60 frames.
    std::unordered_map<const char*, std::size_t> index;
    auto row = [&out, &index](const char* name) -> Row& {
        auto [it, added] = index.try_emplace(name, out.size());
        if (added) out.push_back(Row{name, 0.0f, 0.0f, 0.0f, false});
        return out[it->second];
    };
    for (const Frame& frame : history_) {
        for (const auto& [name, ms] : frame.sections) {
            Row& r = row(name);
            r.avg_ms += ms; // the sums until the division below
            r.max_ms = std::max(r.max_ms, ms);
            ++r.frames; // (a name is in a frame's sections once: frame_sections::add adds up)
        }
        for (const auto& [name, b] : frame.bytes) {
            Row& r = row(name);
            r.avg_bytes += static_cast<float>(b);
            r.has_bytes = true;
        }
    }
    const auto n = static_cast<float>(std::max<std::size_t>(1, history_.size()));
    for (Row& r : out) {
        r.run_ms = r.frames ? r.avg_ms / static_cast<float>(r.frames) : 0.0f;
        r.avg_ms /= n;
        r.avg_bytes /= n;
    }
    std::stable_sort(out.begin(), out.end(), [](const Row& a, const Row& b) { return a.avg_ms > b.avg_ms; });
    return out;
}

bool section_shown(SectionShow show, const char* name) {
    using core::frame_sections::Kind;
    const Kind kind = core::frame_sections::kind_of(name ? name : "");
    switch (show) {
    case SectionShow::All: return true;
    case SectionShow::Plugins: return kind == Kind::Plugin;
    case SectionShow::Scripts: return kind == Kind::Script;
    case SectionShow::LuaWindows: return kind == Kind::LuaWindow;
    case SectionShow::Client: return kind == Kind::Client;
    }
    return true;
}

std::optional<float> section_total_ms(SectionShow show, const std::vector<SectionAverages::Row>& rows) {
    if (show == SectionShow::All || show == SectionShow::Client) return std::nullopt;
    float total = 0.0f;
    for (const auto& r : rows)
        if (!core::frame_sections::is_plugin_part(r.name)) total += r.avg_ms;
    return total;
}

void sort_section_rows(std::vector<SectionAverages::Row>& rows, int column, bool ascending) {
    auto key_less = [column](const SectionAverages::Row& a, const SectionAverages::Row& b) {
        switch (column) {
        case 0: return std::string_view(a.name) < std::string_view(b.name);
        case 2: return a.run_ms < b.run_ms;
        case 3: return a.max_ms < b.max_ms;
        case 4: return a.frames < b.frames;
        case 5: return a.avg_bytes < b.avg_bytes;
        default: return a.avg_ms < b.avg_ms;
        }
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const SectionAverages::Row& a, const SectionAverages::Row& b) {
        return ascending ? key_less(a, b) : key_less(b, a);
    });
}

FrameRates frame_rates(const std::vector<float>& ms, const std::vector<render::FrameOutcome>& outcomes) {
    FrameRates r;
    const float total = std::accumulate(ms.begin(), ms.end(), 0.0f);
    if (total <= 0.0f || outcomes.size() != ms.size()) return r;
    std::size_t images = 0, generated = 0, real = 0, repeats = 0;
    for (const auto& f : outcomes) {
        r.submitted += f.submitted;
        images += f.images();
        generated += f.generated;
        real += f.presented;
        repeats += f.repeated;
    }
    const float hz = 1000.0f / total;
    r.rendered_fps = hz * static_cast<float>(r.submitted);
    r.displayed_fps = hz * static_cast<float>(images);
    r.real_fps = hz * static_cast<float>(real);
    r.repeated_fps = hz * static_cast<float>(repeats);
    if (r.submitted) r.generated_share = static_cast<float>(generated) / static_cast<float>(r.submitted);
    return r;
}

void PerfUi::begin_frame() {
    core::profile::frame_mark();
    if (!open_ && (metal_ || gpu_sections_.frames())) reset_gpu_history(); // the window's close button
    auto now = clock_();
    // Measure the cadence of real presents, including elapsed time on skipped iterations. The HUD's cadence
    // remains independent of the performance window's Pause button and of generated images.
    if (current_outcome_.presented) {
        if (real_presented_at_ != Clock::time_point{}) {
            real_frame_ms_ = std::chrono::duration<float, std::milli>(now - real_presented_at_).count();
            ++real_frames_in_sample_;
            const auto sample = now - real_sample_at_;
            if (sample >= std::chrono::milliseconds{250}) {
                real_fps_ = static_cast<float>(real_frames_in_sample_) / std::chrono::duration<float>(sample).count();
                real_frames_in_sample_ = 0;
                real_sample_at_ = now;
            }
        } else {
            real_sample_at_ = now;
        }
        real_presented_at_ = now;
    }
    if (frames_++ > 0) {
        float frame = std::chrono::duration<float, std::milli>(now - frame_start_).count();
        // Into vectors that come back from the ring (add_swap): no allocation a frame, even with the window closed.
        core::frame_sections::take_into(taken_sections_);
        core::frame_sections::take_bytes_into(taken_bytes_);
        const float typical = baseline_.typical_ms;
        const float slept = current_[static_cast<std::size_t>(FramePhase::Sleep)];
        const bool hitch = held_ms_ > 0.0f ? is_held_hitch(frame, slept, held_ms_, typical) : baseline_.add(frame);
        if (hitch && log_hitches_)
            log::info("perf: {}", hitch_text(frame, typical, current_, taken_sections_));
        if (!paused_) {
            frame_ms_[head_] = frame;
            frame_ids_[head_] = frames_ - 1;
            phase_ms_[head_] = current_;
            peaks_.add(taken_sections_);
            sections_.add_swap(taken_sections_, taken_bytes_);
            outcomes_[head_] = current_outcome_;
            head_ = (head_ + 1) % kFrames;
            count_ = std::min(count_ + 1, kFrames);
        }
    }
    current_.fill(0.0f);
    current_outcome_ = {};
    held_ms_ = 0.0f;
    frame_start_ = last_mark_ = now;
}

void PerfUi::mark(FramePhase phase) {
    auto now = clock_();
    current_[static_cast<std::size_t>(phase)] += std::chrono::duration<float, std::milli>(now - last_mark_).count();
    last_mark_ = now;
}

void PerfUi::session_section(const char* name, const std::optional<net::SessionStats>& stats, NetRate& rate) {
    if (!stats) {
        row(name, "not connected");
        return;
    }
    const net::SessionStats& s = *stats;
    // Rates over at least a second, so they don't flicker.
    auto now = Clock::now();
    float dt = std::chrono::duration<float>(now - rate.at).count();
    if (rate.at == Clock::time_point{} || s.datagrams_sent < rate.datagrams_sent) {
        rate = NetRate{now, s.datagrams_sent, s.datagrams_received, s.bytes_sent, s.bytes_received};
    } else if (dt >= 1.0f) {
        rate.sent_per_s = static_cast<float>(s.datagrams_sent - rate.datagrams_sent) / dt;
        rate.received_per_s = static_cast<float>(s.datagrams_received - rate.datagrams_received) / dt;
        rate.bytes_sent_per_s = static_cast<float>(s.bytes_sent - rate.bytes_sent) / dt;
        rate.bytes_received_per_s = static_cast<float>(s.bytes_received - rate.bytes_received) / dt;
        rate.at = now;
        rate.datagrams_sent = s.datagrams_sent;
        rate.datagrams_received = s.datagrams_received;
        rate.bytes_sent = s.bytes_sent;
        rate.bytes_received = s.bytes_received;
    }
    row(name, "rtt %d ms, %d queued", s.rtt_ms, s.queued_packets);
    row("  sent", "%.0f/s (%s/s), %llu total (%s), %llu acks", rate.sent_per_s, bytes_text(rate.bytes_sent_per_s).c_str(),
        static_cast<unsigned long long>(s.datagrams_sent), bytes_text(static_cast<double>(s.bytes_sent)).c_str(),
        static_cast<unsigned long long>(s.acks_sent));
    row("  received", "%.0f/s (%s/s), %llu total (%s)", rate.received_per_s,
        bytes_text(rate.bytes_received_per_s).c_str(), static_cast<unsigned long long>(s.datagrams_received),
        bytes_text(static_cast<double>(s.bytes_received)).c_str());
    row("  resends", "%lld timeout, %lld fast", static_cast<long long>(s.timeout_resends),
        static_cast<long long>(s.fast_resends));
    row("  dropped", "%llu duplicate, %llu early, %llu bad", static_cast<unsigned long long>(s.duplicates),
        static_cast<unsigned long long>(s.early), static_cast<unsigned long long>(s.bad));
    row("  longest stall", "%lld ms", static_cast<long long>(s.longest_stall_ms));
}

// Whether the window can keep its last drawing this refresh (ImGui's skip-refresh): drawn less than kSectionsRefresh
// ago, up on the last frame, and not hovered, held, moved or showing a popup. As the client keeps a Lua window
// (ui/lua/window_replay.cpp can_replay).
bool PerfUi::keep_drawing(Clock::time_point now) const {
    if (drawn_at_ == Clock::time_point{} || now - drawn_at_ >= kSectionsRefresh) return false;
    ImGuiContext& g = *GImGui;
    const ImGuiWindow* w = ImGui::FindWindowByName("Performance");
    if (!w || w->LastFrameActive != g.FrameCount - 1 || !w->WasActive || w->Hidden || w->HiddenFramesCannotSkipItems > 0 ||
        w->BeginCountPreviousFrame != 1)
        return false;
    auto in_window = [w](const ImGuiWindow* x) { return x && x->RootWindow == w; };
    if (in_window(g.HoveredWindow) || in_window(g.ActiveIdWindow) || in_window(g.MovingWindow) ||
        (g.NavCursorVisible && in_window(g.NavWindow)) || !g.OpenPopupStack.empty())
        return false;
    return ui::lua::draw_lists_keepable(*w, g.IO.Fonts->TexData);
}

namespace {

// An ImGui window's name as its title shows it ("Inventory###modern.InventoryWindow": "Inventory").
std::string window_title(const char* name) {
    std::string_view n(name ? name : "");
    if (const auto id = n.find("##"); id != 0 && id != std::string_view::npos) n = n.substr(0, id);
    return std::string(n);
}

} // namespace

// "HUD refresh": how often the HUD is drawn and why, how many routine refreshes are skipped, and per paint how many
// windows run and how many are kept as drawn (docs/dev-ui.md "Kept windows").
void PerfUi::hud_section(const PerfInputs& in) {
    if (!in.hud || !ImGui::CollapsingHeader("HUD refresh (last 5 s)", ImGuiTreeNodeFlags_DefaultOpen)) return;
    const auto now = Clock::now();
    if (in.ui_refresh_fps <= 0)
        ImGui::TextUnformatted("UI Refresh Rate: Uncapped (the HUD is drawn every frame)");
    else if (in.hud_cached)
        ImGui::Text("UI Refresh Rate: %d FPS, the HUD cached between repaints", in.ui_refresh_fps);
    else
        ImGui::Text("UI Refresh Rate: %d FPS, but the HUD is drawn every frame now (login, loading, a question)",
                    in.ui_refresh_fps);
    ImGui::Checkbox("Update every refresh", &update_every_refresh_);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Off, this window updates twice a second and keeps its drawing between, so having it\n"
                          "open does not keep the HUD from skipping refreshes. On, it is drawn on every refresh\n"
                          "and counts as a window that changes.");
    const HudRefreshMeter::Rates r = in.hud->rates(now);
    if (r.seconds <= 0.0f) {
        ImGui::TextDisabled("collecting...");
        return;
    }
    auto share = [](float part, float whole) { return whole > 0.0f ? 100.0f * part / whole : 0.0f; };
    if (ImGui::BeginTable("hudrefresh", 2, kTable)) {
        row("Scene frames", "%.1f /s", static_cast<double>(r.frames));
        row("HUD paints", "%.1f /s (%.0f%% of frames)", static_cast<double>(r.paints),
            static_cast<double>(share(r.paints, r.frames)));
        row("Cached HUD shown", "%.1f /s", static_cast<double>(r.reused));
        const float skipped = r.by_cause[static_cast<std::size_t>(HudRoutineCause::Skipped)];
        row("Routine refreshes", "%.1f /s, %.1f skipped (%.0f%%)", static_cast<double>(r.routine),
            static_cast<double>(skipped), static_cast<double>(share(skipped, r.routine)));
        for (std::size_t i = 1; i < r.by_cause.size(); ++i)
            if (r.by_cause[i] > 0.0f) {
                const std::string label = std::string("  painted for ") + kHudRoutineCauseNames[i];
                row(label.c_str(), "%.1f /s", static_cast<double>(r.by_cause[i]));
            }
        for (std::size_t i = 0; i < r.by_reason.size(); ++i)
            if (r.by_reason[i] > 0.0f && i != static_cast<std::size_t>(HudPaintReason::Deadline)) {
                const std::string label = std::string("Painted for ") + kHudPaintReasonNames[i];
                row(label.c_str(), "%.1f /s", static_cast<double>(r.by_reason[i]));
            }
        row("Lua windows per paint", "%.1f drawn, %.1f kept (%.0f%% kept)", static_cast<double>(r.lua_drawn),
            static_cast<double>(r.lua_kept), static_cast<double>(share(r.lua_kept, r.lua_drawn + r.lua_kept)));
        row("Other windows per paint", "%.1f drawn, %.1f kept", static_cast<double>(r.other_drawn),
            static_cast<double>(r.other_kept));
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Other windows: the client's own, plugins' (HSMono's scripts) and scripts' ImGui windows.");
    // The lists, worked out again with the sections' table (they read every window).
    if (in.lua_ui && refresh_due(hud_lists_at_, now, kSectionsRefresh)) {
        hud_lists_at_ = now;
        volatile_windows_ = in.lua_ui->volatile_windows();
        std::sort(volatile_windows_.begin(), volatile_windows_.end());
        other_windows_.clear();
        for (const auto& w : in.lua_ui->other_windows())
            if (const ImGuiWindow* window = ImGui::FindWindowByID(w.id))
                other_windows_.emplace_back(window_title(window->Name), w.kept);
        std::sort(other_windows_.begin(), other_windows_.end());
    }
    if (ImGui::TreeNode("lua_every", "Lua windows drawn every refresh (%zu)", volatile_windows_.size())) {
        ImGui::TextDisabled("Each window's first call that keeps it from being kept (docs/dev-ui.md \"Kept windows\").");
        if (ImGui::BeginTable("hudvolatile", 2, kTable)) {
            for (const auto& [window, call] : volatile_windows_) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(window.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(call.c_str());
            }
            ImGui::EndTable();
        }
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("hud_other", "Other windows on the last paint (%zu)", other_windows_.size())) {
        if (ImGui::BeginTable("hudother", 2, kTable)) {
            for (const auto& [window, kept] : other_windows_) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(window.c_str());
                ImGui::TableNextColumn();
                if (kept) ImGui::TextUnformatted("kept");
                else ImGui::TextDisabled("drawn");
            }
            ImGui::EndTable();
        }
        ImGui::TreePop();
    }
}

void PerfUi::begin_metal_sample(std::uint64_t first_frame, const MetalProfile& profile) {
    if (!open_ || paused_ || (metal_ == profile && first_gpu_frame_ <= first_frame)) return;
    reset_gpu_history();
    metal_ = profile;
    first_gpu_frame_ = first_frame;
}

void PerfUi::reset_gpu_history() {
    gpu_sections_.clear();
    gpu_peaks_ = {};
    gpu_read_at_ = 0;
    metal_.reset();
    first_gpu_frame_ = 0;
}

void PerfUi::record_gpu(std::span<const render::GpuSection> passes, float command_ms, const render::SceneSplits& splits) {
    if (!open_ || paused_ || passes.empty() || splits.frame < first_gpu_frame_) return;
    gpu_read_at_ = frames_;
    gpu_taken_.clear();
    for (const auto& s : passes) gpu_taken_.emplace_back(s.name, s.ms);
    gpu_no_bytes_.clear();
    gpu_peaks_.add(gpu_taken_);
    gpu_sections_.add_swap(gpu_taken_, gpu_no_bytes_, command_ms, splits);
}

void PerfUi::draw(const PerfInputs& in) {
    if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_P))
        toggle();
    if (!open_) return;

    // Between its updates the window keeps its drawing (keep_drawing), and asks the HUD to repaint for the next one.
    const auto opened_at = Clock::now();
    if (!update_every_refresh_ && keep_drawing(opened_at)) {
        ImGui::SetNextWindowRefreshPolicy(ImGuiWindowRefreshFlags_TryToAvoidRefresh);
        ImGui::Begin("Performance", &open_);
        ImGui::End();
        core::ui_revision::request_refresh_by(drawn_at_ + kSectionsRefresh);
        return;
    }
    drawn_at_ = opened_at;
    if (!update_every_refresh_) core::ui_revision::request_refresh_by(opened_at + kSectionsRefresh);
    ImGui::SetNextWindowSize(ImVec2(460, 640), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(480, 80), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Performance", &open_)) {
        ImGui::End();
        return;
    }

    // The history in time order, oldest first.
    std::vector<float> ms(count_);
    std::vector<render::FrameOutcome> outcomes(count_);
    for (std::size_t i = 0; i < count_; ++i) {
        ms[i] = frame_ms_[(head_ + kFrames - count_ + i) % kFrames];
        outcomes[i] = outcomes_[(head_ + kFrames - count_ + i) % kFrames];
    }
    const auto fg = in.gpu ? in.gpu->frame_gen_stats() : render::FrameGenStats{};
    const FrameRates rates = frame_rates(ms, outcomes);

    if (!ms.empty()) {
        float sum = std::accumulate(ms.begin(), ms.end(), 0.0f);
        float avg = sum / static_cast<float>(ms.size());
        auto [lo, hi] = std::minmax_element(ms.begin(), ms.end());
        std::vector<float> sorted = ms;
        std::sort(sorted.begin(), sorted.end());
        float p99 = sorted[std::min(sorted.size() - 1, sorted.size() * 99 / 100)];
        // 1% low: the frame rate of the slowest 1% of frames.
        std::size_t worst = std::max<std::size_t>(1, sorted.size() / 100);
        float worst_avg = std::accumulate(sorted.end() - static_cast<std::ptrdiff_t>(worst), sorted.end(), 0.0f) /
                          static_cast<float>(worst);
        float last = ms.back();

        if (fg.active || rates.displayed_fps != rates.rendered_fps)
            ImGui::Text("%.1f FPS rendered, %.1f displayed  (%.2f ms/update)", rates.rendered_fps,
                        rates.displayed_fps, avg);
        else
            ImGui::Text("%.1f FPS  (%.2f ms/update)", rates.rendered_fps, avg);
        if (rates.submitted != ms.size() || rates.real_fps != rates.rendered_fps)
            ImGui::TextDisabled("%.1f updates/s, %.1f real presents/s", avg > 0.0f ? 1000.0f / avg : 0.0f, rates.real_fps);
        ImGui::TextDisabled("last %zu updates: min %.2f, max %.2f, p99 %.2f ms; 1%% low %.1f Hz", ms.size(), *lo, *hi,
                            p99, worst_avg > 0.0f ? 1000.0f / worst_avg : 0.0f);

        float scale = std::max(33.4f, *hi * 1.1f);
        char overlay[48];
        std::snprintf(overlay, sizeof overlay, "%.2f ms", last);
        ImGui::PlotLines("##frametimes", ms.data(), static_cast<int>(ms.size()), 0, overlay, 0.0f, scale,
                         ImVec2(-1.0f, 90.0f));
        ImGui::TextDisabled("graph 0..%.0f ms; 16.7 ms = 60 Hz, 33.3 ms = 30 Hz", scale);
    } else {
        ImGui::TextUnformatted("collecting frames...");
    }
    ImGui::Checkbox("Pause", &paused_);
    ImGui::SameLine();
    ImGui::Checkbox("Log hitches", &log_hitches_);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Write each frame of %.1f ms or more (1.5 times the typical frame, 10 ms at least)\n"
                          "to the log with where its time went.",
                          static_cast<double>(std::max(kHitchFloorMs, baseline_.typical_ms * kHitchScale)));

    if ((fg.requested || fg.active) &&
        ImGui::CollapsingHeader("Frame generation", ImGuiTreeNodeFlags_DefaultOpen) &&
        ImGui::BeginTable("framegen", 2, kTable)) {
        if (!fg.active) {
            row("State", "%s", fg.no_motion ? "off: the upscaler running is FSR 1, which has no motion to follow\n(a new upscaler, Temporal or AMD FSR 3.1, takes effect at the next start)"
                                             : "asked for, not running (no 3D scene yet)");
        } else {
            row("State", "on");
            if (!ms.empty()) {
                row("Frame rate", "%.1f rendered -> %.1f displayed (%.2fx)", rates.rendered_fps, rates.displayed_fps,
                    rates.rendered_fps > 0.0f ? rates.displayed_fps / rates.rendered_fps : 0.0f);
                row("Shown every", "%.2f ms avg",
                    rates.displayed_fps > 0.0f ? 1000.0f / rates.displayed_fps : 0.0f);
                row("Generated", "%.1f%% of the last %zu submissions", rates.generated_share * 100.0f,
                    rates.submitted);
                row("Presented", "%.1f real, %.1f repeated per second", rates.real_fps, rates.repeated_fps);
            }
            row("  total", "%llu generated, %llu real frames", static_cast<unsigned long long>(fg.generated),
                static_cast<unsigned long long>(fg.real));
            row("  repeated", "%llu at cuts and camera snaps; %llu skipped, no free image",
                static_cast<unsigned long long>(fg.skipped_cut),
                static_cast<unsigned long long>(fg.skipped_no_image));
            row("Pacing", "%s, %u images (min %u), %s", fg.present_mode, fg.images, fg.min_images,
                fg.waits ? "paced" : "unpaced: too few images");
            row("  vsync wait", "%.2f ms last frame (in Present)", static_cast<double>(fg.pacing_wait_ms));
            if (fg.gpu_ms >= 0.0f)
                row("GPU", "%.3f ms (motion, in-between, 2 composites)",
                    static_cast<double>(fg.gpu_ms));
            else
                row("GPU", "not measured yet (or no timestamps)");
            if (fg.gpu_real_ms >= 0.0f)
                row("  real alone", "%.3f ms (its composite)", static_cast<double>(fg.gpu_real_ms));
        }
        ImGui::EndTable();
        if (fg.active)
            ImGui::TextDisabled("The graph and phases are updates; the vsync wait for the in-between frame's\n"
                                "image is in Present.");
    }

    if (ImGui::CollapsingHeader("Frame phases (avg of the last 60 updates, and the slowest)", ImGuiTreeNodeFlags_DefaultOpen) &&
        count_ > 0) {
        const std::size_t n = std::min<std::size_t>(count_, 60);
        PhaseTimes avg{};
        float total = 0.0f;
        for (std::size_t i = 0; i < n; ++i) {
            std::size_t slot = (head_ + kFrames - 1 - i) % kFrames;
            for (std::size_t p = 0; p < avg.size(); ++p) avg[p] += phase_ms_[slot][p] / static_cast<float>(n);
            total += frame_ms_[slot] / static_cast<float>(n);
        }
        float marked = std::accumulate(avg.begin(), avg.end(), 0.0f);
        // The slowest frame in the history: an average hides a hitch.
        std::size_t slowest = 0;
        for (std::size_t i = 1; i < count_; ++i)
            if (frame_ms_[i] > frame_ms_[slowest]) slowest = i;
        const PhaseTimes& worst = phase_ms_[slowest];
        float worst_marked = std::accumulate(worst.begin(), worst.end(), 0.0f);
        if (ImGui::BeginTable("phases", 4, kTable)) {
            ImGui::TableSetupColumn("Phase");
            ImGui::TableSetupColumn("avg ms", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableSetupColumn("slowest", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableSetupColumn("share");
            ImGui::TableHeadersRow();
            auto phase_row = [&](const char* name, float v, float w) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(name);
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.2f", static_cast<double>(v));
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.2f", static_cast<double>(w));
                ImGui::TableSetColumnIndex(3);
                ImGui::ProgressBar(total > 0.0f ? v / total : 0.0f, ImVec2(-1.0f, 0.0f), "");
            };
            for (std::size_t p = 0; p < avg.size(); ++p) phase_row(kPhaseNames[p], avg[p], worst[p]);
            phase_row("Events and other", std::max(0.0f, total - marked),
                      std::max(0.0f, frame_ms_[slowest] - worst_marked));
            ImGui::EndTable();
        }
        ImGui::PushTextWrapPos(0.0f);
        if (in.gpu && !in.gpu->portable()) {
            const auto scene = in.gpu->scene_extent();
            const auto output = in.gpu->swapchain_extent();
            ImGui::TextDisabled("Scene %ux%u, %ux MSAA. Output %ux%u, %s.", scene.width, scene.height,
                                in.gpu->scene_samples(), output.width, output.height, fg.present_mode);
            ImGui::TextDisabled("Begin frame includes setup. See Frame sections for time spent waiting for "
                                "earlier GPU work (Frame fence) and a display buffer (Acquire image).");
        } else if (in.gpu)
            ImGui::TextDisabled("Begin frame checks the window size and can wait for the display. Present includes drawing the recorded scene.");
        ImGui::PopTextWrapPos();
        ImGui::TextDisabled("slowest: the %.1f ms frame of the last %zu.", static_cast<double>(frame_ms_[slowest]),
                            count_);
    }

    // The named laps inside the phases (core/frame_sections.h): each Lua window, the Lua collector, draw_ui, ...
    if (ImGui::CollapsingHeader("Frame sections (avg of the last 60 frames, and the slowest)") &&
        sections_.frames() > 0) {
        static ImGuiTextFilter filter;
        // The rows of one kind (section_shown), the text filter on top.
        bool show_changed = false;
        static constexpr std::pair<const char*, SectionShow> kShows[] = {
            {"All", SectionShow::All},
            {"Plugins", SectionShow::Plugins},
            {"Scripts", SectionShow::Scripts},
            {"Lua windows", SectionShow::LuaWindows},
            {"Client", SectionShow::Client},
        };
        for (std::size_t i = 0; i < std::size(kShows); ++i) {
            if (i) ImGui::SameLine();
            if (ImGui::RadioButton(kShows[i].first, section_show_ == kShows[i].second)) {
                show_changed = section_show_ != kShows[i].second;
                section_show_ = kShows[i].second;
            }
        }
        ImGui::SetNextItemWidth(-1.0f);
        const bool filter_changed = filter.Draw("Filter##sections");
        // Worked out twice a second (kSectionsRefresh), and at once for a new filter, kind or sort.
        const auto now = Clock::now();
        bool refreshed = false;
        if (filter_changed || show_changed || refresh_due(sections_at_, now, kSectionsRefresh)) {
            section_rows_ = sections_.rows();
            std::erase_if(section_rows_, [this](const SectionAverages::Row& r) {
                return !section_shown(section_show_, r.name) || !filter.PassFilter(r.name);
            });
            section_total_ms_ = section_total_ms(section_show_, section_rows_);
            sections_at_ = now;
            refreshed = true;
        }
        constexpr ImGuiTableFlags kScroll = kTable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable;
        if (ImGui::BeginTable("sections", 6, kScroll, ImVec2(0.0f, 260.0f))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            constexpr ImGuiTableColumnFlags kNumber =
                ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending;
            ImGui::TableSetupColumn("Section");
            ImGui::TableSetupColumn("avg ms", kNumber | ImGuiTableColumnFlags_DefaultSort, 60.0f);
            ImGui::TableSetupColumn("per run", kNumber, 60.0f);
            ImGui::TableSetupColumn("slowest", kNumber, 60.0f);
            ImGui::TableSetupColumn("ran", kNumber, 45.0f);
            ImGui::TableSetupColumn("KB/frame", kNumber, 70.0f);
            ImGui::TableHeadersRow();
            if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs && specs->SpecsDirty) {
                if (specs->SpecsCount > 0) {
                    section_sort_column_ = specs->Specs[0].ColumnIndex;
                    section_sort_ascending_ = specs->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
                }
                specs->SpecsDirty = false;
                refreshed = true;
            }
            if (refreshed) sort_section_rows(section_rows_, section_sort_column_, section_sort_ascending_);
            // Only the rows scrolled into view are drawn.
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(section_rows_.size()));
            while (clipper.Step()) {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                    const auto& r = section_rows_[static_cast<std::size_t>(i)];
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(r.name);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%.3f", static_cast<double>(r.avg_ms));
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%.3f", static_cast<double>(r.run_ms));
                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%.3f", static_cast<double>(r.max_ms));
                    ImGui::TableSetColumnIndex(4);
                    ImGui::Text("%zu", r.frames);
                    ImGui::TableSetColumnIndex(5);
                    if (r.has_bytes) ImGui::Text("%.1f", static_cast<double>(r.avg_bytes) / 1024.0);
                }
            }
            ImGui::EndTable();
        }
        if (section_total_ms_)
            ImGui::Text("Together: %.3f ms a frame in %zu rows", static_cast<double>(*section_total_ms_),
                        section_rows_.size());
        ImGui::TextDisabled("Updated twice a second. Click a column's header to sort by it.");
        ImGui::TextDisabled("per run: the average in the frames it ran; ran: in how many of the %zu.", sections_.frames());
        ImGui::TextDisabled("\"Plugin <name>/<part>\" rows (a plugin's scripts) are inside the plugin's own rows.");
        ImGui::TextDisabled("Sections nest: \"Lua UI frame\" holds every \"Lua window\" row and the Lua collector.");
        ImGui::TextDisabled("\"automation\" holds the Plugin and Script pulse rows, and \"plugins and scripts imgui\"");
        ImGui::TextDisabled("their imgui rows.");
        ImGui::TextDisabled("KB/frame: what the Lua state allocated in it, most of it garbage for the collector.");
    }

    hud_section(in);

    // The GPU's time in each pass (VkContext::gpu_mark), a frame or two behind.
    if (ImGui::CollapsingHeader("GPU passes (avg of the last 60 frames, and the slowest)")) {
        const float command_ms = gpu_sections_.command_mean_ms();
        const auto pass_rows = gpu_sections_.rows();
        const bool elapsed_row = has_elapsed_row(pass_rows);
        if (command_ms > 0.0f) {
            ImGui::Text("Metal command buffer %.3f ms (%zu samples)", static_cast<double>(command_ms),
                        gpu_sections_.frames());
            const auto times = in.gpu ? in.gpu->frame_waits().presentation : render::PresentationTimes{};
            if (times.interval_ms > 0.0)
                ImGui::Text("Display %.1f FPS, %llu dropped", 1000.0 / times.interval_ms,
                            static_cast<unsigned long long>(times.dropped));
        }
        if (gpu_sections_.frames() == 0) {
            ImGui::TextDisabled(in.gpu && !in.gpu->portable() ? "No GPU timings received yet."
                                                              : "GPU timings are unavailable on this renderer.");
        } else if (ImGui::BeginTable("gpu passes", 3, kTable)) {
            ImGui::TableSetupColumn("Pass");
            ImGui::TableSetupColumn("avg ms", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableSetupColumn("slowest", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableHeadersRow();
            float total = 0.0f;
            for (const auto& r : pass_rows) {
                total += r.avg_ms;
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(r.name);
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.3f", static_cast<double>(r.avg_ms));
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.3f", static_cast<double>(r.max_ms));
            }
            if (!elapsed_row) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextDisabled("total");
                ImGui::TableSetColumnIndex(1);
                ImGui::TextDisabled("%.3f", static_cast<double>(total));
            }
            ImGui::EndTable();
        }
        ImGui::PushTextWrapPos(0.0f);
        if (elapsed_row && pass_rows.size() > 1)
            ImGui::TextDisabled("Some samples have only command buffer time. Stage totals are unavailable.");
        else if (elapsed_row)
            ImGui::TextDisabled("Metal measures elapsed GPU time for the frame command buffer. "
                                "Waiting for a drawable and presenting it happen separately.");
        else if (command_ms > 0.0f)
            ImGui::TextDisabled("Metal counts overlapping stages once. Unattributed time may include MetalFX "
                                "and scheduling. The command buffer is timed separately.");
        else if (gpu_sections_.frames())
            ImGui::TextDisabled("Each pass measures GPU time since the previous timestamp. "
                                "The first includes the frame's uploads.");
        ImGui::PopTextWrapPos();
    }

    if (ImGui::CollapsingHeader("Rendering", ImGuiTreeNodeFlags_DefaultOpen) && ImGui::BeginTable("render", 2, kTable)) {
        row("Display", "%.0f x %.0f", in.display.x, in.display.y);
        if (in.zone)
            row("Zone", "%zu triangles, %zu draws, %zu textures (%zu missing)", in.zone->triangles, in.zone->draws,
                in.zone->textures, in.zone->missing_textures);
        if (in.objects)
            row("Objects", "%zu prepared, %zu over limit (%zu in view)", in.objects->prepared, in.objects->dropped,
                in.objects->dropped_visible);
        if (in.grass) {
            // Counted while this window is open; drawn and hidden come back from the GPU a few frames late.
            const auto grass = [&](const char* name, const render::FloraStats::Row& r) {
                row(name, "%.2f M triangles, %.1f K squares", static_cast<double>(r.triangles) / 1e6,
                    static_cast<double>(r.squares) / 1e3);
            };
            const auto& g = *in.grass;
            grass("Grass drawn", g.drawn);
            if (g.tested) grass("  skipped, hidden", g.hidden);
            else row("  skipped, hidden", "not tested");
            grass("  skipped, off screen", g.off_screen);
        }
        if (in.actors) {
            row("Actors", "%zu instances (%zu not posed, %zu hidden), %zu draws, %.2f ms CPU", in.actors->instances,
                in.actors->unposed, in.actors->hidden, in.actors->draws, in.actors->cpu_ms);
            row("  models", "%zu uploaded, %zu textures (%zu missing)", in.actors->models, in.actors->textures,
                in.actors->missing_textures);
            const auto& lookups = in.actors->model_lookups;
            row("  race models", "%zu queued, %zu worker (%.2f ms), %zu direct (%.2f ms) this zone",
                lookups.pending, lookups.resolved, lookups.worker_ms, lookups.synchronous, lookups.synchronous_ms);
            row("  dressed", "%zu this frame (%.2f ms, upload %.2f ms), %zu waiting", in.actors->dressed,
                in.actors->dress_ms, in.actors->upload_ms, in.actors->undressed);
        }
        row("Spawns", "%zu", in.spawns);
        ImGui::EndTable();
    }

    if (ImGui::CollapsingHeader("Memory", ImGuiTreeNodeFlags_DefaultOpen) && ImGui::BeginTable("memory", 2, kTable)) {
        if (auto rss = platform::resident_memory())
            row("Process (resident)", "%s", bytes_text(static_cast<double>(*rss)).c_str());
        if (auto commit = platform::private_commit_memory())
            row("Process (private commit)", "%s", bytes_text(static_cast<double>(*commit)).c_str());
        if (in.shared_files) {
            const auto cache = in.shared_files->stats();
            row("Shared asset backing", "%s", bytes_text(static_cast<double>(cache.mapped_bytes)).c_str());
            row("Shared asset loads", "%llu hits, %llu built, %llu private fallbacks, %llu evicted, %llu hashed",
                static_cast<unsigned long long>(cache.hits), static_cast<unsigned long long>(cache.builds),
                static_cast<unsigned long long>(cache.fallbacks), static_cast<unsigned long long>(cache.evictions),
                static_cast<unsigned long long>(cache.hashes));
        }
        if (in.gpu) {
            row("GPU", "%s", in.gpu->gpu_name().c_str());
            const auto memory = in.gpu->memory_report();
            for (std::size_t h = 0; h < memory.heaps.size(); ++h) {
                const render::HeapUse& b = memory.heaps[h];
                if (b.usage == 0 && b.allocated == 0) continue;
                char label[48];
                std::snprintf(label, sizeof label, "Heap %zu (%s%s)", h, b.device_local ? "VRAM" : "system",
                              memory.budget_known ? "" : ", estimated");
                // A renderer module's heaps are the driver's figures alone: it counts no allocations in them.
                if (b.allocations)
                    row(label, "%s of %s budget; %s in %u allocations", bytes_text(static_cast<double>(b.usage)).c_str(),
                        bytes_text(static_cast<double>(b.budget)).c_str(),
                        bytes_text(static_cast<double>(b.allocated)).c_str(), b.allocations);
                else
                    row(label, "%s of %s budget", bytes_text(static_cast<double>(b.usage)).c_str(),
                        bytes_text(static_cast<double>(b.budget)).c_str());
            }
            // The renderer's named parts (the shadow maps, the scene's copies, what its heaps keep unused).
            for (const auto& item : memory.items)
                row(item.name.c_str(), "%s", bytes_text(static_cast<double>(item.bytes)).c_str());
        }
        ImGui::EndTable();
    }

    if (ImGui::CollapsingHeader("Network", ImGuiTreeNodeFlags_DefaultOpen) && ImGui::BeginTable("net", 2, kTable)) {
        if (in.conn) {
            session_section("World", in.conn->world_session_stats(), world_rate_);
            session_section("Zone", in.conn->zone_session_stats(), zone_rate_);
        } else {
            row("Sessions", "not connected");
        }
        ImGui::EndTable();
    }

    if (ImGui::CollapsingHeader("Session") && ImGui::BeginTable("session", 2, kTable)) {
        if (!in.zone_name.empty()) row("Zone", "%s", in.zone_name.c_str());
        row("Camera", "%.1f, %.1f, %.1f", in.camera.x, in.camera.y, in.camera.z);
        row("Frames", "%llu", static_cast<unsigned long long>(frames_));
        row("Uptime", "%.0f s", std::chrono::duration<float>(Clock::now() - started_).count());
        ImGui::EndTable();
    }
    ImGui::End();
}

} // namespace hailstone::app
