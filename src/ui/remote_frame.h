#pragma once

// A headless box's windows as draw data the display draws (docs/research/headless-boxes.md "Which windows are the
// box's"). The box encodes each UI frame as netImgui's draw frame command (github.com/sammyfreg/netImgui, MIT; its
// packed structs go as they are, AGENTS.md's exception): every ImGui draw list a group, a group's vertices, indices
// and draws a change from the last frame's when the display holds that one. The display decodes it here with bounds
// checks of its own (netImgui's decompressor trusts its input), into ImGui's own vertices.
//
// This file and its .cpp are the only ones that touch netImgui (cmake/Dependencies.cmake builds its one file).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "net/box_stream.h"

namespace hailstone::ui {

// The box's side: one encoder per display it sends to, keeping the last frame encoded for the next one's change.
class RemoteFrameEncoder {
public:
    RemoteFrameEncoder() = default;
    ~RemoteFrameEncoder();
    RemoteFrameEncoder(const RemoteFrameEncoder&) = delete;
    RemoteFrameEncoder& operator=(const RemoteFrameEncoder&) = delete;

    // `data` (the current ImGui context's, after Render) as a UiFrame numbered `number`: a change from the last frame
    // encoded when `base` is that frame's number, else whole (base 0). Its windows: each draw list's ImGui window by
    // name, with its place (the current context's windows). A frame with nothing drawn is an empty command.
    net::box::UiFrame encode(const ImDrawData& data, std::uint64_t number, std::uint64_t base);
    // The last frame's number (0: none): what a display that holds it may be sent changes from.
    std::uint64_t last() const { return last_number_; }
    void reset();
    // Which of the box's windows (by ImGui window name) the display draws over its own, besides ImGui's popups, menus
    // and tooltips (UiWindow::top): the UI pack's own menus, which are plain windows.
    void set_top_windows(std::function<bool(std::string_view imgui_name)> top) { top_ = std::move(top); }

private:
    std::function<bool(std::string_view)> top_;
    void* last_ = nullptr; // netImgui's CmdDrawFrame, whole, in pointer form
    std::uint64_t last_number_ = 0;
};

// One draw of a group: its texture (a named id, ui/texture_names.h, or an ImGui texture's ImTextureData::UniqueID),
// its indices in the group's and its clip rectangle.
struct RemoteDraw {
    std::uint64_t texture = 0;
    std::uint32_t index_count = 0, vertex_offset = 0, index_offset = 0;
    float clip[4] = {};
};
// One ImGui draw list of the box's frame, as ImGui's vertices again (positions to a quarter of a pixel, UVs to
// 1/65535).
struct RemoteGroup {
    std::uint64_t id = 0;
    std::vector<ImDrawVert> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<RemoteDraw> draws;
};
struct RemoteFrame {
    std::uint64_t number = 0;
    float display[4] = {}; // the box's screen: left, top, right, bottom
    bool keyboard = false;  // the box's windows take the keys (net::box::UiFrame::keyboard)
    std::optional<net::box::UiCursor> cursor; // what the box's cursor holds, the display draws (net::box::UiFrame::cursor)
    std::vector<RemoteGroup> groups;
    std::vector<net::box::UiWindow> windows;
};

// The display's side: the frames of one box, each a change from the last decoded or whole.
class RemoteFrameDecoder {
public:
    // Limits on what a frame may hold (a box's are far smaller): more is refused as damaged.
    static constexpr std::size_t kMaxGroups = 4096;
    static constexpr std::size_t kMaxFrameBytes = std::size_t{64} << 20;

    // The frame decoded, or nullopt when it cannot be (damaged, or a change from a frame not held): the frame held
    // is then forgotten, and the next request asks for a whole one (held() 0).
    std::optional<RemoteFrame> decode(const net::box::UiFrame& frame);
    // The last frame decoded whole (its number; 0 none): what UiFrameRequest::have says.
    std::uint64_t held() const { return held_; }
    void reset();

private:
    // The last frame's groups as netImgui sent them, unpacked: what the next frame's changes apply to.
    struct RawGroup {
        std::uint64_t id = 0;
        std::uint8_t index_bytes = 2;
        float reference[2] = {};
        std::uint32_t vertex_count = 0, index_count = 0, draw_count = 0;
        std::vector<std::uint64_t> indices, vertices, draws; // 8-byte words, as netImgui's streams are
    };
    std::vector<RawGroup> last_;
    std::uint64_t held_ = 0;
};

} // namespace hailstone::ui
