#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include <imgui.h>

namespace hailstone::app {

struct ChatBubbleOptions;

inline constexpr std::size_t kChatBubbleRenderCandidates = 32;

struct ChatBubbleDrawCandidate {
    std::uint64_t sequence = 0;
    std::uint64_t speaker = 0;
    std::uint64_t received_ms = 0;
    std::string_view text;
    std::string_view name;
    std::string_view badge;
    std::uint32_t channel_color = 0xd4e7f6;
    std::optional<std::uint32_t> class_color;
    ImVec2 anchor;
    float distance = 0.0f;
    bool has_line_of_sight = true;
};

// Only the transient placement is rebuilt each frame. Text ranges and their metrics stay with their message.
class ChatBubbleRenderer {
public:
    void draw(ImDrawList& draw_list, const ChatBubbleOptions& options, std::span<const ChatBubbleDrawCandidate> candidates,
              ImVec4 viewport, ImVec2 mouse, std::uint64_t now_ms, float scale, bool allow_hover);
    bool toggle_at(ImVec2 point);
    void clear();

private:
    static constexpr std::size_t kMaxLines = 6;
    static constexpr std::size_t kMaxPlaced = 10;

    struct Line {
        std::size_t begin = 0;
        std::size_t end = 0;
        float width = 0.0f;
        float ellipsis_width = 0.0f;
    };

    struct TextLayout {
        std::uint64_t sequence = 0;
        std::uint64_t touched = 0;
        Line compact;
        Line name;
        Line badge;
        std::array<Line, kMaxLines> wrapped{};
        std::size_t line_count = 0;
        float label_width = 0.0f;
        float wrapped_width = 0.0f;
    };

    struct Metrics {
        ImFont* font = nullptr;
        float size = 0.0f;
        float label_size = 0.0f;
        float width = 0.0f;
        float scale = 1.0f;
        std::size_t max_lines = 0;
        bool names = false;
        bool badges = false;
        bool operator==(const Metrics&) const = default;
    };

    struct Box {
        float left = 0.0f;
        float top = 0.0f;
        float right = 0.0f;
        float bottom = 0.0f;

        [[nodiscard]] bool contains(ImVec2 point) const;
        [[nodiscard]] bool overlaps(const Box& other, float gap) const;
    };

    struct Placement {
        const ChatBubbleDrawCandidate* message = nullptr;
        const TextLayout* text = nullptr;
        Box box;
        float alpha = 1.0f;
        bool stacked = false;
        bool wrapped = false;
    };

    struct Hit {
        std::uint64_t sequence = 0;
        Box box;
    };

    Line fit_line(std::string_view text, std::size_t begin, std::size_t end, float size, float width,
                  bool more = false) const;
    TextLayout& measure(const ChatBubbleDrawCandidate& candidate);
    Box box_for(const ChatBubbleDrawCandidate& candidate, const TextLayout& layout, bool wrapped, float bottom,
                ImVec4 viewport) const;
    void paint(ImDrawList& draw_list, const ChatBubbleOptions& options, const Placement& placement) const;
    std::array<TextLayout, kChatBubbleRenderCandidates> text_cache_{};
    std::array<Hit, kMaxPlaced> hits_{};
    std::size_t hit_count_ = 0;
    std::uint64_t pinned_ = 0;
    std::uint64_t frame_ = 0;
    Metrics metrics_;
};

} // namespace hailstone::app
