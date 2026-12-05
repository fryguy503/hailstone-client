#pragma once

#include <cstddef>
#include <cstdint>

namespace hailstone::net {

struct RainSnowRequest {
    std::uint32_t rain = 0, snow = 0;
    std::int32_t on = 0;
    std::uint32_t hours = 0;
    std::int32_t kind = 0;
    std::uint32_t message = 0;
};

inline constexpr std::uint16_t kRainSnowOpcode = 0x7eb9;
inline constexpr std::size_t kRainSnowSize = 22; // includes the opcode

inline RainSnowRequest rain_snow_request(std::int32_t kind, std::int32_t on, std::uint8_t world_hour) {
    RainSnowRequest request;
    const bool snow = kind == 1;
    request.rain = snow ? 0 : 1;
    request.snow = snow ? 1 : 0;
    request.on = on;
    request.kind = kind;
    request.message = snow ? 13195 : 13186;
    if (on != 0) {
        ++request.message;
        request.hours = 23u - static_cast<std::uint32_t>(world_hour);
    }
    return request;
}

} // namespace hailstone::net
