#pragma once

// The texture ids a headless box's UI hands out in place of real ones (docs/research/headless-boxes.md, "Which
// windows are the box's"): a box has no GPU, so its ui::UiTextures names each picture it would load (a UI file, a game
// file, a picture on the disk) instead of uploading it. Its windows draw with these ids; the display, which has the
// same game folder, loads the picture each id names through its own UiTextures (UiTextures::resolve) and draws with
// that. Only ImGui's own textures (the fonts) carry pixels across.
//
// An id is kTag plus the name's number, a value no pointer takes (above the user half of a 64-bit address space), so a
// named id is never taken for a real texture. Main thread only, as ImGui's draw calls are.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/texture_ids.h"

namespace hailstone::ui {

#ifndef __EMSCRIPTEN__ // the 32-bit browser build runs no boxes: nothing gives a name there, and named() is false for all
static_assert(sizeof(void*) == 8, "a named id needs a 64-bit ImTextureID (the client builds 64-bit only)");
#endif

class TextureNames {
public:
    static constexpr std::uint64_t kTag = 0x7e00'0000'0000'0000ull;
    static constexpr std::uint64_t kNumberMask = 0x0000'ffff'ffff'ffffull;

    static bool named(const void* id) {
        return (reinterpret_cast<std::uintptr_t>(id) & ~kNumberMask) == kTag;
    }
    // ImGui's own textures in a box's context (the font atlas's pages): the box plays the renderer's part with no GPU
    // and gives each this id from its ImTextureData::UniqueID; their pixels go to the display, which makes them there.
    static constexpr std::uint64_t kFontTag = 0x7d00'0000'0000'0000ull;
    static constexpr std::uint64_t font_id(int unique_id) { return kFontTag | static_cast<std::uint32_t>(unique_id); }
    static bool font(std::uint64_t id) { return (id & ~kNumberMask) == kFontTag; }

    // The id for a name, the same for the whole run. A new name is also queued for the display (take_new) and
    // counts as a live texture, so the Lua drawing calls draw it (ui/texture_ids.h).
    void* id(std::string_view name) {
        if (const auto it = numbers_.find(name); it != numbers_.end()) return as_id(it->second);
        const std::uint64_t number = names_.size() + 1;
        names_.emplace_back(name);
        numbers_.emplace(std::string(name), number);
        fresh_.emplace_back(number | kTag, std::string(name));
        void* id = as_id(number);
        texture_id_added(id);
        return id;
    }
    // The name an id was given, nullopt for an id of no name.
    std::optional<std::string> name(const void* id) const {
        if (!named(id)) return std::nullopt;
        const std::uint64_t number = reinterpret_cast<std::uintptr_t>(id) & kNumberMask;
        if (number == 0 || number > names_.size()) return std::nullopt;
        return names_[number - 1];
    }
    // The names given since the last take, with their ids: what the display has not been told yet.
    std::vector<std::pair<std::uint64_t, std::string>> take_new() { return std::exchange(fresh_, {}); }
    // Every name given, with its id: for a display that comes later (an attach), told all of them again.
    std::vector<std::pair<std::uint64_t, std::string>> all() const {
        std::vector<std::pair<std::uint64_t, std::string>> out;
        out.reserve(names_.size());
        for (std::size_t i = 0; i < names_.size(); ++i) out.emplace_back((i + 1) | kTag, names_[i]);
        return out;
    }
    std::size_t size() const { return names_.size(); }

private:
    static void* as_id(std::uint64_t number) { return reinterpret_cast<void*>(static_cast<std::uintptr_t>(number | kTag)); }

    std::vector<std::string> names_; // by number - 1
    std::map<std::string, std::uint64_t, std::less<>> numbers_;
    std::vector<std::pair<std::uint64_t, std::string>> fresh_;
};

} // namespace hailstone::ui
