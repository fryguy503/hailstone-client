#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace hailstone::plugin {

// One instance per Hooks. The client thread owns both the registrations and dispatch.
class AddonBus {
public:
    using Owner = std::uint32_t;
    using Reply = std::optional<std::string>;
    using Handler = std::function<Reply(std::string_view)>;
    struct Event {
        std::int64_t value;
        std::string text;
        std::uint32_t dropped = 0;
    };
    static constexpr std::size_t max_text = 4096;
    static constexpr std::size_t max_name = 64;
    static constexpr std::int64_t any = INT64_MIN;
    static bool valid_name(std::string_view name);
    static bool valid_text(std::string_view text);

    std::uint64_t subscribe(Owner owner, std::string_view topic, std::int64_t filter);
    bool unsubscribe(Owner owner, std::uint64_t token);
    std::optional<Event> poll(Owner owner, std::uint64_t token);
    void emit(std::string_view topic, std::int64_t value, std::string_view text = {});
    bool watches_spawns() const;

    bool publish(Owner owner, std::string_view name, std::uint32_t version, Handler fn);
    bool withdraw(Owner owner, std::string_view name, std::uint32_t version);
    Owner provider(std::string_view name, std::uint32_t version) const;
    Reply call(std::string_view name, std::uint32_t version, std::string_view request);
    void suspend(Owner owner, bool paused);
    void remove(Owner owner);

private:
    struct Queue {
        Owner owner;
        std::string topic;
        std::int64_t filter;
        std::deque<Event> inbox;
        std::uint32_t dropped = 0;
        bool paused = false;
    };
    struct Service {
        Owner owner;
        Handler fn;
        bool paused = false;
    };
    std::map<std::uint64_t, Queue> queues_;
    std::map<std::pair<std::string, std::uint32_t>, Service> services_;
    unsigned depth_ = 0;
};

} // namespace hailstone::plugin
