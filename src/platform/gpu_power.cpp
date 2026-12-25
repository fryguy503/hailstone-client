#include "platform/gpu_power.h"

#include "core/path_utf8.h"
#include "platform/thread_name.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// AMD's ADLX (third_party/adlx, MIT): the interfaces only; the library is the driver's, loaded below. Its headers'
// own warnings are not the client's.
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include "ADLX.h"
#include "IPerformanceMonitoring.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include "platform/shared_library.h"
#endif

namespace hailstone::platform {

void GpuPowerAccumulator::add(const GpuPowerSample& s) {
    const std::lock_guard lock(mutex_);
    ++samples_;
    board_.add(s.board_watts);
    chip_.add(s.chip_watts);
    clock_.add(s.clock_mhz);
    load_.add(s.load_percent);
    if (s.board_watts >= 0.0) {
        board_min_ = board_min_ < 0.0 ? s.board_watts : std::min(board_min_, s.board_watts);
        board_max_ = std::max(board_max_, s.board_watts);
    }
}

GpuPowerAverage GpuPowerAccumulator::take() {
    const std::lock_guard lock(mutex_);
    GpuPowerAverage out;
    out.samples = samples_;
    out.mean = {board_.mean(), chip_.mean(), clock_.mean(), load_.mean()};
    out.board_min = board_min_;
    out.board_max = board_max_;
    samples_ = 0;
    board_ = chip_ = clock_ = load_ = {};
    board_min_ = board_max_ = -1.0;
    return out;
}

namespace {

// A source of readings, made, read and closed on the reader's thread (ADLX's calls stay on the thread that
// initialised it).
class Reader {
public:
    virtual ~Reader() = default;
    virtual bool read(GpuPowerSample& out) = 0;
};

#ifdef _WIN32
// ADLX: the first discrete Radeon (else the first GPU), its current metrics each read.
class AdlxReader final : public Reader {
public:
    static std::unique_ptr<Reader> open(std::string& source) {
        auto r = std::make_unique<AdlxReader>();
        std::string error;
        // The driver puts it in System32. load_library's search wants a full path, so it is given that folder's.
        wchar_t system[MAX_PATH];
        const UINT length = GetSystemDirectoryW(system, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) {
            source = "no AMD ADLX (no system folder)";
            return nullptr;
        }
        r->library_ = load_library(std::filesystem::path(std::wstring(system, length)) / ADLX_DLL_NAMEW, &error);
        if (!r->library_) {
            source = "no AMD ADLX (" ADLX_DLL_NAMEA " not loaded: " + error + ")";
            return nullptr;
        }
        const auto init = reinterpret_cast<ADLXInitialize_Fn>(library_symbol(r->library_, ADLX_INIT_FUNCTION_NAME));
        r->terminate_ = reinterpret_cast<ADLXTerminate_Fn>(library_symbol(r->library_, ADLX_TERMINATE_FUNCTION_NAME));
        if (!init || !r->terminate_ || init(ADLX_FULL_VERSION, &r->system_) != ADLX_OK || !r->system_) {
            source = "AMD ADLX did not start";
            return nullptr;
        }
        r->started_ = true;
        if (r->system_->GetPerformanceMonitoringServices(&r->perf_) != ADLX_OK || !r->perf_) {
            source = "AMD ADLX has no performance monitoring";
            return nullptr;
        }
        adlx::IADLXGPUList* list = nullptr;
        if (r->system_->GetGPUs(&list) != ADLX_OK || !list) {
            source = "AMD ADLX lists no GPU";
            return nullptr;
        }
        for (adlx_uint i = list->Begin(); i != list->End(); ++i) {
            adlx::IADLXGPU* gpu = nullptr;
            if (list->At(i, &gpu) != ADLX_OK || !gpu) continue;
            ADLX_GPU_TYPE type = GPUTYPE_UNDEFINED;
            const bool discrete = gpu->Type(&type) == ADLX_OK && type == GPUTYPE_DISCRETE;
            if (!r->gpu_ || (discrete && !r->discrete_)) {
                if (r->gpu_) r->gpu_->Release();
                r->gpu_ = gpu;
                r->discrete_ = discrete;
            } else {
                gpu->Release();
            }
        }
        list->Release();
        if (!r->gpu_) {
            source = "AMD ADLX lists no GPU";
            return nullptr;
        }
        source = r->discrete_ ? "AMD ADLX (the discrete Radeon)" : "AMD ADLX (the first Radeon)";
        return r;
    }

    ~AdlxReader() override {
        if (gpu_) gpu_->Release();
        if (perf_) perf_->Release();
        // The system interface is ADLX's own; terminating releases it.
        if (started_ && terminate_) terminate_();
        unload_library(library_);
    }

