#include "game/nameplate_canvas.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <map>
#include <utility>

namespace hailstone::game {
namespace {
bool number(double n, double lo, double hi) { return std::isfinite(n) && n >= lo && n <= hi; }
bool text(std::string_view s, std::size_t limit) {
    return s.size() <= limit && std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}
bool bounds(const CanvasBounds &b) {
    return number(b.x, -8192, 8192) && number(b.y, -8192, 8192) && number(b.w, 0.01, 4096) && number(b.h, 0.01, 4096);
}
bool valid_frame(const NameplateCanvasFrame &f) {
    return f.candidates.size() <= kCanvasMaxCandidates && number(f.viewport.x, -65536, 65536) &&
           number(f.viewport.y, -65536, 65536) && number(f.viewport.w, 1, 65536) && number(f.viewport.h, 1, 65536) &&
           number(f.now_ms, 0, 9e15) && number(f.dt_ms, 0, 60000) && number(f.font_size, 4, 256) && f.font >= 0 &&
           f.font <= 6 && std::all_of(f.candidates.begin(), f.candidates.end(), [](const auto &c) {
               return c.spawn.id != 0 && number(c.x, -65536, 65536) && number(c.y, -65536, 65536) &&
                      number(c.depth, 0.001, 1e9) && number(c.native_scale, 0.01, 16);
           });
}

std::size_t token_index(std::string_view token, std::string_view frame_prefix,
                        const std::vector<NameplateCanvasCandidate>& candidates) {
    if (token.size() > 128 || !token.starts_with(frame_prefix)) return candidates.size();
    std::size_t index = 0;
    const auto* const end = token.data() + token.size();
    const auto result = std::from_chars(token.data() + frame_prefix.size(), end, index);
    // A parsed number is not enough: the exact current token has no extra characters or leading zeroes.
    if (result.ec != std::errc{} || result.ptr != end || index >= candidates.size() || candidates[index].token != token)
        return candidates.size();
    return index;
}
} // namespace

bool valid_canvas_command(const CanvasCommand &c) {
    const float coordinates[] = {c.x, c.y, c.x0, c.y0, c.x1, c.y1, c.x2, c.y2};
    if (!std::all_of(std::begin(coordinates), std::end(coordinates), [](float n) { return number(n, -8192, 8192); }) ||
        !number(c.alpha, 0, 1) || !number(c.alpha2, 0, 1) || c.color > 0xffffff || c.color2 > 0xffffff ||
        !number(c.radius, 0, 4096) || !number(c.rounding, 0, 2048) || !number(c.thickness, 0.01, 64) ||
        !number(c.size, 4, 256) || c.font < 0 || c.font > 6 || c.segments < 3 || c.segments > 128 ||
        !text(c.text, kCanvasMaxTextBytes))
        return false;
    switch (c.kind) {
    case CanvasCommandKind::Rect:
    case CanvasCommandKind::RectFilled:
    case CanvasCommandKind::Gradient:
        return c.x1 >= c.x0 && c.y1 >= c.y0;
    case CanvasCommandKind::Line:
    case CanvasCommandKind::Circle:
    case CanvasCommandKind::CircleFilled:
    case CanvasCommandKind::Triangle:
    case CanvasCommandKind::TriangleFilled:
    case CanvasCommandKind::Text:
        return true;
    case CanvasCommandKind::Image:
        return c.texture != 0 && c.x1 >= c.x0 && c.y1 >= c.y0 && number(c.u0, 0, 1) && number(c.v0, 0, 1) &&
               number(c.u1, 0, 1) && number(c.v1, 0, 1) && c.u1 >= c.u0 && c.v1 >= c.v0;
    }
    return false;
}
bool valid_canvas_model(const NameplateCanvasModel &m) {
    if (m.overlay && (m.clickable || m.hide || m.through_walls)) return false;
    const auto commands = m.drawing_commands();
    return text(m.token, 128) && !m.token.empty() && (m.hide || bounds(m.bounds)) && number(m.offset_x, -4096, 4096) &&
           number(m.offset_y, -4096, 4096) && commands.size() <= kCanvasMaxCommands &&
           (m.hide || !commands.empty()) && std::all_of(commands.begin(), commands.end(), valid_canvas_command);
}
std::size_t canvas_command_vertices(const CanvasCommand &c) {
    switch (c.kind) {
    case CanvasCommandKind::Rect:
        return c.rounding > 0 ? 512 : 24;
    case CanvasCommandKind::RectFilled:
    case CanvasCommandKind::Gradient:
        return c.rounding > 0 ? 256 : 4;
    case CanvasCommandKind::Line:
        return 12;
    case CanvasCommandKind::Circle:
    case CanvasCommandKind::CircleFilled:
        return 4 * (static_cast<std::size_t>(std::clamp(c.segments, 3, 128)) + 1);
    case CanvasCommandKind::Triangle:
        return 36;
    case CanvasCommandKind::TriangleFilled:
        return 12;
    case CanvasCommandKind::Text:
        return 4 * (c.text.size() + 1);
    case CanvasCommandKind::Image:
        return 4;
    }
    return kCanvasMaxFrameVertices + 1;
}
std::size_t canvas_model_vertices(const NameplateCanvasModel &m) {
    std::size_t count = 0;
    for (const auto &c : m.drawing_commands()) {
        const auto cost = canvas_command_vertices(c);
        if (cost > kCanvasMaxFrameVertices - count)
            return kCanvasMaxFrameVertices + 1;
        count += cost;
    }
    return count;
}

namespace {
struct CanvasBudget {
    std::size_t commands = 0, vertices = 0;
    bool admit(const NameplateCanvasModel& model, bool reserve_target = false) {
        const auto cost = canvas_model_vertices(model);
        const auto count = model.drawing_commands().size();
        const auto vertex_limit = kCanvasMaxFrameVertices - (reserve_target ? kCanvasMaxModelVertices : 0);
        const auto command_limit = kCanvasMaxFrameCommands - (reserve_target ? kCanvasMaxCommands : 0);
        if (cost > kCanvasMaxModelVertices || vertices + cost > vertex_limit || commands + count > command_limit)
            return false;
        vertices += cost;
        commands += count;
        return true;
    }
};
} // namespace

struct NameplateCanvasRegistry::Impl {
    struct Entry {
        std::string tag;
        Callback callback;
        std::function<bool()> valid;
        bool fallback;
    };
    std::map<NameplateCanvasOwner, std::shared_ptr<Entry>> entries;
    NameplateCanvasOwner next = 1;
    std::uint64_t serial = 0;
    std::vector<NameplateCanvasSubmission>* active_output = nullptr;
    std::vector<NameplateCanvasSubmission> overlays;
    Measure measure;
    Icon icon;
    std::shared_ptr<void> lifetime = std::make_shared<int>(0);
};
NameplateCanvasRegistry::NameplateCanvasRegistry() : impl_(std::make_unique<Impl>()) {}
NameplateCanvasRegistry::~NameplateCanvasRegistry() = default;
NameplateCanvasOwner NameplateCanvasRegistry::add(std::string tag, Callback callback, std::function<bool()> valid, bool fallback) {
    if (!text(tag, 256) || tag.empty() || !callback || impl_->next == 0)
        return 0;
    // Re-registering an owner's named service retires its old callback and cached hit identity.
    for (auto it = impl_->entries.begin(); it != impl_->entries.end();) {
        if (it->second->tag == tag)
            it = impl_->entries.erase(it);
        else
            ++it;
    }
    if (impl_->entries.size() >= kCanvasMaxOwners)
        return 0;
    const auto owner = impl_->next++;
    impl_->entries.emplace(
        owner, std::make_shared<Impl::Entry>(Impl::Entry{std::move(tag), std::move(callback), std::move(valid), fallback}));
    return owner;
}
void NameplateCanvasRegistry::remove(NameplateCanvasOwner owner) { impl_->entries.erase(owner); }
void NameplateCanvasRegistry::clear() { impl_->entries.clear(); }
bool NameplateCanvasRegistry::empty() const {
    std::array<NameplateCanvasOwner, kCanvasMaxOwners> owners;
    std::size_t count = 0;
    for (const auto &[id, entry] : impl_->entries) {
        (void)entry;
        owners[count++] = id;
    }
    // A validity callback can edit the registrations. Iterate the captured ids, not map iterators.
    const auto snapshot = std::span(owners).first(count);
    return std::none_of(snapshot.begin(), snapshot.end(), [&](const auto id) { return owner_valid(id); });
}
bool NameplateCanvasRegistry::owner_valid(NameplateCanvasOwner owner) const {
    const auto found = impl_->entries.find(owner);
    if (found == impl_->entries.end())
        return false;
    const auto entry = found->second;
    try {
        const bool valid = !entry->valid || entry->valid();
        const auto current = impl_->entries.find(owner);
        return valid && current != impl_->entries.end() && current->second == entry;
    } catch (...) {
        return false;
    }
}
std::vector<NameplateCanvasSubmission> NameplateCanvasRegistry::frame(NameplateCanvasFrame &frame) {
    std::vector<NameplateCanvasSubmission> out;
    this->frame(frame, out);
    return out;
}
void NameplateCanvasRegistry::frame(NameplateCanvasFrame& frame, std::vector<NameplateCanvasSubmission>& out) {
    if (impl_->active_output == &out) return;
    out.clear();
    if (impl_->active_output) return;
    frame.already_claimed.reset();
    if (!valid_frame(frame) || impl_->serial == UINT64_MAX) return;
    struct Guard {
        Impl& impl;
        ~Guard() { impl.overlays.clear(); impl.active_output = nullptr; }
    } guard{*impl_};
    impl_->active_output = &out;
    frame.serial = ++impl_->serial;
    // Both integers fit as decimal text in this buffer. Reuse the prefix across candidates.
    std::array<char, 64> token_buffer;
    constexpr std::string_view start = "frame:";
    auto* const end = token_buffer.data() + token_buffer.size();
    auto* const serial_end = std::to_chars(std::copy(start.begin(), start.end(), token_buffer.data()), end, frame.serial).ptr;
    // Cannot happen (see above); the check keeps GCC from flagging the write past the buffer.
    if (serial_end == end) return;
    *serial_end = ':';
    auto* const suffix = serial_end + 1;
    const std::string_view prefix(token_buffer.data(), static_cast<std::size_t>(suffix - token_buffer.data()));
    const auto candidate_count = frame.candidates.size();
    for (std::size_t i = 0; i < candidate_count; ++i) {
        const auto chars = std::to_chars(suffix, end, i);
        frame.candidates[i].token.assign(token_buffer.data(), chars.ptr);
    }
    std::array<std::pair<NameplateCanvasOwner, std::shared_ptr<Impl::Entry>>, kCanvasMaxOwners> owners;
    std::size_t owner_count = 0;
    for (const bool fallback : {false, true})
        for (const auto& [id, entry] : impl_->entries)
            if (entry->fallback == fallback) owners[owner_count++] = {id, entry};
    std::bitset<kCanvasMaxCandidates> claimed, decorated, hidden;
    std::array<std::size_t, kCanvasMaxCandidates> indexes;
    CanvasBudget budget, pending_budget;
    const auto target =
        std::find_if(frame.candidates.begin(), frame.candidates.end(), [](const auto &c) { return c.context.target; });
    const std::optional<std::size_t> target_index =
        target == frame.candidates.end()
            ? std::nullopt
            : std::optional<std::size_t>(static_cast<std::size_t>(target - frame.candidates.begin()));
    for (const auto &[owner, entry] : std::span(owners).first(owner_count)) {
        if (!owner_valid(owner))
            continue;
        if (entry->fallback && claimed.count() == candidate_count) continue;
        std::optional<std::vector<NameplateCanvasModel>> result;
        try {
            struct ClaimsScope {
                std::bitset<kCanvasMaxCandidates>& visible;
                ~ClaimsScope() { visible.reset(); }
            } claims_scope{frame.already_claimed};
            if (entry->fallback) frame.already_claimed = claimed;
            result = entry->callback(frame);
        } catch (...) {
            remove(owner);
            continue;
        }
        if (!owner_valid(owner) || !result || result->size() > kCanvasMaxCandidates ||
            frame.candidates.size() != candidate_count)
            continue;
        std::bitset<kCanvasMaxCandidates> own_claims;
        bool valid = true;
        for (std::size_t i = 0; i < result->size(); ++i) {
            const auto& model = (*result)[i];
            const auto candidate = token_index(model.token, prefix, frame.candidates);
            if (!valid_canvas_model(model) || candidate == candidate_count || own_claims.test(candidate)) {
                valid = false;
                break;
            }
            own_claims.set(candidate);
            indexes[i] = candidate;
        }
        if (!valid)
            continue;
        // Give the target first claim without sorting models or changing each group's submission order.
        for (const bool targets : {true, false}) {
            for (std::size_t i = 0; i < result->size(); ++i) {
                const auto index = indexes[i];
                auto& model = (*result)[i];
                auto& claims = model.overlay ? decorated : claimed;
                if (frame.candidates[index].context.target != targets || claims.test(index)) continue;
                const bool reserve_target = target_index && !claims.test(*target_index) && index != *target_index;
                if (!(model.overlay ? pending_budget : budget).admit(model, reserve_target)) continue;
                claims.set(index);
                if (model.hide) hidden.set(index);
                auto& destination = model.overlay ? impl_->overlays : out;
                destination.push_back({owner, frame.serial, index, std::move(model)});
            }
        }
    }
    // A later callback can retire a provider. Its caption must neither hide a live
    // decoration nor consume its budget. Recount only when a caption was removed.
    const auto retired = [&](const auto& submission) { return !owner_valid(submission.owner); };
    std::erase_if(impl_->overlays, retired);
    if (std::erase_if(out, retired)) {
        budget = {};
        hidden.reset();
        for (const auto& caption : out) {
            budget.admit(caption.model);
            if (caption.model.hide) hidden.set(caption.candidate_index);
        }
    }
    // Even the last fallback caption has priority over a decoration. Bound the pending list above,
    // then spend only the remaining frame budget on visible overlays, target first.
    for (const bool targets : {true, false}) {
        for (auto& overlay : impl_->overlays) {
            const auto index = overlay.candidate_index;
            if ((target_index == index) == targets && !hidden.test(index) && budget.admit(overlay.model))
                out.push_back(std::move(overlay));
        }
    }
}
void NameplateCanvasRegistry::set_measure(Measure measure) { impl_->measure = std::move(measure); }
std::optional<CanvasTextMetrics> NameplateCanvasRegistry::measure(std::string_view value, float size, int font) const {
    if (!impl_->measure || !text(value, kCanvasMaxTextBytes) || !number(size, 4, 256) || font < 0 || font > 6)
        return std::nullopt;
    try {
        auto m = impl_->measure(value, size, font);
        if (!m)
            return std::nullopt;
        const float values[] = {m->width, m->height, m->ink_x0, m->ink_y0, m->ink_x1, m->ink_y1};
        if (!std::all_of(std::begin(values), std::end(values), [](float n) { return number(n, -65536, 65536); }) ||
            m->width < 0 || m->height < 0)
            return std::nullopt;
        return m;
    } catch (...) {
        return std::nullopt;
    }
}
void NameplateCanvasRegistry::set_icon(Icon icon) { impl_->icon = std::move(icon); }
std::optional<CanvasImage> NameplateCanvasRegistry::icon(std::uint32_t id) const {
    if (!impl_->icon || id > 65535)
        return std::nullopt;
    try {
        auto image = impl_->icon(id);
        if (!image || !image->texture || !number(image->u0, 0, 1) || !number(image->v0, 0, 1) ||
            !number(image->u1, 0, 1) || !number(image->v1, 0, 1) || image->u1 < image->u0 || image->v1 < image->v0)
            return std::nullopt;
        return image;
    } catch (...) {
        return std::nullopt;
    }
}
std::weak_ptr<void> NameplateCanvasRegistry::lifetime() const { return impl_->lifetime; }
} // namespace hailstone::game
