#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "net/petition_packets.h"

namespace hailstone::net {
class GameConnection;
}

namespace hailstone::app {

class StaffPetitionWindow {
public:
    void draw(net::GameConnection& conn, bool& open);

private:
    void draw_detail(net::GameConnection& conn, const net::PetitionDetails& petition);

    bool was_open_ = false;
    std::uint32_t selected_ = 0, draft_number_ = 0, draft_timestamp_ = 0;
    std::array<char, net::kPetitionTextSize> draft_note_{};
    int priority_filter_ = 0, draft_priority_ = 0;
    bool unavailable_ = false;
    std::optional<net::PetitionAction> confirm_;
};

} // namespace hailstone::app
