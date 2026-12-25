#pragma once

// SHA-256 (FIPS 180-4): the server's client files are listed and checked by it (net/server_files.h), and its own
// plugins and scripts known by it (plugin/policy.h). The shared asset cache names its files by it
// (core/shared_file_cache.h), which hashes a login's character files.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace hailstone {

using Sha256Digest = std::array<std::uint8_t, 32>;

// The code that does the rounds. Both give the same digest.
enum class Sha256Code : std::uint8_t {
    Best,  // the processor's own SHA instructions where it has them (x86-64), else Plain
    Plain, // portable C++ on every machine: for the tests, which compare the two
};
// Whether Best uses the processor's instructions here. The processor is asked once.
bool sha256_uses_processor();

class Sha256 {
public:
    explicit Sha256(Sha256Code code = Sha256Code::Best);
    void update(std::span<const std::byte> data);
    void update(std::string_view data) { update(std::as_bytes(std::span(data.data(), data.size()))); }
    Sha256Digest finish();

private:
    using Blocks = void (*)(std::uint32_t* h, const std::uint8_t* p, std::size_t count);

    Blocks blocks_;
    std::array<std::uint32_t, 8> h_{};
    std::array<std::uint8_t, 64> buf_{};
    std::size_t used_ = 0;
    std::uint64_t length_ = 0;
};

Sha256Digest sha256(std::span<const std::byte> data);
Sha256Digest sha256(std::string_view data);

// Lower-case hex, 64 characters; parse_sha256 takes either case.
std::string to_hex(const Sha256Digest& d);
std::optional<Sha256Digest> parse_sha256(std::string_view hex);

} // namespace hailstone
