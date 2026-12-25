#pragma once

// The next zone's character models, built while the server still moves the player there. Which models: those its
// spawns wore at the last visits, from a small list per zone (cache/models/<server>/<zone>.txt, docs/layout.md). It
// holds model codes only ("HUM"): no names of players, no looks, no counts.

#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace hailstone::assets {

class CharacterLibrary;

struct ListedModel {
    std::string code;        // upper case
    int visits_ago = 0;      // 0: worn at the last visit
    bool operator==(const ListedModel&) const = default;
};

// A code not worn for this many visits in a row leaves the list.
inline constexpr int kModelListVisits = 3;
// The most codes a list holds: about twice what the busiest zone's crowd wears.
inline constexpr std::size_t kModelListMost = 128;
// A longer file is none of ours: kModelListMost lines of the longest code fit.
inline constexpr std::size_t kModelListBytes = 4096;
inline constexpr std::size_t kModelCodeLength = 16;

// The list's text read back. Anything but what model_list_text writes (another first line, a code that is not 1 to
// kModelCodeLength letters, digits or '_', a visit too long ago, too long) gives an empty list: a code
// becomes a file name, so none of it is trusted.
std::vector<ListedModel> parse_model_list(std::string_view text);
std::string model_list_text(const std::vector<ListedModel>& list);
// The list after a visit in which `worn` were worn: those first, then what the visits before it wore.
std::vector<ListedModel> next_model_list(const std::vector<ListedModel>& last, const std::vector<std::string>& worn);

// Builds a library's models one after another on a thread of its own (CharacterLibrary::build_ahead).
class ModelsAhead {
public:
    ModelsAhead() = default;
    ~ModelsAhead() { stop(); }
    ModelsAhead(const ModelsAhead&) = delete;
    ModelsAhead& operator=(const ModelsAhead&) = delete;

    void start(std::shared_ptr<const CharacterLibrary> library, std::vector<std::string> codes);
    // No further model is begun. The one in hand is finished on the thread; nobody waits for it here.
    void request_stop() { stopping_.store(true, std::memory_order_relaxed); }
    // The same, and waits for the one in hand.
    void stop();
    // Between hold and release no further model is begun, so the caller waits for the library's mutex at most once
    // for the model in hand: the mutex is not fair, and a busy builder would take it again and again.
    void hold() { held_.store(true); }
    void release();
    // Waits until every model is built (tests).
    void finish();

private:
    std::atomic<bool> stopping_{false};
    std::atomic<bool> held_{false};
    std::thread thread_;
};

} // namespace hailstone::assets
