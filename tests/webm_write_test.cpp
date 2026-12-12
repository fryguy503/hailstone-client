// core/webm_write.h: a WebM of VP8 frames.

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "core/webm_write.h"

using hailstone::encode_webm_vp8;
using hailstone::WebmFrame;

namespace {

bool holds(const std::vector<unsigned char>& data, const std::vector<unsigned char>& part) {
    return std::search(data.begin(), data.end(), part.begin(), part.end()) != data.end();
}
std::vector<unsigned char> bytes(const std::string& s) { return {s.begin(), s.end()}; }

} // namespace

TEST_CASE("webm write: an EBML header, a VP8 track, one block a frame, the comment as a tag") {
    const std::vector<WebmFrame> frames{{{1, 2, 3}, true}, {{4, 5}, false}, {{6}, false}};
    const auto webm = encode_webm_vp8(frames, 1536, 512, 10.0, "spell_visual: 13");
    REQUIRE(webm.size() > 4);
    CHECK(std::vector<unsigned char>(webm.begin(), webm.begin() + 4) == std::vector<unsigned char>{0x1A, 0x45, 0xDF, 0xA3});
    CHECK(holds(webm, bytes("webm")));
    CHECK(holds(webm, bytes("V_VP8")));
    CHECK(holds(webm, bytes("spell_visual: 13")));
    // The blocks: track 1, their times 0, 100 and 200 ms, the first a key frame.
    CHECK(holds(webm, {0x81, 0x00, 0x00, 0x80, 1, 2, 3}));
    CHECK(holds(webm, {0x81, 0x00, 0x64, 0x00, 4, 5}));
    CHECK(holds(webm, {0x81, 0x00, 0xC8, 0x00, 6}));
}

TEST_CASE("webm write: nothing without frames, without a key frame first, or past a cluster's span") {
    CHECK(encode_webm_vp8({}, 16, 16, 10.0).empty());
    const std::vector<WebmFrame> no_key{{{1}, false}};
    CHECK(encode_webm_vp8(no_key, 16, 16, 10.0).empty());
    std::vector<WebmFrame> long_clip(400, WebmFrame{{1}, false});
    long_clip.front().key = true;
    CHECK(encode_webm_vp8(long_clip, 16, 16, 10.0).empty()); // 40 s
    CHECK_FALSE(encode_webm_vp8(long_clip, 16, 16, 15.0).empty()); // 26.7 s
}
