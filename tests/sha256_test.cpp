// core/sha256.h against the FIPS 180-4 examples.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "core/sha1.h"
#include "core/sha256.h"

using namespace hailstone;

namespace {

Sha256Digest digest_of(std::span<const std::byte> data, Sha256Code code, std::size_t piece = 0) {
    Sha256 s(code);
    if (piece == 0) piece = std::max<std::size_t>(data.size(), 1);
    for (std::size_t i = 0; i < data.size(); i += piece) s.update(data.subspan(i, std::min(piece, data.size() - i)));
    return s.finish();
}

Sha256Digest digest_of(std::string_view text, Sha256Code code, std::size_t piece = 0) {
    return digest_of(std::as_bytes(std::span(text.data(), text.size())), code, piece);
}

} // namespace

TEST_CASE("sha256: FIPS 180-4 vectors") {
    CHECK(to_hex(sha256(std::string_view(""))) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(to_hex(sha256(std::string_view("abc"))) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(to_hex(sha256(std::string_view("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"))) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    std::string million(1000000, 'a');
    CHECK(to_hex(sha256(million)) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("sha256: the plain code and the processor's instructions both give the published digests") {
    MESSAGE("SHA instructions: ", sha256_uses_processor() ? "used" : "not on this processor");
    for (const auto code : {Sha256Code::Best, Sha256Code::Plain}) {
        CAPTURE(static_cast<int>(code));
        CHECK(to_hex(digest_of("", code)) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        CHECK(to_hex(digest_of("abc", code)) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        CHECK(to_hex(digest_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", code)) ==
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
        CHECK(to_hex(digest_of("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
                               "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu", code)) ==
              "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
        CHECK(to_hex(digest_of(std::string(1000000, 'a'), code, 4096 + 1)) ==
              "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    }
}

TEST_CASE("sha256: every length, in one go, in pieces and unaligned, is the same both ways") {
    constexpr std::size_t kLongest = 300, kShifts = 16;
    std::vector<std::byte> bytes(kLongest + kShifts);
    std::uint32_t x = 0x2545f491;
    for (auto& b : bytes) { // xorshift: bytes with every bit in use
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        b = static_cast<std::byte>(x >> 24);
    }
    int different = 0;
    for (std::size_t length = 0; length <= kLongest; ++length) {
        for (std::size_t shift = 0; shift < kShifts; ++shift) {
            const auto data = std::span<const std::byte>(bytes).subspan(shift, length);
            const auto plain = digest_of(data, Sha256Code::Plain);
            different += digest_of(data, Sha256Code::Best) != plain;
            for (const std::size_t piece : {1, 7, 63, 64, 65, 130}) {
                different += digest_of(data, Sha256Code::Best, piece) != plain;
                different += digest_of(data, Sha256Code::Plain, piece) != plain;
            }
        }
    }
    CHECK(different == 0);
}

TEST_CASE("sha256: fed in pieces, the same digest") {
    std::string text = "The quick brown fox jumps over the lazy dog, again and again and again.";
    Sha256 s;
    for (std::size_t i = 0; i < text.size(); i += 7) s.update(std::string_view(text).substr(i, 7));
    CHECK(s.finish() == sha256(text));
}

TEST_CASE("parse_sha256: round trip, either case, rejects bad text") {
    auto d = sha256(std::string_view("abc"));
    CHECK(parse_sha256(to_hex(d)) == d);
    std::string upper = to_hex(d);
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    CHECK(parse_sha256(upper) == d);
    CHECK_FALSE(parse_sha256("abc"));
    CHECK_FALSE(parse_sha256(std::string(64, 'g')));
}

TEST_CASE("sha1: FIPS 180-4 vectors") {
    CHECK(to_hex(sha1("")) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(to_hex(sha1("abc")) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(to_hex(sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
          "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    CHECK(to_hex(sha1(std::string(1000, 'a'))) == to_hex(sha1(std::string(500, 'a') + std::string(500, 'a'))));
}
