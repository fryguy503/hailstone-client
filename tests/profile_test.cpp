#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include "app/play_stage.h"
#include "core/frame_sections.h"
#include "core/profile.h"
#include "core/worker_pool.h"
#include "net/game_connection.h"
#include "net/opcodes.h"
#include "render/gpu_timer.h"

using namespace hailstone;

namespace {

bool file_holds(const std::filesystem::path& path, std::string_view text) {
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in);
    const std::string bytes{std::istreambuf_iterator<char>(in), {}};
    REQUIRE(bytes.size() > 100'000);
    return std::search(bytes.begin(), bytes.end(), std::boyer_moore_horspool_searcher(text.begin(), text.end())) !=
           bytes.end();
}

} // namespace

TEST_CASE("Profiler: a build without it holds nothing of it") {
    constexpr std::string_view kSymbol = "___tracy_"; // every function of its C API
    const std::filesystem::path runtime = HAILSTONE_RUNTIME_FILE, vulkan = HAILSTONE_VULKAN_FILE;
    CHECK_FALSE(file_holds(vulkan, kSymbol)); // only the runtime has it, in any build
#ifdef HAILSTONE_TRACY
    CHECK(core::profile::kEnabled);
    CHECK(file_holds(runtime, kSymbol)); // the search does find it where it is
#else
    CHECK_FALSE(core::profile::kEnabled);
    CHECK_FALSE(core::profile::connected());
    static_assert(std::is_empty_v<core::profile::Zone>);
    static_assert(std::is_empty_v<core::profile::Steps>);
    static_assert(std::is_empty_v<core::profile::Section>);
    CHECK_FALSE(file_holds(runtime, kSymbol));
#endif
}

TEST_CASE("Profiler: the marks change nothing of what they time") {
    namespace fs = core::frame_sections;
    constexpr const char* kName = "profile test"; // sections match by address
    (void)fs::take();
    core::profile::frame_mark();
    {
        const core::profile::Zone none(nullptr);
        core::profile::Steps steps;
        steps.next("first");
        steps.next("second");
        steps.end();
        const fs::Timed timed(kName);
        const fs::Timed nothing(nullptr);
        fs::add(kName, 2.0f);
        core::profile::message(core::profile::Severity::Info, "profile test");
        core::profile::plot_memory("profile test memory", 1024);
        CHECK_FALSE(core::profile::sampling()); // no viewer is connected
    }
    const auto sections = fs::take();
    REQUIRE(sections.size() == 1);
    CHECK(sections[0].second >= 2.0f);

    core::WorkerPool pool(2);
    std::atomic<int> sum{0};
    pool.parallel_for(100, 1, [&](std::size_t b, std::size_t e) {
        for (; b < e; ++b) {
            const core::profile::Zone zone("test loop");
            sum += static_cast<int>(b);
        }
    });
    CHECK(sum == 4950);
}

TEST_CASE("Profiler: a lap's block changes no section") {
    namespace fs = core::frame_sections;
    constexpr const char* kFirst = "profile lap one"; // sections match by address
    constexpr const char* kSecond = "profile lap two";
    (void)fs::take();
    fs::Lap lap(kFirst);
    lap.mark(kFirst, kSecond);
    lap.begin("announced, never marked");
    lap.begin(nullptr);
    lap.mark(kSecond);
    lap.restart();
    lap.begin(kFirst);
    lap.mark(kFirst);
    const auto sections = fs::take();
    REQUIRE(sections.size() == 2);
    CHECK(sections[0].first == kFirst);
    CHECK(sections[1].first == kSecond);
}

TEST_CASE("Profiler: a lock with a mark locks as the standard's") {
    std::mutex mutex;
    int count = 0;
    constexpr int kRounds = 20'000;
    const auto add = [&] {
        for (int i = 0; i < kRounds; ++i) {
            if (i % 2) {
                const core::profile::LockGuard lock(mutex, "wait for the test");
                ++count;
            } else {
                auto lock = core::profile::unique_lock(mutex, "wait for the test");
                if (lock.owns_lock()) ++count;
            }
        }
    };
    std::thread other(add);
    add();
    other.join();
    CHECK(count == 2 * kRounds);
    CHECK(mutex.try_lock()); // let go
    mutex.unlock();

    std::recursive_mutex again;
    const core::profile::LockGuard outer(again, "wait for the test");
    const core::profile::LockGuard inner(again, "wait for the test"); // its own thread never waits
#ifndef HAILSTONE_TRACY
    static_assert(sizeof(core::profile::LockGuard<std::mutex>) == sizeof(std::lock_guard<std::mutex>));
#endif
}

