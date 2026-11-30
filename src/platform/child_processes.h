#pragma once

// Other programs this one starts and leaves running (the box set's other Hailstone windows): started detached
// from this one's console, never stopped by it, and collected once they exit so none is left a zombie.

#include <string>
#include <utility>
#include <vector>

struct SDL_Process;

namespace hailstone::platform {

class ChildProcesses {
public:
    ChildProcesses() = default;
    ChildProcesses(const ChildProcesses&) = delete;
    ChildProcesses& operator=(const ChildProcesses&) = delete;
    ~ChildProcesses(); // forgets them: they go on running

    // args[0] is the program. False (with error set) when it could not be started; else `id` (when given) is
    // its number, never used again by this object.
    bool start(const std::vector<std::string>& args, std::string& error, int* id = nullptr);
    // Collects the ones that have exited: each one's id and exit code.
    std::vector<std::pair<int, int>> poll();
    std::size_t running() const { return children_.size(); }

private:
    struct Child {
        SDL_Process* process = nullptr;
        int id = 0;
    };
    std::vector<Child> children_;
    int next_id_ = 1;
};

} // namespace hailstone::platform
