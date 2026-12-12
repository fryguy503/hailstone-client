#pragma once

// Hailstone's own layouts. A pose belongs to one existing instance in one estate. No item or inventory data
// is reconstructed from a file and neither a restore nor its undo adds, stores or removes objects.
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "game/real_estate.h"

namespace hailstone::game {

struct HousingPose {
    std::uint32_t item = 0, kind = 0;
    std::string serial;
    float heading = 0, pitch = 0, roll = 0, scale = 1;
    glm::vec3 position{0.0f};

    bool matches(const net::RePlacedItem& placed) const;
    bool operator==(const HousingPose&) const = default;
};

struct HousingScope {
    std::uint32_t yard = kReNone, estate = kReNone, definition = kReNone;
    bool operator==(const HousingScope&) const = default;
};

struct HousingLayout {
    HousingScope scope;
    std::vector<HousingPose> poses;
    bool operator==(const HousingLayout&) const = default;
};

struct HousingPlan {
    HousingLayout before, after;
    std::size_t skipped = 0;
    bool operator==(const HousingPlan&) const = default;
};

struct HousingLayouts {
    std::map<std::string, HousingLayout> named;
    // Only undo objects still at the position we requested. This also covers a partially completed restore.
    std::optional<HousingPlan> undo;
    static constexpr std::size_t max_layouts = 32, max_objects = 2048;
    static bool valid_name(std::string_view name);
    std::string serialize() const;
    static std::optional<HousingLayouts> parse(std::string_view bytes);
    HousingPlan plan(std::string_view name, const HousingLayout& current) const; // empty name means Undo
};

// The caller verifies access to the plot. Only already placed free-mode objects with a matching summary row qualify.
HousingLayout capture_housing(const RealEstateManager& manager, HousingScope scope);
bool housing_pose_current(const RealEstateManager& manager, HousingScope scope, const HousingPose& pose);

} // namespace hailstone::game