    bool read(GpuPowerSample& out) override {
        adlx::IADLXGPUMetrics* metrics = nullptr;
        if (perf_->GetCurrentGPUMetrics(gpu_, &metrics) != ADLX_OK || !metrics) return false;
        adlx_double value = 0.0;
        adlx_int clock = 0;
        if (metrics->GPUTotalBoardPower(&value) == ADLX_OK) out.board_watts = value;
        if (metrics->GPUPower(&value) == ADLX_OK) out.chip_watts = value;
        if (metrics->GPUClockSpeed(&clock) == ADLX_OK) out.clock_mhz = clock;
        if (metrics->GPUUsage(&value) == ADLX_OK) out.load_percent = value;
        metrics->Release();
        // A card without total board power: its chip's power stands in, as the overlays show it.
        if (out.board_watts < 0.0) out.board_watts = out.chip_watts;
        return true;
    }

private:
    void* library_ = nullptr;
    ADLXTerminate_Fn terminate_ = nullptr;
    bool started_ = false, discrete_ = false;
    adlx::IADLXSystem* system_ = nullptr;
    adlx::IADLXPerformanceMonitoringServices* perf_ = nullptr;
    adlx::IADLXGPU* gpu_ = nullptr;
};
#endif

#if defined(__linux__)
// amdgpu's hwmon files: the card with a power reading that reads the most (the discrete one beside an integrated).
class HwmonReader final : public Reader {
public:
    static std::unique_ptr<Reader> open(std::string& source) {
        namespace fs = std::filesystem;
        std::error_code ec;
        std::unique_ptr<HwmonReader> best;
        double best_watts = -1.0;
        for (const auto& card : fs::directory_iterator("/sys/class/drm", ec)) {
            const auto name = path_utf8(card.path().filename());
            if (name.rfind("card", 0) != 0 || name.find('-') != std::string::npos) continue;
            const fs::path device = card.path() / "device";
            std::error_code inner;
            for (const auto& hw : fs::directory_iterator(device / "hwmon", inner)) {
                if (read_text(hw.path() / "name") != "amdgpu") continue;
                auto r = std::make_unique<HwmonReader>();
                r->power_ = fs::exists(hw.path() / "power1_average", inner) ? hw.path() / "power1_average"
                                                                             : hw.path() / "power1_input";
                r->clock_ = hw.path() / "freq1_input";
                r->load_ = device / "gpu_busy_percent";
                GpuPowerSample s;
                if (!r->read(s) || s.board_watts <= best_watts) continue;
                best_watts = s.board_watts;
                best = std::move(r);
            }
        }
        if (best_watts < 0.0) {
            source = "no amdgpu card with a power reading";
            return nullptr;
        }
        source = "amdgpu hwmon (" + path_utf8(best->power_.filename()) + ")";
        return best;
    }

    bool read(GpuPowerSample& out) override {
        const double microwatts = number(power_);
        if (microwatts < 0.0) return false;
        out.board_watts = microwatts / 1e6;
        if (const double hz = number(clock_); hz >= 0.0) out.clock_mhz = hz / 1e6;
        out.load_percent = number(load_);
        return true;
    }

private:
    static std::string read_text(const std::filesystem::path& path) {
        std::ifstream in(path);
        std::string text;
        std::getline(in, text);
        return text;
    }
    static double number(const std::filesystem::path& path) {
        const std::string text = read_text(path);
        if (text.empty()) return -1.0;
        try {
            return std::stod(text);
        } catch (...) {
            return -1.0;
        }
    }
    std::filesystem::path power_, clock_, load_;
};
#endif

std::unique_ptr<Reader> open_reader(std::string& source) {
#ifdef _WIN32
    return AdlxReader::open(source);
#elif defined(__linux__)
    return HwmonReader::open(source);
#else
    source = "no power reading on this system";
    return nullptr;
#endif
}

} // namespace

struct GpuPowerMonitor::Impl {
    std::thread thread;
    std::mutex mutex;
    std::condition_variable wake;
    bool stop = false, available = false;
    std::string source = "starting";
};

GpuPowerMonitor::GpuPowerMonitor() : impl_(std::make_unique<Impl>()) {
    auto& i = *impl_;
    i.thread = std::thread([this, &i] {
        name_thread("gpu power");
        std::string source;
        auto reader = open_reader(source);
        std::unique_lock lock(i.mutex);
        i.source = source;
        i.available = reader != nullptr;
        while (!i.stop && reader) {
            lock.unlock();
            GpuPowerSample sample;
            if (reader->read(sample)) accumulator_.add(sample);
            lock.lock();
            i.wake.wait_for(lock, std::chrono::milliseconds(100), [&] { return i.stop; });
        }
        lock.unlock();
        reader.reset(); // closed on the thread that opened it
    });
}

GpuPowerMonitor::~GpuPowerMonitor() {
    {
        const std::lock_guard lock(impl_->mutex);
        impl_->stop = true;
    }
    impl_->wake.notify_all();
    if (impl_->thread.joinable()) impl_->thread.join();
}

bool GpuPowerMonitor::available() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->available;
}

std::string GpuPowerMonitor::source() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->source;
}

} // namespace hailstone::platform
