#include "app/addon_fetch.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

#include "platform/crash_log.h"
#include "platform/thread_name.h"

namespace hailstone::app {

void fetch_side_by_side(std::size_t count, const std::function<void(std::size_t)>& fetch) {
    if (count == 0) return;
#ifndef __EMSCRIPTEN__
    if (count > 1) {
        std::atomic<std::size_t> next{0};
        std::mutex error_mutex;
        std::exception_ptr first_error;
        auto work = [&] {
            for (;;) {
                const std::size_t i = next.fetch_add(1, std::memory_order_relaxed);
                if (i >= count) return;
                try {
                    fetch(i);
                } catch (...) {
                    std::lock_guard lock(error_mutex);
                    if (!first_error) first_error = std::current_exception();
                }
            }
        };
        std::vector<std::thread> workers;
        const std::size_t max_workers = std::min(kAddonFetchesAtOnce - 1, count - 1);
        workers.reserve(max_workers);
        auto worker = [&] {
            platform::name_thread("addon fetch");
            platform::CrashStack crash_stack;
            work();
        };
        for (std::size_t i = 0; i < max_workers; ++i) {
            try {
                workers.emplace_back(worker);
            } catch (const std::system_error&) {
                break;
            }
        }
        work();
        for (std::thread& t : workers) t.join();
        if (first_error) std::rethrow_exception(first_error);
        return;
    }
#endif
    // The browser (one thread) and one item.
    std::exception_ptr first_error;
    for (std::size_t i = 0; i < count; ++i) {
        try {
            fetch(i);
        } catch (...) {
            if (!first_error) first_error = std::current_exception();
        }
    }
    if (first_error) std::rethrow_exception(first_error);
}

} // namespace hailstone::app
