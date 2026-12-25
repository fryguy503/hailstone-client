#pragma once

// The graphics card's power, clock and load while the client runs, for /debug_perf_gather (app/perf_gather.h): on
// Windows from AMD's ADLX (amdadlx64.dll, the driver's own, loaded at run time; third_party/adlx), on Linux from
// amdgpu's hwmon files. Other cards and systems read nothing. A thread of its own reads about ten times a second, so
// the frame never waits for the driver; the reader is made only while something asks for it.

#include <memory>
#include <mutex>
#include <string>

namespace hailstone::platform {

// One reading; a negative value: not read.
struct GpuPowerSample {
    double board_watts = -1.0; // the whole card's (ADLX's total board power; hwmon's power1_average or _input)
    double chip_watts = -1.0;  // the graphics chip's alone (ADLX's GPU power), where told apart
    double clock_mhz = -1.0;   // the graphics clock
    double load_percent = -1.0;
};

// The readings since the last take: each value's mean over the readings that had it (negative: none had it), and the
// board power's lowest and highest.
struct GpuPowerAverage {
    int samples = 0;
    GpuPowerSample mean;
    double board_min = -1.0, board_max = -1.0;
};

// Adds readings up and hands back their averages, thread-safe (the reader's thread adds, the frame takes).
class GpuPowerAccumulator {
public:
    void add(const GpuPowerSample& sample);
    GpuPowerAverage take(); // and starts again

private:
    struct Sum {
        double total = 0.0;
        int count = 0;
        void add(double v) {
            if (v < 0.0) return;
            total += v;
            ++count;
        }
        double mean() const { return count ? total / count : -1.0; }
    };
    std::mutex mutex_;
    int samples_ = 0;
    Sum board_, chip_, clock_, load_;
    double board_min_ = -1.0, board_max_ = -1.0;
};

class GpuPowerMonitor {
public:
    GpuPowerMonitor(); // starts its thread, which opens the source and reads where it can; nothing waits for it
    ~GpuPowerMonitor();
    GpuPowerMonitor(const GpuPowerMonitor&) = delete;
    GpuPowerMonitor& operator=(const GpuPowerMonitor&) = delete;
    // Whether readings come; source(): what they come from, or why none do ("starting" until the thread knows).
    bool available() const;
    std::string source() const;
    GpuPowerAverage take() { return accumulator_.take(); }

private:
    struct Impl;
    GpuPowerAccumulator accumulator_;
    std::unique_ptr<Impl> impl_;
};

} // namespace hailstone::platform
