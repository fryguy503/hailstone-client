#pragma once

// A colour texture's CPU preparation (its mip chain, its colour key), apart from any graphics API: Vulkan's
// UploadBatch and the draw-list modules' uploads (render/renderer.h) prepare an image the same way.

#include <optional>

#include "assets/texture.h"
#include "render/texture_use.h"

namespace hailstone::render {

// Every level is there and whole (assets::mip_size), no more levels than the full chain, a known format: both CPU
// colour processing and GPU copies read whole levels, so a partly decoded image is refused before either.
bool texture_image_complete(const assets::Image& image);
// Whether the GPU may build this colour image's mip chain itself (UploadBatch::texture) and get what
// assets::build_color_mips would: a single-level RGBA8 colour image, fully opaque (assets::is_opaque: no colour key,
// no coverage to keep, so the chain is a plain average) and a power of two on both sides (the CPU's 2x2 box and a
// 2:1 linear blit then read the same texels; an odd size would be filtered differently). The blit runs on an sRGB
// view of the image, so it filters in linear light as the CPU chain does.
bool gpu_builds_mips(const assets::Image& image, TextureUse use);
// The CPU half of UploadBatch::texture for a colour texture: the image with its mip chain built (and its colour key
// taken out, or made opaque), or nullopt when the image goes up as it is. Safe on any thread; an image it returns
// uploads unchanged as TextureUse::Data. `gpu_mips` false builds the chain here even where gpu_builds_mips() would
// leave it to the GPU.
std::optional<assets::Image> prepare_texture_image(const assets::Image& image, TextureUse use, bool gpu_mips = true);
// The final immutable external-image payload: colour mips built on the CPU and BC decoded when unsupported.
// Nullopt means the source is already usable unchanged. This never leaves a colour mip chain for an UNORM blit.
std::optional<assets::Image> prepare_immutable_texture_image(const assets::Image& image, TextureUse use, bool bc_textures);

} // namespace hailstone::render
