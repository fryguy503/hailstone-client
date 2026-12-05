#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "net/soulmark_packets.h"

namespace hailstone::net { class GameConnection; }

namespace hailstone::app {

class SoulmarkUi {
public:
    void draw(net::GameConnection& conn);

private:
    std::uint64_t revision_ = 0;
    std::optional<std::size_t> selected_;
    std::array<std::string, net::kSoulmarkLimit> dates_;
    std::array<char, net::kSoulmarkTextLimit + 1> draft_{};
    std::array<char, 256> edit_{};
    int category_ = 0;
    bool removing_ = false;
    bool failed_ = false;
};

} // namespace hailstone::app
