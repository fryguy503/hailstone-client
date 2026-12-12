#pragma once

#include <utility>

#include "core/file_writer.h"

namespace hailstone::app {

// The test runner stops the global writer to make ordinary tests synchronous. Delayed map tests need a real
// reader and writer instead. Create the scope before the UI, so both threads drain after its windows are gone.
class ScopedMapFilesForTest {
public:
    ScopedMapFilesForTest() : previous_(std::exchange(current_, &files_)) {}
    ~ScopedMapFilesForTest() { current_ = previous_; }

    static core::FileWriter& current() { return current_ ? *current_ : core::file_writer(); }

private:
    inline static thread_local core::FileWriter* current_ = nullptr;
    core::FileWriter files_;
    core::FileWriter* previous_;
};

} // namespace hailstone::app
