#pragma once

// Minimal WebM writer (the viewer's spell pictures): one video track of VP8 frames (core/vp8_encode.h) at a steady
// frame rate, in one cluster of SimpleBlocks, with the duration and an optional comment tag. Enough for a browser's
// <video> to play a short clip from a local file; no cues (a clip this short needs no seeking index).

#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

namespace hailstone {

struct WebmFrame {
    std::vector<unsigned char> data; // a VP8 frame
    bool key = false;
};

// The file's bytes: `frames` at `fps` frames a second (1 to 1000), each width x height. A `comment` not empty is
// written as a COMMENT tag. Empty when there are no frames, the first is not a key frame, or the clip runs past the
// cluster's 32.767 seconds.
std::vector<unsigned char> encode_webm_vp8(std::span<const WebmFrame> frames, std::uint32_t width,
                                           std::uint32_t height, double fps, std::string_view comment = {});

// Encodes and writes the file (its folder made first). False when it cannot be made or written.
bool write_webm_vp8(const std::filesystem::path& path, std::span<const WebmFrame> frames, std::uint32_t width,
                    std::uint32_t height, double fps, std::string_view comment = {});

} // namespace hailstone
