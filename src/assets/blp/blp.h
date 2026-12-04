#pragma once

// BLP textures (docs/formats/blp.md), version 2: the texture format of M2 and WMO models (docs/m2-models.md), read from
// the files the player points Hailstone at. Decoded to the engine's own Image (assets/texture.h): DXT1, DXT3 and
// DXT5 as BC1, BC2 and BC3 with their mips as stored, palettized and BGRA texels as RGBA8.
//
// Refused with an error that says why: BLP0 and BLP1, version 2 files of the JPEG kind (type 0), and encodings or
// alpha types the format does not define. A reference data folder holds no file of those kinds
// (docs/m2-models.md "Checked against").

#include <cstddef>
#include <optional>
#include <span>
#include <string>

#include "assets/texture.h"

namespace hailstone::assets {

// Whether `data` starts with a BLP magic ("BLP0", "BLP1", "BLP2"): the files decode_blp takes or refuses.
bool is_blp(std::span<const std::byte> data);

// nullopt with *error set when the data is not a BLP it reads, or is damaged.
std::optional<Image> decode_blp(std::span<const std::byte> data, std::string* error = nullptr);

// "BLP2 DXT5 256x256, 9 levels", "BLP2 palettized 8-bit alpha ..." from the header alone; for tools.
std::string describe_blp(std::span<const std::byte> data);

// Adds decode_blp to decode_texture and describe_texture (register_texture_decoder); the first call only, from any
// thread. False when the decoder list is full.
bool register_blp_decoder();

} // namespace hailstone::assets
