#include "app/box_remote_ui.h"

#include <algorithm>

#include "core/log.h"

namespace hailstone::app {

void BoxRemoteUi::reset() {
    decoder_.reset();
    last_.reset();
    textures_.clear();
    names_.clear();
}

void BoxRemoteUi::frame(const net::box::UiFrame& frame) {
    auto decoded = decoder_.decode(frame);
    if (!decoded) {
        ++dropped_;
        log::debug("box UI: frame {} could not be read (a change from {}); asking for a whole one", frame.number,
                   frame.base);
        return;
    }
    last_ = std::move(decoded);
    ++frames_;
}

void BoxRemoteUi::texture(const net::box::UiTexture& t) {
    using Op = net::box::UiTextureOp;
    if (t.op == Op::Destroy) {
        textures_.erase(t.id);
        return;
    }
    if (t.op == Op::Create) {
        Texture& made = textures_[t.id];
        made.format = t.format;
        made.width = t.width;
        made.height = t.height;
        made.pixels.assign(std::size_t{t.width} * t.height * net::box::ui_texel_bytes(t.format), std::byte{0});
    }
    const auto found = textures_.find(t.id);
    // (parse_box_message checked the rectangle against the message's own size; it must be the texture's too)
    if (found == textures_.end() || found->second.width != t.width || found->second.height != t.height ||
        found->second.format != t.format)
        return;
    Texture& tex = found->second;
    const std::size_t texel = net::box::ui_texel_bytes(t.format);
    const std::size_t row = std::size_t{t.w} * texel;
    for (std::uint32_t y = 0; y < t.h; ++y) {
        const std::size_t to = ((std::size_t{t.y} + y) * tex.width + t.x) * texel;
        std::copy_n(t.pixels.begin() + static_cast<std::ptrdiff_t>(y * row), row,
                    tex.pixels.begin() + static_cast<std::ptrdiff_t>(to));
    }
    ++tex.revision;
}

void BoxRemoteUi::names(std::span<const net::box::UiName> names) {
    for (const auto& n : names) names_[n.id] = n.name;
}

const BoxRemoteUi::Texture* BoxRemoteUi::texture(std::uint32_t id) const {
    const auto found = textures_.find(id);
    return found == textures_.end() ? nullptr : &found->second;
}

const std::string* BoxRemoteUi::name(std::uint64_t id) const {
    const auto found = names_.find(id);
    return found == names_.end() ? nullptr : &found->second;
}

} // namespace hailstone::app
