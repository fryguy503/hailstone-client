#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace hailstone::ui { class UiIni; }

namespace hailstone::app {

class ClassColors {
public:
    // The existing Raid Options buttons and legacy UI.ini keys use this order.
    static constexpr std::array<std::uint32_t, 16> kRaidButtonClasses{
        8, 15, 2, 6, 14, 13, 7, 11, 3, 4, 9, 5, 10, 1, 12, 16};

    void load(ui::UiIni* ini);
    std::optional<std::uint32_t> color(std::uint32_t class_id) const;
    std::uint64_t revision() const { return revision_; }
    bool attached() const { return ini_ != nullptr; }
    bool set(std::uint32_t class_id, std::uint32_t rgb);
    bool reset(std::optional<std::uint32_t> class_id = std::nullopt);

private:
    using Palette = std::array<std::optional<std::uint32_t>, kRaidButtonClasses.size()>;
    void update(const Palette& colors);
    ui::UiIni* ini_ = nullptr;
    Palette colors_;
    std::uint64_t revision_ = 0;
};

} // namespace hailstone::app