TEST_CASE("Profiler: a packet's name has its kind and nothing else") {
    using net::Op;
    CHECK(std::string_view(net::packet_mark(net::to_wire(Op::ClientUpdate))) == "packet ClientUpdate");
    CHECK(net::packet_mark(net::to_wire(Op::ClientUpdate)) == net::packet_mark(net::to_wire(Op::ClientUpdate)));
    constexpr std::string_view kOther = "packet of another kind";
    CHECK(net::packet_mark(0) == kOther);
    CHECK(net::packet_mark(0xffff) == kOther);
}

TEST_CASE("Profiler: what the client waits for from the server") {
    using net::ConnectionState;
    for (const auto state : {ConnectionState::Idle, ConnectionState::CharacterSelect, ConnectionState::Creating,
                             ConnectionState::InZone, ConnectionState::Camping, ConnectionState::Disconnected})
        CHECK(net::server_wait(state) == nullptr);
    CHECK(net::server_wait(ConnectionState::ZoneConnecting) == std::string_view("wait: zone server"));
    // With no viewer connected none of this does anything.
    core::profile::Section wait(core::profile::SectionKind::ServerWait);
    wait.set(net::server_wait(ConnectionState::ZoneConnecting));
    wait.set(net::server_wait(ConnectionState::ZoneConnecting));
    wait.set(net::server_wait(ConnectionState::ZoneEntering));
    wait.set(nullptr);
    wait.set(nullptr);
}

TEST_CASE("Profiler: where the player is") {
    using app::PlayStage;
    // zone shown, login screen, character screen, a character on its way in
    CHECK(app::play_stage(false, true, false, false) == PlayStage::Login);
    CHECK(app::play_stage(false, true, false, true) == PlayStage::Login); // back from a zone
    CHECK(app::play_stage(false, false, false, false) == PlayStage::Login); // "Logging in to ..."
    CHECK(app::play_stage(false, false, true, false) == PlayStage::CharacterSelect);
    CHECK(app::play_stage(false, false, true, true) == PlayStage::CharacterSelect); // the server let nobody in
    CHECK(app::play_stage(false, false, false, true) == PlayStage::Loading);
    CHECK(app::play_stage(true, false, false, true) == PlayStage::Zone);

    CHECK(app::stage_name(PlayStage::Login, "bazaar") == "login");
    CHECK(app::stage_name(PlayStage::CharacterSelect, "bazaar") == "character select");
    CHECK(app::stage_name(PlayStage::Loading, "bazaar") == "loading");
    CHECK(app::stage_name(PlayStage::Zone, "Bazaar") == "zone bazaar");
    CHECK(app::stage_name(PlayStage::Zone, "") == "no zone");
    CHECK(app::stage_name(PlayStage::Zone, "loading") == "zone loading"); // a zone of that name is not the load
}

TEST_CASE("GPU times: ticks placed on the CPU's clock") {
    // 10 ns a tick; the counter read 1000 when the clock read 50'000 ns.
    const std::array<std::uint64_t, 3> ticks{400, 900, 1000};
    std::array<std::int64_t, 3> out{};
    render::gpu_times(ticks, 1000, 10.0f, 64, 50'000, out);
    CHECK(out == std::array<std::int64_t, 3>{44'000, 49'000, 50'000});

    // A counter of 36 bits that wrapped since the first mark.
    const std::uint64_t top = std::uint64_t{1} << 36;
    const std::array<std::uint64_t, 2> wrapped{top - 100, 50};
    std::array<std::int64_t, 2> late{};
    render::gpu_times(wrapped, 100, 1.0f, 36, 1000, late);
    CHECK(late == std::array<std::int64_t, 2>{800, 950});
}
