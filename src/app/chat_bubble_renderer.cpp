#include "app/chat_bubble_renderer.h"
#include "ui/text_floor.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

#include "app/chat_bubbles_settings.h"

namespace hailstone::app {
namespace {

constexpr char kEllipsis[] = "\xE2\x80\xA6";

ImU32 color(std::uint32_t rgb, float alpha) {
    const auto opacity = static_cast<unsigned int>(std::lround(std::clamp(alpha, 0.0f, 1.0f) * 255.0f));
    return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, opacity);
}

bool blank(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

std::size_t next_character(std::string_view text, std::size_t offset) {
    // ImGui's wrapping normally consumes at least one codepoint. Very narrow rows still need to make progress.
    ++offset;
    while (offset < text.size() && (static_cast<unsigned char>(text[offset]) & 0xc0) == 0x80) ++offset;
    return offset;
}

float opacity_at(const ChatBubbleDrawCandidate& candidate, const ChatBubbleOptions& options, std::uint64_t time) {
    const auto age = time >= candidate.received_ms ? time - candidate.received_ms : 0;
    const auto duration = static_cast<std::uint64_t>(options.duration) * 1000;
    if (age < duration) return 1.0f;
    if (options.fade <= 0.0f) return 0.0f;
    return std::max(0.0f, 1.0f - static_cast<float>(age - duration) / (options.fade * 1000.0f));
}

} // namespace

bool ChatBubbleRenderer::Box::contains(ImVec2 point) const {
    return point.x >= left && point.x <= right && point.y >= top && point.y <= bottom;
}

bool ChatBubbleRenderer::Box::overlaps(const Box& other, float gap) const {
    return left < other.right + gap && right + gap > other.left && top < other.bottom + gap && bottom + gap > other.top;
}

ChatBubbleRenderer::Line ChatBubbleRenderer::fit_line(std::string_view text, std::size_t begin, std::size_t end,
                                                       float size, float width, bool more) const {
    while (end > begin && blank(text[end - 1])) --end;
    if (begin == end) return {begin, end};
    const char* start = text.data() + begin;
    const float natural = metrics_.font->CalcTextSizeA(size, FLT_MAX, 0.0f, start, text.data() + end).x;
    if (!more && natural <= width) return {begin, end, natural};
    const float ellipsis = metrics_.font->CalcTextSizeA(size, FLT_MAX, 0.0f, kEllipsis).x;
    const float available = width - ellipsis;
    if (available <= 0.0f) return {begin, begin, ellipsis, ellipsis};
    const char* remainder = start;
    metrics_.font->CalcTextSizeA(size, available, 0.0f, start, text.data() + end, &remainder);
    auto fitted = static_cast<std::size_t>(remainder - text.data());
    while (fitted > begin && blank(text[fitted - 1])) --fitted;
    const float fitted_width = metrics_.font->CalcTextSizeA(size, FLT_MAX, 0.0f, start, text.data() + fitted).x;
    return {begin, fitted, fitted_width + ellipsis, ellipsis};
}

ChatBubbleRenderer::TextLayout& ChatBubbleRenderer::measure(const ChatBubbleDrawCandidate& candidate) {
    const auto existing = std::find_if(text_cache_.begin(), text_cache_.end(), [&](const TextLayout& cached) {
        return cached.sequence == candidate.sequence;
    });
    if (existing != text_cache_.end()) {
        existing->touched = frame_;
        return *existing;
    }
    // At most one layout per candidate is touched by this draw. Never evict one held by a placement.
    auto& result = *std::min_element(text_cache_.begin(), text_cache_.end(), [](const TextLayout& a, const TextLayout& b) {
        return a.touched < b.touched;
    });
    result = {};
    result.sequence = candidate.sequence;
    result.touched = frame_;
    const float content = metrics_.width - 20.0f * metrics_.scale;
    const float badge_pad = 8.0f * metrics_.scale;
    const float badge_gap = 6.0f * metrics_.scale;
    if (metrics_.badges && !candidate.badge.empty()) {
        const float available = metrics_.names && !candidate.name.empty() ? content * 0.5f : content;
        result.badge = fit_line(candidate.badge, 0, candidate.badge.size(), metrics_.label_size, available - badge_pad);
        result.label_width = result.badge.width + badge_pad;
    }
    if (metrics_.names && !candidate.name.empty()) {
        const float gap = result.label_width > 0.0f ? badge_gap : 0.0f;
        result.name = fit_line(candidate.name, 0, candidate.name.size(), metrics_.label_size, content - result.label_width - gap);
        result.label_width += result.name.width + gap;
    }

    const auto speech = candidate.text;
    const auto line_break = speech.find_first_of("\r\n");
    const auto first_end = std::min(line_break, speech.size());
    result.compact = fit_line(speech, 0, first_end, metrics_.size, content, first_end != speech.size());
    const char* const data = speech.data();
    for (std::size_t at = 0; at < speech.size() && result.line_count < metrics_.max_lines;) {
        while (at < speech.size() && blank(speech[at])) ++at;
        if (at == speech.size()) break;
        const char* const word_end = metrics_.font->CalcWordWrapPosition(metrics_.size, data + at, data + speech.size(), content);
        auto line_end = static_cast<std::size_t>(word_end - data);
        line_end = std::min(line_end, speech.find_first_of("\r\n", at));
        if (line_end == at) line_end = next_character(speech, at);
        auto next = line_end;
        while (next < speech.size() && blank(speech[next])) ++next;
        const bool last = result.line_count + 1 == metrics_.max_lines;
        auto& line = result.wrapped[result.line_count++];
        line = fit_line(speech, at, line_end, metrics_.size, content, last && next < speech.size());
        result.wrapped_width = std::max(result.wrapped_width, line.width);
        at = next;
    }
    return result;
}

ChatBubbleRenderer::Box ChatBubbleRenderer::box_for(const ChatBubbleDrawCandidate& candidate, const TextLayout& layout,
                                                    bool wrapped, float bottom, ImVec4 viewport) const {
    const float x_pad = 10.0f * metrics_.scale;
    const float y_pad = 7.0f * metrics_.scale;
    const float side_gap = 6.0f * metrics_.scale;
    const float line_width = wrapped ? layout.wrapped_width : layout.compact.width;
    const float width = std::min(metrics_.width, 2.0f * x_pad + std::max(line_width, layout.label_width));
    const float before_text = layout.label_width > 0.0f ? metrics_.label_size + 5.0f * metrics_.scale : 0.0f;
    const auto lines = static_cast<float>(wrapped ? std::max<std::size_t>(1, layout.line_count) : 1);
    const float height = 2.0f * y_pad + lines * metrics_.size * 1.28f + before_text;
    const float half = viewport.z * 0.5f;
    const float nudge = viewport.z <= 480.0f ? std::copysign(viewport.z * 0.085f, candidate.anchor.x - viewport.x - half) : 0.0f;
    const float left = std::clamp(candidate.anchor.x + nudge - width * 0.5f, viewport.x + side_gap,
                                  viewport.x + viewport.z - width - side_gap);
    return {left, bottom - height, left + width, bottom};
}

void ChatBubbleRenderer::paint(ImDrawList& draw_list, const ChatBubbleOptions& options, const Placement& placement) const {
    const auto& message = *placement.message;
    const auto& text = *placement.text;
    const Box& box = placement.box;
    const float scale = metrics_.scale;
    const float round = (options.preset == ChatBubbleOptions::Preset::Contrast ? 4.0f : 8.0f) * scale;
    const auto edge = options.preset == ChatBubbleOptions::Preset::Color ? message.channel_color : options.border;
    const auto background_color = color(options.background, static_cast<float>(options.opacity) * 0.01f * placement.alpha);
    const auto edge_color = color(edge, placement.alpha);
    const ImVec2 min(box.left, box.top), max(box.right, box.bottom);
    draw_list.AddRectFilled({min.x, min.y + 3.0f * scale}, {max.x, max.y + 3.0f * scale}, color(0, placement.alpha * 0.4f), round);
    draw_list.AddRectFilled(min, max, background_color, round);
    draw_list.AddRect(min, max, edge_color, round);
    if (options.tail && !placement.stacked) {
        const float x = std::clamp(message.anchor.x, box.left + std::min(11.0f * scale, (box.right - box.left) * 0.5f),
                                  box.right - std::min(11.0f * scale, (box.right - box.left) * 0.5f));
        const float y = box.bottom - scale;
        draw_list.AddTriangleFilled({x - 7.0f * scale, y}, {x + 7.0f * scale, y}, {x, y + 9.0f * scale}, edge_color);
        draw_list.AddTriangleFilled({x - 5.0f * scale, y}, {x + 5.0f * scale, y}, {x, y + 7.0f * scale}, background_color);
    }

    auto body = options.text_color;
    if (options.color_mode == ChatBubbleOptions::ColorMode::Channel) body = message.channel_color;
    auto speaker = message.channel_color;
    if (options.color_mode == ChatBubbleOptions::ColorMode::Class && message.class_color)
        body = speaker = *message.class_color;
    const auto draw_line = [&](const Line& line, std::string_view value, ImVec2 at, float size, ImU32 color_value) {
        if (line.begin < line.end) draw_list.AddText(metrics_.font, size, at, color_value, value.data() + line.begin, value.data() + line.end);
        if (line.ellipsis_width > 0.0f) {
            at.x += line.width - line.ellipsis_width;
            draw_list.AddText(metrics_.font, size, at, color_value, kEllipsis);
        }
    };
    const float x = box.left + 10.0f * scale;
    float y = box.top + 7.0f * scale;
    if (text.label_width > 0.0f) {
        const ImU32 caption_color = color(speaker, placement.alpha);
        draw_line(text.name, message.name, {x, y}, metrics_.label_size, caption_color);
        if (text.badge.width > 0.0f) {
            const float left = text.name.width > 0.0f ? x + text.name.width + 6.0f * scale : x;
            draw_list.AddRect({left, y - scale}, {left + text.badge.width + 8.0f * scale, y + metrics_.label_size + scale},
                              caption_color, 3.0f * scale);
            draw_line(text.badge, message.badge, {left + 4.0f * scale, y}, metrics_.label_size, caption_color);
        }
        y += metrics_.label_size + 5.0f * scale;
    }
    const ImU32 speech_color = color(body, placement.alpha);
    if (placement.wrapped) {
        for (std::size_t i = 0; i < text.line_count; ++i) {
            draw_line(text.wrapped[i], message.text, {x, y}, metrics_.size, speech_color);
            y += metrics_.size * 1.28f;
        }
    } else {
        draw_line(text.compact, message.text, {x, y}, metrics_.size, speech_color);
    }
}

void ChatBubbleRenderer::draw(ImDrawList& draw_list, const ChatBubbleOptions& options,
                              std::span<const ChatBubbleDrawCandidate> candidates, ImVec4 viewport, ImVec2 mouse,
                              std::uint64_t now_ms, float scale, bool allow_hover) {
    if (!options.enabled || candidates.empty() || !std::isfinite(scale) || scale <= 0.0f ||
        viewport.z < std::max(160.0f, 70.0f * scale) || viewport.w < std::max(95.0f, 40.0f * scale)) {
        hit_count_ = 0;
        pinned_ = 0;
        return;
    }
    std::array<const ChatBubbleDrawCandidate*, kChatBubbleRenderCandidates> eligible;
    std::size_t count = 0;
    for (const auto& candidate : candidates) {
        if (count == eligible.size()) break;
        if (!candidate.sequence || candidate.text.empty() || !std::isfinite(candidate.distance) || !std::isfinite(candidate.anchor.x) ||
            !std::isfinite(candidate.anchor.y) || candidate.distance > static_cast<float>(options.distance) ||
            (options.los && !candidate.has_line_of_sight) || opacity_at(candidate, options, now_ms) <= 0.0f) continue;
        eligible[count++] = &candidate;
    }
    if (count == 0) {
        hit_count_ = 0;
        pinned_ = 0;
        return;
    }
    const auto order_end = eligible.begin() + static_cast<std::ptrdiff_t>(count);
    std::sort(eligible.begin(), order_end, [](const auto* a, const auto* b) {
        if (a->distance != b->distance) return a->distance < b->distance;
        return a->sequence > b->sequence;
    });

    ImFont* font = ImGui::GetFont();
    const auto width = std::min(static_cast<float>(options.width) * scale, viewport.z * (viewport.z <= 480.0f ? 0.44f : 0.64f));
    const auto lines = static_cast<std::size_t>(std::clamp(options.lines, 1, static_cast<int>(kMaxLines)));
    const float text_px = scale * ui::text_scale(); // the text's sizes follow the Font Size option too
    const Metrics next{font, static_cast<float>(options.size) * text_px, std::max(11.0f, static_cast<float>(options.size) * 0.84f) * text_px,
                       width, scale, lines, options.show_name, options.show_badge};
    if (!(metrics_ == next)) {
        text_cache_ = {};
        metrics_ = next;
    }
    ++frame_;
    const auto max_placed = std::min(kMaxPlaced, static_cast<std::size_t>(options.limit));
    const float gap = 8.0f * scale;
    const float top = viewport.y + gap;
    std::array<Placement, kMaxPlaced> placed;
    std::size_t placed_count = 0;
    for (std::size_t i = 0; i < count && placed_count < max_placed; ++i) {
        const auto& message = *eligible[i];
        const auto placed_end = placed.begin() + static_cast<std::ptrdiff_t>(placed_count);
        const auto previous = std::find_if(placed.begin(), placed_end, [&](const Placement& box) {
            return box.message->speaker == message.speaker;
        });
        const bool stacking = previous != placed_end;
        if (stacking && (options.stack == ChatBubbleOptions::Stack::Replace ||
                         std::any_of(previous + 1, placed_end, [&](const Placement& box) { return box.message->speaker == message.speaker; }))) continue;

        const auto& text = measure(message);
        const bool wrapped = options.long_mode == ChatBubbleOptions::LongMode::Wrap;
        const float bottom = stacking ? previous->box.top - gap : message.anchor.y - static_cast<float>(options.offset) * scale;
        auto box = box_for(message, text, wrapped, bottom, viewport);
        // First move apart, then drop the lower-priority speaker when there is no room.
        for (;;) {
            float new_bottom = box.bottom;
            for (auto shown = placed.begin(); shown != placed_end; ++shown)
                if (box.overlaps(shown->box, gap)) new_bottom = std::min(new_bottom, shown->box.top - gap);
            if (new_bottom == box.bottom || box.top < top) break;
            if (options.overlap == ChatBubbleOptions::Overlap::Hide && !stacking) {
                box.top = top - 1.0f;
                break;
            }
            box.top -= box.bottom - new_bottom;
            box.bottom = new_bottom;
        }
        if (box.top < top || box.bottom > viewport.y + viewport.w) continue;
        placed[placed_count++] = {&message, &text, box, opacity_at(message, options, now_ms), stacking, wrapped};
    }

    std::uint64_t picked = pinned_;
    if (!picked && allow_hover)
        for (std::size_t i = hit_count_; i > 0; --i)
            if (hits_[i - 1].box.contains(mouse)) { picked = hits_[i - 1].sequence; break; }
    hit_count_ = 0;
    Placement* expanded = nullptr;
    draw_list.PushClipRect({viewport.x, viewport.y}, {viewport.x + viewport.z, viewport.y + viewport.w}, true);
    for (std::size_t i = 0; i < placed_count; ++i) {
        auto& item = placed[i];
        const bool expandable = options.long_mode == ChatBubbleOptions::LongMode::Expand && item.text->compact.ellipsis_width > 0.0f;
        if (expandable && !expanded && (picked == item.message->sequence || (!picked && allow_hover && item.box.contains(mouse)))) {
            auto box = box_for(*item.message, *item.text, true, item.box.bottom, viewport);
            if (box.top < top) {
                box.bottom += top - box.top;
                box.top = top;
            }
            if (box.bottom <= viewport.y + viewport.w) {
                item.box = box;
                item.wrapped = true;
                expanded = &item;
                continue;
            }
        }
        paint(draw_list, options, item);
        if (expandable) hits_[hit_count_++] = {item.message->sequence, item.box};
    }
    if (expanded) {
        paint(draw_list, options, *expanded);
        hits_[hit_count_++] = {expanded->message->sequence, expanded->box};
    }
    if (pinned_ && (!expanded || expanded->message->sequence != pinned_)) pinned_ = 0;
    draw_list.PopClipRect();
}

bool ChatBubbleRenderer::toggle_at(ImVec2 point) {
    for (std::size_t i = hit_count_; i > 0; --i) {
        if (!hits_[i - 1].box.contains(point)) continue;
        const auto sequence = hits_[i - 1].sequence;
        pinned_ = pinned_ == sequence ? 0 : sequence;
        return true;
    }
    pinned_ = 0;
    return false;
}

void ChatBubbleRenderer::clear() {
    hit_count_ = 0;
    pinned_ = 0;
    frame_ = 0;
    text_cache_ = {};
}

} // namespace hailstone::app
