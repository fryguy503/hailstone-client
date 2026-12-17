#include "render/smaa.h"

#include <array>
#include <cctype>
#include <cstddef>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace hailstone::render {

namespace smaa_tables {
// The reference's precomputed textures (third_party/smaa, unchanged): areaTexBytes two bytes a texel (R8G8),
// searchTexBytes one (R8), rows first to last.
#include "../../third_party/smaa/AreaTex.h"
#include "../../third_party/smaa/SearchTex.h"
} // namespace smaa_tables

static_assert(AREATEX_WIDTH == kSmaaAreaWidth && AREATEX_HEIGHT == kSmaaAreaHeight);
static_assert(SEARCHTEX_WIDTH == kSmaaSearchWidth && SEARCHTEX_HEIGHT == kSmaaSearchHeight);
static_assert(sizeof(smaa_tables::areaTexBytes) == AREATEX_SIZE);
static_assert(sizeof(smaa_tables::searchTexBytes) == SEARCHTEX_SIZE);

namespace {

constexpr std::size_t kRgba = 4;

struct PresetName {
    SmaaPreset preset;
    std::string_view name;
};
constexpr std::array<PresetName, 5> kPresetNames{{
    {SmaaPreset::Off, "off"},
    {SmaaPreset::Low, "low"},
    {SmaaPreset::Medium, "medium"},
    {SmaaPreset::High, "high"},
    {SmaaPreset::Ultra, "ultra"},
}};

// `channels` bytes a texel in `bytes` spread into RGBA8, the channels missing 0.
assets::Image rgba_image(std::span<const unsigned char> bytes, std::size_t channels, std::uint32_t width,
                         std::uint32_t height) {
    assets::Image image;
    image.width = width;
    image.height = height;
    const std::size_t texels = static_cast<std::size_t>(width) * height;
    std::vector<std::byte> rgba(texels * kRgba, std::byte{0});
    for (std::size_t i = 0; i < texels; ++i)
        for (std::size_t c = 0; c < channels; ++c)
            rgba[i * kRgba + c] = static_cast<std::byte>(bytes[i * channels + c]);
    image.mips.push_back(std::move(rgba));
    return image;
}

} // namespace

std::optional<SmaaPreset> parse_smaa_preset(std::string_view name) {
    std::string lower(name);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower == "on") return kDefaultSmaaPreset;
    for (const PresetName& p : kPresetNames)
        if (lower == p.name) return p.preset;
    return std::nullopt;
}

std::string_view smaa_preset_name(SmaaPreset preset) {
    for (const PresetName& p : kPresetNames)
        if (p.preset == preset) return p.name;
    return kPresetNames.front().name;
}

SmaaPreset smaa_running(SmaaPreset preset, std::uint32_t samples, Upscaler upscaler) {
    return samples <= 1 && upscaler == Upscaler::Fsr1 ? preset : SmaaPreset::Off;
}

assets::Image smaa_area_image() {
    constexpr std::size_t kAreaChannels = 2;
    return rgba_image(smaa_tables::areaTexBytes, kAreaChannels, kSmaaAreaWidth, kSmaaAreaHeight);
}

assets::Image smaa_search_image() {
    constexpr std::size_t kSearchChannels = 1;
    return rgba_image(smaa_tables::searchTexBytes, kSearchChannels, kSmaaSearchWidth, kSmaaSearchHeight);
}

} // namespace hailstone::render
