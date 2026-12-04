#include "assets/blp/blp.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string_view>

#include "core/byte_io.h"

// Format: the community's BLP documentation (docs/formats/blp.md, THIRD_PARTY.md), checked against the files of a
// reference data folder. Knowledge only; no code is taken from anywhere.

namespace hailstone::assets {

namespace {

constexpr std::size_t kHeaderSize = 148;  // magic, type, 4 bytes of kind, size, 16 offsets, 16 sizes
constexpr std::size_t kPaletteSize = 1024; // 256 BGRA entries, after the header
constexpr std::uint32_t kMaxDimension = 16384;
constexpr std::size_t kMaxLevels = 16;

struct BlpError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

enum class Kind : std::uint8_t { Palette, Dxt1, Dxt3, Dxt5, Bgra };

struct Header {
    std::uint32_t type = 0;
    std::uint8_t encoding = 0, alpha_depth = 0, alpha_type = 0, has_mips = 0;
    std::uint32_t width = 0, height = 0;
    std::array<std::uint32_t, kMaxLevels> offsets{}, sizes{};
};

bool starts_with(std::span<const std::byte> data, std::string_view magic) {
    if (data.size() < magic.size()) return false;
    for (std::size_t i = 0; i < magic.size(); ++i)
        if (std::to_integer<char>(data[i]) != magic[i]) return false;
    return true;
}

Header read_header(std::span<const std::byte> data) {
    if (starts_with(data, "BLP0") || starts_with(data, "BLP1"))
        throw BlpError("BLP versions 0 and 1 are not supported (version 2 only)");
    if (!starts_with(data, "BLP2")) throw BlpError("not a BLP2 file");
    if (data.size() < kHeaderSize) throw BlpError("BLP2 header cut short");
    ByteReader r(data);
    r.skip(4);
    Header h;
    h.type = r.le<std::uint32_t>();
    h.encoding = r.le<std::uint8_t>();
    h.alpha_depth = r.le<std::uint8_t>();
    h.alpha_type = r.le<std::uint8_t>();
    h.has_mips = r.le<std::uint8_t>();
    h.width = r.le<std::uint32_t>();
    h.height = r.le<std::uint32_t>();
    for (auto& o : h.offsets) o = r.le<std::uint32_t>();
    for (auto& s : h.sizes) s = r.le<std::uint32_t>();
    return h;
}

// The kind of texels a header describes. The DXT kind is the alpha type's (0 DXT1, 1 DXT3, 7 DXT5), whatever the
// alpha depth: a reference data folder has DXT5 files of alpha depth 0 and DXT3 files of depth 4, and every one's level
// sizes fit its alpha type.
Kind kind_of(const Header& h) {
    if (h.type == 0) throw BlpError("a JPEG BLP (type 0), which is not supported");
    if (h.type != 1) throw BlpError("BLP2 type " + std::to_string(h.type) + " is not defined");
    switch (h.encoding) {
    case 1:
        if (h.alpha_depth != 0 && h.alpha_depth != 1 && h.alpha_depth != 4 && h.alpha_depth != 8)
            throw BlpError("palettized with alpha depth " + std::to_string(h.alpha_depth) + ", which is not defined");
        return Kind::Palette;
    case 2:
        if (h.alpha_type == 0) return Kind::Dxt1;
        if (h.alpha_type == 1) return Kind::Dxt3;
        if (h.alpha_type == 7) return Kind::Dxt5;
        throw BlpError("DXT with alpha type " + std::to_string(h.alpha_type) + ", which is not defined");
    case 3: return Kind::Bgra;
    default: throw BlpError("encoding " + std::to_string(h.encoding) + " is not defined");
    }
}

const char* kind_name(Kind k) {
    switch (k) {
    case Kind::Palette: return "palettized";
    case Kind::Dxt1: return "DXT1";
    case Kind::Dxt3: return "DXT3";
    case Kind::Dxt5: return "DXT5";
    case Kind::Bgra: return "BGRA";
    }
    return "?";
}

std::uint32_t level_dim(std::uint32_t d, std::size_t level) { return std::max<std::uint32_t>(1, d >> level); }

// The bytes a level of `kind` and these dimensions takes as stored.
std::size_t level_bytes(Kind kind, std::uint8_t alpha_depth, std::uint32_t w, std::uint32_t h) {
    const std::size_t texels = std::size_t{w} * h;
    switch (kind) {
    case Kind::Palette: return texels + (texels * alpha_depth + 7) / 8;
    case Kind::Dxt1: return mip_size(PixelFormat::BC1, w, h);
    case Kind::Dxt3: return mip_size(PixelFormat::BC2, w, h);
    case Kind::Dxt5: return mip_size(PixelFormat::BC3, w, h);
    case Kind::Bgra: return texels * 4;
    }
    return 0;
}

// How many levels are stored: the first only without the mip flag (any non-zero value: 1, 2 and 17 occur), else
// every level down to 1x1 whose offset and size are set, lie inside the file and hold the level's bytes. A level
// past that ends the chain; the levels before it are kept.
std::size_t stored_levels(const Header& h, Kind kind, std::size_t file_size) {
    std::size_t full = 1;
    for (std::uint32_t w = h.width, ht = h.height; w > 1 || ht > 1; w = std::max(1u, w / 2), ht = std::max(1u, ht / 2))
        ++full;
    const std::size_t wanted = h.has_mips ? std::min(full, kMaxLevels) : 1;
    std::size_t n = 0;
    for (; n < wanted; ++n) {
        const std::uint64_t offset = h.offsets[n], size = h.sizes[n];
        if (offset == 0 || size == 0 || offset + size > file_size) break;
        if (size < level_bytes(kind, h.alpha_depth, level_dim(h.width, n), level_dim(h.height, n))) break;
    }
    return n;
}

std::vector<std::byte> palette_level(std::span<const std::byte> data, std::span<const std::byte> palette,
                                     std::uint8_t alpha_depth, std::uint32_t w, std::uint32_t h) {
    const std::size_t texels = std::size_t{w} * h;
    const auto indices = data.first(texels);
    const auto alpha = data.subspan(texels);
    std::vector<std::byte> out(texels * 4);
    for (std::size_t p = 0; p < texels; ++p) {
        const std::size_t i = std::to_integer<std::size_t>(indices[p]) * 4;
        out[p * 4 + 0] = palette[i + 2]; // stored B, G, R, (unused)
        out[p * 4 + 1] = palette[i + 1];
        out[p * 4 + 2] = palette[i + 0];
        std::uint8_t a = 255;
        switch (alpha_depth) {
        case 1: a = ((std::to_integer<unsigned>(alpha[p / 8]) >> (p % 8)) & 1) ? 255 : 0; break; // lowest bit first
        case 4: a = static_cast<std::uint8_t>(((std::to_integer<unsigned>(alpha[p / 2]) >> ((p % 2) * 4)) & 0xF) * 17);
            break; // low nibble first
        case 8: a = std::to_integer<std::uint8_t>(alpha[p]); break;
        default: break;
        }
        out[p * 4 + 3] = std::byte{a};
    }
    return out;
}

std::vector<std::byte> bgra_level(std::span<const std::byte> data, std::uint8_t alpha_depth, std::uint32_t w,
                                  std::uint32_t h) {
    const std::size_t texels = std::size_t{w} * h;
    std::vector<std::byte> out(texels * 4);
    for (std::size_t p = 0; p < texels; ++p) {
        out[p * 4 + 0] = data[p * 4 + 2];
        out[p * 4 + 1] = data[p * 4 + 1];
        out[p * 4 + 2] = data[p * 4 + 0];
        // Alpha depth 0: opaque, as a palettized file of depth 0 is. A reference data folder's three BGRA files have
        // depths 1, 8 and 136 (their stored alpha is kept); none has 0 to check this against (docs/unknowns.md).
        out[p * 4 + 3] = alpha_depth == 0 ? std::byte{255} : data[p * 4 + 3];
    }
    return out;
}

std::optional<Image> decode_for_hook(std::span<const std::byte> data, const TextureOptions&, std::string* error) {
    return decode_blp(data, error);
}

} // namespace

bool is_blp(std::span<const std::byte> data) {
    return starts_with(data, "BLP2") || starts_with(data, "BLP1") || starts_with(data, "BLP0");
}

std::optional<Image> decode_blp(std::span<const std::byte> data, std::string* error) {
    try {
        const Header h = read_header(data);
        const Kind kind = kind_of(h);
        if (h.width == 0 || h.height == 0 || h.width > kMaxDimension || h.height > kMaxDimension)
            throw BlpError("dimensions out of range");
        const std::size_t levels = stored_levels(h, kind, data.size());
        if (levels == 0) throw BlpError("level 0 is missing, cut short or past the end of the file");
        if (kind == Kind::Palette && data.size() < kHeaderSize + kPaletteSize) throw BlpError("palette cut short");

        Image img;
        img.width = h.width;
        img.height = h.height;
        img.format = kind == Kind::Dxt1   ? PixelFormat::BC1
                     : kind == Kind::Dxt3 ? PixelFormat::BC2
                     : kind == Kind::Dxt5 ? PixelFormat::BC3
                                          : PixelFormat::RGBA8;
        const auto palette = data.subspan(kHeaderSize, kind == Kind::Palette ? kPaletteSize : 0);
        for (std::size_t l = 0; l < levels; ++l) {
            const std::uint32_t w = level_dim(h.width, l), ht = level_dim(h.height, l);
            const auto stored = data.subspan(h.offsets[l], level_bytes(kind, h.alpha_depth, w, ht));
            switch (kind) {
            case Kind::Palette: img.mips.push_back(palette_level(stored, palette, h.alpha_depth, w, ht)); break;
            case Kind::Bgra: img.mips.push_back(bgra_level(stored, h.alpha_depth, w, ht)); break;
            default: img.mips.emplace_back(stored.begin(), stored.end()); break;
            }
        }
        return img;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
    }
    return std::nullopt;
}

std::string describe_blp(std::span<const std::byte> data) {
    try {
        const Header h = read_header(data);
        const Kind kind = kind_of(h);
        std::string s = std::string("BLP2 ") + kind_name(kind);
        if (kind == Kind::Palette || kind == Kind::Bgra) s += " " + std::to_string(h.alpha_depth) + "-bit alpha";
        s += " " + std::to_string(h.width) + "x" + std::to_string(h.height);
        const std::size_t levels = stored_levels(h, kind, data.size());
        s += ", " + std::to_string(levels) + (levels == 1 ? " level" : " levels");
        return s;
    } catch (const std::exception& e) {
        return std::string("BLP: ") + e.what();
    }
}

bool register_blp_decoder() {
    static const bool registered = register_texture_decoder({is_blp, decode_for_hook, describe_blp});
    return registered;
}

} // namespace hailstone::assets
