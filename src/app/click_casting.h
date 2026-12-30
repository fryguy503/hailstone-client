#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "game/keymap.h"

namespace hailstone { class Config; }

namespace hailstone::app {

// Mouse numbers follow ImGui. Modifier bits are Shift, Ctrl and Alt, respectively.
struct ClickBinding {
    int button = -1;
    int mods = 0;
    std::uint32_t spell = 0;
};

struct ClickCasting {
    bool enabled = false;
    bool group = true;
    bool raid = true;
    unsigned owner = 0;
    std::vector<ClickBinding> bindings;

    static bool valid(int button, int mods);
    // Index = modifiers * 5 + button. The first two buttons are never keyboard-map keys.
    using Shortcuts = std::array<int, 8 * 5>;
    static Shortcuts shortcuts(const game::KeyMap& map);
    const ClickBinding* find(int button, int mods) const;
    void load(const Config& config);
    void save(Config& config) const;

    // Only the same live spawn may receive the release. A failed press still owns the click.
    struct Press {
        ClickBinding binding;
        bool raid;
        std::string name;
        std::uint32_t spawn;
        std::uint64_t incarnation;
        double clicked_at;
        std::string caller{};
        std::uint32_t item = 0;
    };
    std::optional<Press> press;

    // The key map runs before the UI. Give the field the paint that actually
    // receives the button before running its command. Normal play has no delay.
    struct Pending {
        game::KeyCombo key;
        bool released = false;
        bool queued = false;
        bool keyboard_free = false;
    };
    std::array<Pending, 3> pending{};
    bool recording = false;
    bool capturing_keys = false;
    bool was_focused = true;
    void begin_frame();
    bool defer(const game::KeyCombo& key, bool down, bool mouse_over_ui, bool keyboard_free);
    bool waiting(Pending& p) const;
    void take(int button);
};

} // namespace hailstone::app
