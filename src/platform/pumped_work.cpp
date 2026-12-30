#include "platform/pumped_work.h"

#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>

#include "platform/crash_log.h"
#include "platform/thread_name.h"

namespace hailstone::platform {

void run_pumping(const std::function<void()>& work, const std::function<void()>& pump,
                 std::chrono::milliseconds every) {
#ifdef __EMSCRIPTEN__
    (void)pump;
    (void)every;
    work();
#else
    pump();
    std::mutex mutex;
    std::condition_variable changed;
    bool done = false;
    std::exception_ptr error;
    std::thread thread([&] {
        const CrashStack crash_stack; // a report even when the stack runs out
        name_thread("load step");
        try {
            work();
        } catch (...) {
            error = std::current_exception();
        }
        {
            std::lock_guard lock(mutex);
            done = true;
        }
        changed.notify_all();
    });
    try {
        std::unique_lock lock(mutex);
        while (!changed.wait_for(lock, every, [&] { return done; })) {
            lock.unlock();
            pump();
            lock.lock();
        }
    } catch (...) {
        if (thread.joinable()) thread.join();
        throw;
    }
    thread.join();
    if (error) std::rethrow_exception(error);
#endif
}

} // namespace hailstone::platform
