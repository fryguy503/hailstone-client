// Sealed animation pack files (core/pack_seal.h): a .glb compressed and encrypted under its pack's key, for one model.

#include <doctest/doctest.h>

#include <cstddef>
#include <string>
#include <vector>

#include "core/pack_seal.h"

using namespace hailstone;

namespace {

std::vector<std::byte> sample(std::size_t n) {
    std::vector<std::byte> v(n);
    for (std::size_t i = 0; i < n; ++i) v[i] = static_cast<std::byte>((i * 7) % 13); // repeats: zlib shrinks it
    return v;
}

PackKey key_of(std::uint8_t b) {
    PackKey k{};
    k.fill(b);
    return k;
}

PackNonce nonce_of(std::uint8_t b) {
    PackNonce n{};
    n.fill(b);
    return n;
}

} // namespace

TEST_CASE("Pack seal: a sealed file opens to the .glb it was made from") {
    const auto plain = sample(100000);
    const auto sealed = seal_pack_file(plain, key_of(1), "DAM", nonce_of(2));
    REQUIRE(sealed.size() > kSealedPackHeader);
    CHECK(sealed[8] == std::byte{0xa0}); // 100000 little endian
    CHECK(sealed[9] == std::byte{0x86});
    CHECK(sealed[10] == std::byte{1});
    CHECK(sealed.size() < plain.size()); // compressed before it was encrypted
    CHECK(is_sealed_pack(sealed));
    CHECK_FALSE(is_sealed_pack(plain));
    std::string why;
    const auto open = open_pack_file(sealed, key_of(1), "DAM", 1 << 20, &why);
    REQUIRE(open.has_value());
    CHECK(*open == plain);

    // An empty file seals and opens too.
    const auto none = seal_pack_file({}, key_of(1), "DAM", nonce_of(3));
    const auto back = open_pack_file(none, key_of(1), "DAM", 1 << 20);
    REQUIRE(back.has_value());
    CHECK(back->empty());
}

TEST_CASE("Pack seal: the wrong key, another model, a changed byte or a newer version does not open") {
    const auto plain = sample(5000);
    const auto sealed = seal_pack_file(plain, key_of(1), "DAM", nonce_of(2));
    std::string why;
    CHECK_FALSE(open_pack_file(sealed, key_of(9), "DAM", 1 << 20, &why).has_value());
    CHECK(why.find("does not open") != std::string::npos);
    CHECK_FALSE(open_pack_file(sealed, key_of(1), "DAF", 1 << 20).has_value()); // renamed to another model's

    for (std::size_t at : {std::size_t{8}, std::size_t{20}, std::size_t{45}, sealed.size() - 1}) {
        auto bad = sealed;
        bad[at] ^= std::byte{1}; // the size, the nonce, the tag, the text
        CHECK_FALSE(open_pack_file(bad, key_of(1), "DAM", 1 << 20).has_value());
    }
    auto newer = sealed;
    newer[6] = std::byte{2};
    CHECK_FALSE(open_pack_file(newer, key_of(1), "DAM", 1 << 20, &why).has_value());
    CHECK(why.find("newer Hailstone") != std::string::npos);

    CHECK_FALSE(open_pack_file(sealed, key_of(1), "DAM", 100, &why).has_value()); // past the caller's limit
    CHECK(why == "too large");
    CHECK_FALSE(open_pack_file(std::vector<std::byte>(10), key_of(1), "DAM", 1 << 20).has_value());
}

TEST_CASE("Pack seal: a key reads as 64 hex digits") {
    const std::string hex(64, 'a');
    const auto k = parse_pack_key(" " + hex + "\r\n");
    REQUIRE(k.has_value());
    CHECK(pack_key_hex(*k) == hex);
    CHECK(parse_pack_key("ABCD" + std::string(60, '0')).has_value()); // either case
    CHECK_FALSE(parse_pack_key(std::string(63, 'a')).has_value());
    CHECK_FALSE(parse_pack_key(std::string(64, 'g')).has_value());
    CHECK_FALSE(parse_pack_key("").has_value());
}
