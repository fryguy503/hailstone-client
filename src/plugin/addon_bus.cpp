#include "plugin/addon_bus.h"

#include <algorithm>
#include <utility>

#include "core/process_serial.h"

namespace hailstone::plugin {

bool AddonBus::valid_name(std::string_view name) {
    return !name.empty() && name.size() <= max_name && std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '.' || c == '_' || c == '-';
    });
}

bool AddonBus::valid_text(std::string_view text) {
    return text.size() <= max_text && text.find('\0') == std::string_view::npos;
}

std::uint64_t AddonBus::subscribe(Owner owner, std::string_view topic, std::int64_t filter) {
    if (!owner || (topic != "spawn.add" && topic != "spawn.remove" && topic != "zone" &&
                   topic != "state" && topic != "chat")) return 0;
    if (std::count_if(queues_.begin(), queues_.end(), [owner](const auto& q) { return q.second.owner == owner; }) >= 16)
        return 0;
    const auto token = core::next_process_identity();
    queues_.emplace(token, Queue{owner, std::string(topic), filter, {}});
    return token;
}

bool AddonBus::unsubscribe(Owner owner, std::uint64_t token) {
    auto it = queues_.find(token);
    if (it == queues_.end() || it->second.owner != owner) return false;
    queues_.erase(it);
    return true;
}

std::optional<AddonBus::Event> AddonBus::poll(Owner owner, std::uint64_t token) {
    auto it = queues_.find(token);
    if (it == queues_.end() || it->second.owner != owner || it->second.inbox.empty()) return {};
    auto& q = it->second;
    auto event = std::move(q.inbox.front());
    q.inbox.pop_front();
    event.dropped = std::exchange(q.dropped, 0);
    return event;
}

void AddonBus::emit(std::string_view topic, std::int64_t value, std::string_view text) {
    for (auto& [token, q] : queues_) {
        if (q.paused || topic != q.topic || (q.filter != any && q.filter != value)) continue;
        if (q.inbox.size() == 64 || !valid_text(text)) {
            if (q.dropped != UINT32_MAX) ++q.dropped;
            if (!valid_text(text)) continue;
            q.inbox.pop_front();
        }
        q.inbox.push_back({value, std::string(text)});
    }
}

bool AddonBus::watches_spawns() const {
    return std::any_of(queues_.begin(), queues_.end(), [](const auto& q) {
        return !q.second.paused && q.second.topic.starts_with("spawn.");
    });
}

bool AddonBus::publish(Owner owner, std::string_view name, std::uint32_t version, Handler fn) {
    if (!owner || !valid_name(name) || !version || !fn) return false;
    if (std::count_if(services_.begin(), services_.end(), [owner](const auto& s) { return s.second.owner == owner; }) >= 16)
        return false;
    return services_.emplace(std::make_pair(std::string(name), version), Service{owner, std::move(fn)}).second;
}

bool AddonBus::withdraw(Owner owner, std::string_view name, std::uint32_t version) {
    const auto it = services_.find({std::string(name), version});
    if (it == services_.end() || it->second.owner != owner) return false;
    services_.erase(it);
    return true;
}

AddonBus::Owner AddonBus::provider(std::string_view name, std::uint32_t version) const {
    const auto it = services_.find({std::string(name), version});
    return it == services_.end() || it->second.paused ? 0 : it->second.owner;
}

AddonBus::Reply AddonBus::call(std::string_view name, std::uint32_t version, std::string_view request) {
    if (depth_ >= 8 || !valid_text(request)) return {};
    const auto it = services_.find({std::string(name), version});
    if (it == services_.end() || it->second.paused) return {};
    auto fn = it->second.fn; // A provider may withdraw itself during the call.
    struct Depth {
        unsigned& depth;
        ~Depth() { --depth; }
    } guard{depth_};
    ++depth_;
    auto reply = fn(request);
    if (reply && !valid_text(*reply)) return {};
    return reply;
}

void AddonBus::suspend(Owner owner, bool paused) {
    for (auto& [key, q] : queues_) {
        if (q.owner != owner) continue;
        q.paused = paused;
        q.inbox.clear();
        q.dropped = 0;
    }
    for (auto& [key, s] : services_)
        if (s.owner == owner) s.paused = paused;
}

void AddonBus::remove(Owner owner) {
    std::erase_if(queues_, [owner](const auto& q) { return q.second.owner == owner; });
    std::erase_if(services_, [owner](const auto& s) { return s.second.owner == owner; });
}

} // namespace hailstone::plugin
