// core/vp8_encode.h: the VP8 encoder's frames, read back with RFC 6386 section 7.3's boolean decoder. (That a real
// decoder shows them is checked by hand with ffmpeg and vpxdec: docs/m2-models.md "Spell images".)

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/vp8_encode.h"

using hailstone::Vp8Encoder;

namespace {

// RFC 6386 section 7.3's decoder.
class BoolDecoder {
public:
    BoolDecoder(const unsigned char* data, std::size_t size) : data_(data), end_(data + size) {
        for (int i = 0; i < 2; ++i) value_ = (value_ << 8) | next();
    }
    bool get(int prob) {
        const std::uint32_t split = 1 + (((range_ - 1) * static_cast<std::uint32_t>(prob)) >> 8);
        const std::uint32_t big = split << 8;
        bool bit = false;
        if (value_ >= big) {
            bit = true;
            range_ -= split;
            value_ -= big;
        } else {
            range_ = split;
        }
        while (range_ < 128) {
            value_ <<= 1;
            range_ <<= 1;
            if (++bit_count_ == 8) {
                bit_count_ = 0;
                value_ |= next();
            }
        }
        return bit;
    }
    std::uint32_t literal(int bits) {
        std::uint32_t v = 0;
        while (bits-- > 0) v = (v << 1) | (get(128) ? 1u : 0u);
        return v;
    }

private:
    std::uint32_t next() { return data_ < end_ ? *data_++ : 0u; }
    const unsigned char* data_;
    const unsigned char* end_;
    std::uint32_t value_ = 0, range_ = 255;
    int bit_count_ = 0;
};

std::vector<std::byte> frame(std::uint32_t w, std::uint32_t h, int shade) {
    std::vector<std::byte> rgba(std::size_t{w} * h * 4);
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        const std::size_t x = (i / 4) % w;
        rgba[i] = static_cast<std::byte>(x < w / 2 ? shade : 200);
        rgba[i + 1] = static_cast<std::byte>(80);
        rgba[i + 2] = static_cast<std::byte>(x % 7 * 30);
        rgba[i + 3] = std::byte{255};
    }
    return rgba;
}

} // namespace

TEST_CASE("vp8 encode: a key frame first, its size and header as RFC 6386 section 9 lays them out") {
    Vp8Encoder enc(70, 33, 40);
    bool key = false;
    const auto f = enc.encode(frame(70, 33, 50), &key);
    CHECK(key);
    REQUIRE(f.size() > 10);
    const std::uint32_t tag = f[0] | (f[1] << 8) | (f[2] << 16);
    CHECK((tag & 1u) == 0u);        // a key frame
    CHECK(((tag >> 1) & 7u) == 0u); // version 0
    CHECK(((tag >> 4) & 1u) == 1u); // shown
    const std::uint32_t first_size = tag >> 5;
    CHECK(f[3] == 0x9d);
    CHECK(f[4] == 0x01);
    CHECK(f[5] == 0x2a);
    CHECK((f[6] | (f[7] << 8)) == 70);
    CHECK((f[8] | (f[9] << 8)) == 33);
    REQUIRE(10 + first_size < f.size()); // the token partition follows

    BoolDecoder d(f.data() + 10, first_size);
    CHECK(d.literal(1) == 0); // colour space
    CHECK(d.literal(1) == 0); // clamping
    CHECK(d.literal(1) == 0); // segmentation
    CHECK(d.literal(1) == 0); // filter type
    CHECK(d.literal(6) == 0); // loop filter level
    CHECK(d.literal(3) == 0); // sharpness
    CHECK(d.literal(1) == 0); // loop filter adjustments
    CHECK(d.literal(2) == 0); // one token partition
    CHECK(d.literal(7) == 40); // the quantizer index
}

TEST_CASE("vp8 encode: later frames are inter frames; one unchanged codes every macroblock as skipped") {
    Vp8Encoder enc(64, 48);
    const auto first = enc.encode(frame(64, 48, 50));
    bool key = true;
    const auto same = enc.encode(frame(64, 48, 50), &key);
    CHECK_FALSE(key);
    REQUIRE(same.size() > 3);
    CHECK((same[0] & 1u) == 1u); // an inter frame
    CHECK(same.size() < first.size());
    const auto changed = enc.encode(frame(64, 48, 120));
    CHECK(changed.size() > same.size()); // the left half changed: coded
    CHECK(enc.encode(std::vector<std::byte>(10)).empty()); // too few bytes
}
