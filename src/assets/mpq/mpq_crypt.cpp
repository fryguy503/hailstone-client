#include "assets/mpq/mpq_crypt.h"

#include <array>

namespace hailstone::assets {

namespace {

// 5 x 256 words: one run of 256 per hash type (TableOffset .. FileKey), then the cipher's (at 0x400).
const std::array<std::uint32_t, 1280>& crypt_table() {
    static const std::array<std::uint32_t, 1280> table = [] {
        std::array<std::uint32_t, 1280> t{};
        std::uint32_t seed = 0x00100001;
        for (std::uint32_t i = 0; i < 256; ++i) {
            for (std::uint32_t j = 0, at = i; j < 5; ++j, at += 256) {
                seed = (seed * 125 + 3) % 0x2AAAAB;
                const std::uint32_t high = (seed & 0xFFFF) << 16;
                seed = (seed * 125 + 3) % 0x2AAAAB;
                t[at] = high | (seed & 0xFFFF);
            }
        }
        return t;
    }();
    return table;
}

std::uint32_t upper_slash(char c) {
    const auto b = static_cast<std::uint8_t>(c);
    if (b >= 'a' && b <= 'z') return static_cast<std::uint32_t>(b) - ('a' - 'A');
    if (b == '/') return '\\';
    return b;
}

std::uint32_t load_le(const std::byte* p) {
    return std::to_integer<std::uint32_t>(p[0]) | (std::to_integer<std::uint32_t>(p[1]) << 8) |
           (std::to_integer<std::uint32_t>(p[2]) << 16) | (std::to_integer<std::uint32_t>(p[3]) << 24);
}

void store_le(std::byte* p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<std::byte>((v >> (8 * i)) & 0xff);
}

std::uint32_t next_key(std::uint32_t key) { return ((~key << 21) + 0x11111111u) | (key >> 11); }

} // namespace

std::uint32_t mpq_hash(std::string_view name, MpqHash type) {
    const auto& table = crypt_table();
    const std::uint32_t base = static_cast<std::uint32_t>(type) << 8;
    std::uint32_t seed1 = 0x7FED7FED, seed2 = 0xEEEEEEEE;
    for (char c : name) {
        const std::uint32_t ch = upper_slash(c);
        seed1 = table[base + ch] ^ (seed1 + seed2);
        seed2 = ch + seed1 + seed2 + (seed2 << 5) + 3;
    }
    return seed1;
}

std::uint32_t mpq_file_key(std::string_view name, std::uint32_t block_offset, std::uint32_t file_size, bool fix_key) {
    if (const auto slash = name.find_last_of("\\/"); slash != std::string_view::npos) name.remove_prefix(slash + 1);
    std::uint32_t key = mpq_hash(name, MpqHash::FileKey);
    if (fix_key) key = (key + block_offset) ^ file_size;
    return key;
}

void mpq_decrypt(std::span<std::byte> data, std::uint32_t key) {
    const auto& table = crypt_table();
    std::uint32_t seed = 0xEEEEEEEE;
    for (std::size_t i = 0; i + 4 <= data.size(); i += 4) {
        seed += table[0x400 + (key & 0xFF)];
        const std::uint32_t plain = load_le(&data[i]) ^ (key + seed);
        key = next_key(key);
        seed = plain + seed + (seed << 5) + 3;
        store_le(&data[i], plain);
    }
}

void mpq_encrypt(std::span<std::byte> data, std::uint32_t key) {
    const auto& table = crypt_table();
    std::uint32_t seed = 0xEEEEEEEE;
    for (std::size_t i = 0; i + 4 <= data.size(); i += 4) {
        seed += table[0x400 + (key & 0xFF)];
        const std::uint32_t plain = load_le(&data[i]);
        store_le(&data[i], plain ^ (key + seed));
        key = next_key(key);
        seed = plain + seed + (seed << 5) + 3;
    }
}

} // namespace hailstone::assets
