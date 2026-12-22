#pragma once

// The display's side of a box's remote windows (docs/research/headless-boxes.md "Which windows are the box's"): what
// the box's stream brings (net/box_stream.h UiFrame, UiTexture, UiNames) kept for the display to draw: the last
// frame, ImGui's own textures' pixels (the fonts) and the names of the pictures, which the display loads itself
// (ui::UiTextures::resolve). Drawing it is the display's frame's (step 5's piece 3).

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "net/box_stream.h"
#include "ui/remote_frame.h"

namespace hailstone::app {

class BoxRemoteUi {
public:
    struct Texture {
        net::box::UiTextureFormat format = net::box::UiTextureFormat::Rgba32;
        std::uint32_t width = 0, height = 0;
        std::vector<std::byte> pixels; // rows of width texels
        std::uint64_t revision = 0;    // moves with every change: the display's copy of it is made again
    };

    // One of the stream's remote-window messages, in its order. A frame that cannot be read is dropped, and the next
    // request asks for a whole one; a texture message that does not fit its texture is dropped.
    void frame(const net::box::UiFrame& frame);
    void texture(const net::box::UiTexture& texture);
    void names(std::span<const net::box::UiName> names);

    // The last frame read (nullopt before one, and after reset).
    const std::optional<ui::RemoteFrame>& last() const { return last_; }
    const Texture* texture(std::uint32_t id) const;
    const std::map<std::uint32_t, Texture>& textures() const { return textures_; }
    // What a named id (ui/texture_names.h) names, null when not told.
    const std::string* name(std::uint64_t id) const;
    // The next frame to ask for: a change from the one held, or whole.
    net::box::UiFrameRequest request() const { return {decoder_.held()}; }
    std::uint64_t frames() const { return frames_; }
    std::uint64_t dropped() const { return dropped_; }
    // A new attach, or the box started again: nothing of it is held.
    void reset();

private:
    ui::RemoteFrameDecoder decoder_;
    std::optional<ui::RemoteFrame> last_;
    std::map<std::uint32_t, Texture> textures_;
    std::map<std::uint64_t, std::string> names_;
    std::uint64_t frames_ = 0, dropped_ = 0;
};

} // namespace hailstone::app
