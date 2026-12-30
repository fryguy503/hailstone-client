#pragma once

#include <algorithm>
#include <cstdint>
#include <unordered_map>

#include "assets/character.h"

namespace hailstone::render {

struct CameraFadeSettings {
    bool enabled = true;
    bool equipment = false;
    bool self = true;
    bool allies = false;
    bool pets = false;
    int minimum = 15; // percent
};

// Local to the camera's colour pass. The actor's own alpha, hit geometry and pose do not change.
struct CameraFade {
    float body = 1.0f, primary = 1.0f, secondary = 1.0f, head = 1.0f;
    float opacity(assets::AttachmentSlot slot) const {
        switch (slot) {
        case assets::AttachmentSlot::Primary: return std::min(body, primary);
        case assets::AttachmentSlot::Secondary: return std::min(body, secondary);
        case assets::AttachmentSlot::Head: return std::min(body, head);
        default: return body;
        }
    }
    float effect(bool helm, std::uint32_t held, bool offhand) const {
        return std::min(body, helm ? head : held ? (offhand ? secondary : primary) : 1.0f);
    }
    bool operator==(const CameraFade&) const = default;
};

class CameraFadeState;
struct CameraFadeView {
    const CameraFadeState* state = nullptr;
    CameraFade get(std::uint32_t id) const;
};

// At most one entry per obstructing spawn. The application finishes updating it before preparing
// either renderer. A view lives through this frame only, while the state keeps the transitions.
class CameraFadeState {
public:
    void clear() { entries_.clear(); }
    void begin();
    void step(std::uint32_t id, std::uint64_t incarnation, const CameraFade& target, float dt);
    CameraFadeView finish();
    CameraFadeView view() const { return {entries_.empty() ? nullptr : this}; }

private:
    friend struct CameraFadeView;
    struct Entry {
        std::uint64_t incarnation = 0;
        CameraFade value;
        bool seen = false;
        CameraFade floor{};
    };
    std::unordered_map<std::uint32_t, Entry> entries_;
};

inline CameraFade CameraFadeView::get(std::uint32_t id) const {
    if (!state) return {};
    const auto it = state->entries_.find(id);
    return it == state->entries_.end() ? CameraFade{} : it->second.value;
}

} // namespace hailstone::render
