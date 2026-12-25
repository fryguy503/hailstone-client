#include "app/frame_bench.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "app/perf_ui.h"
#include "platform/process.h"

namespace hailstone::app {

std::string BenchCrowd::line(std::size_t frames) const {
    const double count = static_cast<double>(std::max<std::size_t>(frames, 1));
    return std::format("bench-crowd: mean_spawns={:.1f} mean_instances={:.1f} mean_actor_draws={:.1f} "
                       "mean_hidden={:.1f} mean_hidden_draws={:.1f} hidden_tested_pct={:.1f}",
                       static_cast<double>(spawns) / count, static_cast<double>(instances) / count,
                       static_cast<double>(draws) / count, static_cast<double>(hidden) / count,
                       static_cast<double>(hidden_draws) / count,
                       100.0 * static_cast<double>(hidden_tested) / count);
}

BenchStats bench_stats(const std::vector<float>& frame_ms) {
    BenchStats s;
    if (frame_ms.empty()) return s;
    s.frames = static_cast<int>(frame_ms.size());
    std::vector<float> sorted = frame_ms;
    std::sort(sorted.begin(), sorted.end());
    auto rank = [&](double p) {
        auto k = static_cast<std::size_t>(std::ceil(p * static_cast<double>(sorted.size())));
        return static_cast<double>(sorted[std::clamp<std::size_t>(k, 1, sorted.size()) - 1]);
    };
    double sum = 0.0;
    for (float ms : sorted) sum += ms;
    s.mean_ms = sum / static_cast<double>(sorted.size());
    s.p50_ms = rank(0.50);
    s.p95_ms = rank(0.95);
    s.p99_ms = rank(0.99);
    s.max_ms = sorted.back();
    HitchBaseline baseline;
    for (float ms : frame_ms)
        if (baseline.add(ms)) ++s.hitches;
    return s;
}

BenchMemory bench_memory(std::span<const render::HeapUse> heaps) {
    BenchMemory m;
    m.resident = platform::resident_memory();
    m.commit = platform::private_commit_memory();
    std::uint64_t gpu = 0;
    bool any = false;
    for (const auto& heap : heaps)
        if (heap.device_local) {
            gpu += heap.allocated;
            any = true;
        }
    if (any) m.gpu = gpu;
    return m;
}

std::string bench_line(std::string_view label, const BenchStats& stats, const BenchMemory& memory) {
    std::string name(label.empty() ? std::string_view("unnamed") : label);
    for (char& c : name)
        if (c == ' ' || c == '=' || c == '\t') c = '_';
    std::string line = std::format("bench: label={} frames={} mean_ms={:.3f} p50_ms={:.3f} p95_ms={:.3f} "
                                   "p99_ms={:.3f} max_ms={:.3f} hitches={}",
                                   name, stats.frames, stats.mean_ms, stats.p50_ms, stats.p95_ms, stats.p99_ms,
                                   stats.max_ms, stats.hitches);
    constexpr double mib = 1024.0 * 1024.0;
    if (memory.resident) line += std::format(" resident_mib={:.1f}", static_cast<double>(*memory.resident) / mib);
    if (memory.commit) line += std::format(" commit_mib={:.1f}", static_cast<double>(*memory.commit) / mib);
    if (memory.gpu) line += std::format(" gpu_mib={:.1f}", static_cast<double>(*memory.gpu) / mib);
    return line;
}

std::optional<SoakMinute> SoakMeter::add(bool ready, double now, float ms, bool background, bool cursor) {
    if (!ready) {
        playing_ = false;
        return std::nullopt;
    }
    if (!playing_) {
        if (!started_) started_ = interval_ = now;
        playing_ = true;
        ++visits_;
        return std::nullopt;
    }
    times_.push_back(ms);
    if (background) ++background_;
    if (cursor) ++cursor_;
    if (now - *interval_ < 60.0) return std::nullopt;
    SoakMinute sample{bench_stats(times_), background_, cursor_, visits_, now - *started_};
    interval_ = now;
    times_.clear();
    background_ = cursor_ = 0;
    return sample;
}

std::optional<float> PresentInterval::update(std::uint64_t count, std::chrono::steady_clock::time_point at) {
    if (count_ && count == *count_) return std::nullopt;
    // Count 0 is "nothing presented yet": the first present has no present before it.
    const bool next = count_ && *count_ > 0 && count == *count_ + 1;
    const auto since = at - at_;
    count_ = count;
    at_ = at;
    if (!next) return std::nullopt;
    return std::chrono::duration<float, std::milli>(since).count();
}

void BenchSections::add(std::span<const core::frame_sections::Entry> sections) {
    ++frames_;
    for (const auto& [name, ms] : sections) {
        auto it = std::find_if(totals_.begin(), totals_.end(), [&](const Total& t) { return t.name == name; });
        if (it == totals_.end()) totals_.push_back({name, ms});
        else it->ms += ms;
    }
}

std::vector<std::string> BenchSections::lines() const {
    std::vector<const Total*> order;
    order.reserve(totals_.size());
    for (const auto& total : totals_) order.push_back(&total);
    std::stable_sort(order.begin(), order.end(), [](const Total* a, const Total* b) { return a->ms > b->ms; });
    const double count = static_cast<double>(std::max(frames_, 1));
    std::vector<std::string> out;
    out.reserve(order.size());
    for (const Total* total : order)
        out.push_back(std::format("bench-section: mean_ms={:.4f} name={}", total->ms / count, total->name));
    return out;
}

bool FrameBench::add(bool ready, double now_seconds, std::optional<float> frame_ms) {
    if (wanted_ <= 0) return false;
    if (done()) return true;
    if (!ready) {
        ready_since_.reset();
        times_.clear();
        return false;
    }
    if (!ready_since_) {
        ready_since_ = now_seconds;
        return false;
    }
    if (now_seconds - *ready_since_ < settle_) return false;
    if (frame_ms) times_.push_back(*frame_ms);
    return done();
}

} // namespace hailstone::app
