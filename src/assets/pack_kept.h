#pragma once

// What is read of a texture pack (m2/'s tables), kept for the last two packs by their generation
// (TextureOverrides::generation): a window showing boxes whose characters use different packs goes back and forth
// between two (TextureOverrides::use_folder brings the one before back with its generation), and reads neither
// again. A pack read again (set_folder) has a new generation, so its tables are read anew. Not locked: its owner's
// mutex guards it.

#include <cstdint>
#include <memory>
#include <utility>

namespace hailstone::assets {

template <typename T> class PackKept {
public:
    // The tables read for `generation`, or null. The ones before found become the newest again, and `back` says so
    // (what follows the pack in use, as the archive folder, is set again).
    std::shared_ptr<T> find(std::uint64_t generation, bool* back = nullptr) {
        if (back) *back = false;
        if (now_ && now_->generation == generation) return now_;
        if (!before_ || before_->generation != generation) return nullptr;
        std::swap(now_, before_);
        if (back) *back = true;
        return now_;
    }
    // Kept as the newest; the oldest goes.
    void keep(std::shared_ptr<T> tables) { before_ = std::exchange(now_, std::move(tables)); }

private:
    std::shared_ptr<T> now_, before_;
};

} // namespace hailstone::assets
