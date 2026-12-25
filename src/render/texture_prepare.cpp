#include "render/texture_prepare.h"

#include <algorithm>
#include <bit>

#include "core/profile.h"

namespace hailstone::render {

bool texture_image_complete(const assets::Image& image) {
    std::uint32_t w = image.width, h = image.height;
    const auto full = static_cast<std::size_t>(std::bit_width(std::max(w, h)));
    if (!w || !h || image.mips.empty() || image.mips.size() > full) return false;
    switch (image.format) {
    case assets::PixelFormat::RGBA8:
    case assets::PixelFormat::BC1:
    case assets::PixelFormat::BC2:
    case assets::PixelFormat::BC3:
    case assets::PixelFormat::BC4:
    case assets::PixelFormat::BC5:
    case assets::PixelFormat::BC7: break;
    default: return false;
    }
    for (const auto& mip : image.mips) {
        if (mip.size() != assets::mip_size(image.format, w, h)) return false;
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    return true;
}

bool gpu_builds_mips(const assets::Image& image, TextureUse use) {
    auto pow2 = [](std::uint32_t v) { return v != 0 && (v & (v - 1)) == 0; };
    return use != TextureUse::Data && image.format == assets::PixelFormat::RGBA8 && image.mips.size() == 1 &&
           (image.width > 1 || image.height > 1) && pow2(image.width) && pow2(image.height) && assets::is_opaque(image);
}

std::optional<assets::Image> prepare_texture_image(const assets::Image& source, TextureUse use, bool gpu_mips) {
    if (use != TextureUse::Data && source.mips.size() == 1 && (source.width > 1 || source.height > 1)) {
        // A fully opaque power-of-two image: its chain is a plain average, which the GPU builds as the CPU would
        // (blitted on an sRGB view, in linear light), so it goes up as it is and the chain is never held in host
        // memory. Anything else (a colour key, coverage to keep, an odd size) gets the CPU's chain.
        if (gpu_mips && gpu_builds_mips(source, use)) return std::nullopt;
        const core::profile::Zone timed("mip levels");
        assets::Image converted = assets::to_rgba8(source);
        if (use == TextureUse::OpaqueColor) assets::make_opaque(converted);
        else assets::remove_color_key(converted);
        assets::build_color_mips(converted);
        return converted;
    }
    if (use == TextureUse::Color && source.mips.size() > 1 &&
        (source.format == assets::PixelFormat::BC2 || source.format == assets::PixelFormat::BC3 ||
         source.format == assets::PixelFormat::RGBA8)) {
        // A game DDS with alpha and its own mips: built again from level 0 when it is painted on a colour key, as
        // its stored mips carry the key into the edges. (A pack's BC7 has its key out already, in its .k variant.)
        const core::profile::Zone timed("mip levels");
        assets::Image level0 = source;
        level0.mips.resize(1);
        level0 = assets::to_rgba8(level0);
        if (assets::remove_color_key(level0)) {
            assets::build_color_mips(level0);
            return level0;
        }
    }
    return std::nullopt;
}

std::optional<assets::Image> prepare_immutable_texture_image(const assets::Image& source, TextureUse use,
                                                            bool bc_textures) {
    // The external protocol uses an UNORM image. Finish colour mips on the CPU before hashing/exporting, rather
    // than leaving an sRGB mip blit to the private renderer's image-creation path.
    if (auto prepared = prepare_texture_image(source, use, false)) return prepared;
    if (source.format != assets::PixelFormat::RGBA8 && !bc_textures) return assets::to_rgba8(source);
    return std::nullopt;
}

} // namespace hailstone::render
