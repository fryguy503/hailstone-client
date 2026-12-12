#pragma once

// Minimal VP8 encoder (the viewer's spell pictures, written into WebM by core/webm_write.h), to the format of RFC 6386
// (VP8 Data Format and Decoding Guide). It codes what short clips on a still backdrop need, and no more:
// - the first frame a key frame, every macroblock DC-predicted (16x16 luma, 8x8 chroma);
// - every later frame an inter frame, every macroblock predicted from the last frame unmoved (ZEROMV), its residue
//   coded only where it changed (a macroblock whose coefficients all quantize to zero is skipped outright);
// - one quantizer for the whole clip, the default token probabilities (no updates), one token partition, no loop
//   filter, no segmentation, no golden or altref frame.
// The encoder reconstructs each frame exactly as a decoder does (RFC 6386 section 14's inverse transforms), so the
// next frame's prediction matches the decoder's.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace hailstone {

class Vp8Encoder {
public:
    // Frames of width x height (1 to 16383 each way). `q_index`: the quantizer index, 0 (finest) to 127 (coarsest).
    Vp8Encoder(std::uint32_t width, std::uint32_t height, int q_index = 24);

    // The next frame, RGBA8 pixels (top row first, alpha ignored), as a VP8 frame's bytes; `key` set when it is a key
    // frame (the first). Empty when `rgba` holds fewer bytes than a frame.
    std::vector<unsigned char> encode(std::span<const std::byte> rgba, bool* key = nullptr);

    std::uint32_t width() const { return width_; }
    std::uint32_t height() const { return height_; }

private:
    struct Plane {
        int width = 0, height = 0; // whole macroblocks
        std::vector<std::uint8_t> pixels;
        std::uint8_t at(int x, int y) const { return pixels[static_cast<std::size_t>(y) * width + x]; }
        std::uint8_t& at(int x, int y) { return pixels[static_cast<std::size_t>(y) * width + x]; }
    };
    void to_yuv(std::span<const std::byte> rgba);

    std::uint32_t width_ = 0, height_ = 0;
    int mb_cols_ = 0, mb_rows_ = 0;
    int q_index_ = 24;
    Plane src_[3], recon_[3]; // Y, U, V
    bool have_last_ = false;
};

} // namespace hailstone
