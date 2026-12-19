# Textures in game archives

Implementation: `src/assets/texture.{h,cpp}`. Tool: `texdump ARCHIVE [NAME OUT.png]`. Tests: `tests/texture_test.cpp`.

## Detecting the format

The format is taken from the file contents, never from the name:

| Test | Format |
|---|---|
| starts with `DDS ` | DDS |
| starts with `BM` | BMP |
| an 18-byte header whose every field is plausible (image type 1/2/3/9/10/11, sizes non-zero, legal bit depths, no interleave bits) | TGA (has no magic, so it is tried last) |

Names are unreliable: about 21,000 files named `.bmp` hold DDS data (every texture of `qeynos2.s3d`, for example), and 16 files named `.dds` hold something else (see Failures). OpenEQ also sniffs the magic.

## Corpus survey (2026-10-20)

`texdump` was run on every `.s3d` and `.eqg` archive of the RoF2 install: about 170,000 texture members, all but 17
of which decode (the 17 are bad data). Stored formats, most common first:

| Stored format | Count | Decoded as |
|---|---:|---|
| DDS DXT1 | ~61,000 | BC1 |
| BMP 8-bit palettised (40-byte header) | ~54,000 | RGBA8 |
| DDS DXT5 | ~40,000 | BC3 |
| DDS A8R8G8B8 (32-bit, masks ff0000/ff00/ff/ff000000) | ~11,700 | RGBA8 |
| DDS A4R4G4B4, R8G8B8 (24-bit) | ~1,400, ~1,000 | RGBA8 |
| DDS DXT3 | 960 | BC2 |
| DDS cube maps (DXT1, DXT5, A8R8G8B8) | ~100 | +X face only |
| DDS `Q8W8V8U8` (D3DFORMAT 63 in the FourCC field) | 15 | RGBA8, biased |
| DDS `CxV8U8` (D3DFORMAT 117) | 1 | RGBA8, biased, derived Z |
| BMP 32-bit BI_RGB (`oldblackburrow.eqg` `stone_ext06_*`) | 5 | RGBA8, alpha 255 |
| A handful of others: DDS X8R8G8B8, R5G6B5, A1R5G5B5, A8L8; BMP 4/16/24/32-bit, V4/V5 headers, BI_BITFIELDS; TGA types 2 and 10 | under 60 each | RGBA8 |

Not found in the corpus, but supported: BMP RLE8/RLE4, 1-bit BMP, OS/2 core headers, top-down BMPs, colour-mapped or
greyscale TGA, DX10 DDS headers, volume textures. A DX10 header is read for R8G8B8A8, BC1–BC5 and BC7 (sRGB or not),
the formats texture packs use; other DXGI formats are refused.

Mips and sizes: most DDS files have one level, the rest chains of 4 to 11. Every mip count matches the data present.
92 textures are not powers of two, the largest 1108 on a side; the largest power-of-two texture is 1024×1024.

### Failures (bad data)

| Members | Contents |
|---|---|
| 16 `.dds` members in `arelis`, `eastsepulcher`, `sepulcher`, `westsepulcher`, `morellcastle` (`concrete_bump_n.dds`, `metal01_n.dds`, `coverage_tree.dds`, …) | 60–100 bytes of `EQLOD` text: an LOD file stored under a texture name |
| `sarithcity.eqg` `sarith_wave_02_c.dds` | a Photoshop document (`8BPS`) |

They are reported and skipped.

## DDS

Layout, from Microsoft "DDS_HEADER" / "DDS_PIXELFORMAT": `"DDS "`, a 124-byte header (height at +12, width at +16, mip count at +28, pixel format at +76: size 32, flags, FourCC, bit count, R/G/B/A masks, caps2 at +112), then the levels, largest first. Each level is tightly packed.

**Compressed formats.** DXT1/DXT2/DXT3/DXT4/DXT5 are kept compressed as BC1/BC2/BC2/BC3/BC3 (DXT2 and DXT4 are the
premultiplied variants; none occur).

- `ATI1`/`BC4U` and `ATI2`/`BC5U` are kept as BC4 and BC5, and a DX10 header's BC formats likewise (BC7 too), for
  texture packs.
- A level holds `ceil(w/4)·ceil(h/4)` blocks, each 8 bytes (BC1, BC4) or 16 bytes.

For [streamed zone packs](../graphics.md#adaptive-texture-streaming), `dds_mip_tail` uses the same header
and format checks as the full decoder. It sums the block rows from byte 128 (148 for DX10), with each
dimension clamped to at least one texel. Direct reads require a single 2D image, at least two retained
levels and an exact file size for the declared levels. Other layouts use the regular decoder.

**Mip count.** `max(1, dwMipMapCount)`, clamped to the length of the full chain (`bit_width(max(w,h))`). Levels the
data does not completely hold are dropped. A truncated level 0 is an error.

**Uncompressed formats** (`DDPF_RGB`, `DDPF_LUMINANCE`, `DDPF_ALPHA`, 8/16/24/32 bits) are converted through their
channel masks to RGBA8, each field scaled to 0–255 with rounding.

- The alpha mask is used only when `DDPF_ALPHAPIXELS`/`DDPF_ALPHA` is set, so X8R8G8B8 gets alpha 255.
- Luminance copies its value to R, G and B.

**Signed normal-map formats** store their D3DFORMAT number in the FourCC field: `Q8W8V8U8` (63) and `CxV8U8` (117).

- Each signed byte is stored plus 128 (`x ^ 0x80`), the usual unsigned normal-map encoding.
- For CxV8U8, B = `128 + 127·sqrt(1 − u² − v²)`, following the D3D9 definition.
- The one CxV8U8 file (`clz.eqg` `wtr_zero_n.dds`) is all `0x80` bytes, which decodes to (0,0,128).

**Cube maps** (`DDSCAPS2_CUBEMAP`) occur only in water/environment textures (`water_e.dds`, `water_noswap_e.dds`, …).

- `decode_texture` returns only the first face (+X) and its mip chain; `Image` has no faces.
- `decode_cube_as_octahedral` reads all six faces into one octahedral RGBA8 image.
- For volume textures only slice 0 of level 0 is returned.

### BC decoding (`to_rgba8`)

From Microsoft "Opaque and 1-Bit Alpha Textures" (D3D9) and "Texture Block Compression in Direct3D 11":

- **Colour block:** two RGB565 endpoints (`u16` little-endian), then 32 bits of 2-bit selectors, texel *t* (row-major
  within the 4×4 block) at bits `2t`. Endpoints expand by bit replication (`r<<3 | r>>2`, `g<<2 | g>>4`).
- **BC1:** if `c0 > c1` (compared as unsigned 16-bit integers) the palette is c0, c1, (2c0+c1)/3, (c0+2c1)/3, all
  opaque. Otherwise (**including `c0 == c1`**) it is c0, c1, (c0+c1)/2, and selector 3 is transparent black
  (0,0,0,0).
- **BC2/BC3 colour blocks** always use the four-colour palette, whatever the endpoint order.
- **BC2 alpha:** 64 bits, 4 bits per texel (low nibble first), value × 17.
- **BC3 alpha:** endpoints a0 and a1, then 48 bits of 3-bit selectors. If `a0 > a1` the palette is a0, a1 and six
  interpolants `((7−i)a0 + i·a1)/7`. Otherwise it is a0, a1, four interpolants `((5−i)a0 + i·a1)/5`, then 0 and 255.
- **BC4** is one BC3 alpha block (red), **BC5** two (red, green). **BC7** blocks are decoded by bcdec (THIRD_PARTY.md).

BC1's punch-through alpha matters: 51 DXT1 members in 23 EQG archives have transparent texels (as OpenEQ found), and
the DDS alpha flag on all of them is clear, so the rule must not depend on that flag. A test checks `broodlands.eqg`
`swmp_canopy_trim.dds` against OpenEQ's count of 22,977 transparent texels.

Some classic masked materials use a single-level DXT1 conversion that kept the BMP's transparent palette entry
as opaque magenta. For example, the 39 magenta texels of `thegrey_chr.s3d`'s `IKSHE0004.DDS` lie exactly at
palette index 0 in `global4_chr.s3d`'s `IKSHE0004.BMP` in WLD row order. When the material requests a mask
and every texel is opaque, Hailstone gives exact RGB (255, 0, 255) alpha 0 before filtering. Textures with
their own transparency or mip chains keep them. This is a rendering correction in Hailstone.

Interpolation uses integer division on the expanded 8-bit values; GPUs may differ by about one step. The renderer
uploads BCn directly when the device supports it, so this CPU path serves GPUs without BC support and tools.

## BMP

From the Microsoft BITMAPFILEHEADER / BITMAPINFOHEADER / BITMAPV4HEADER / BITMAPV5HEADER documentation:

- **File header:** `"BM"`, size, reserved, pixel-data offset (+10). Then the info header, whose size is 12 (core), 40,
  52, 56, 108 or 124.
- **Palette** (1/4/8-bit): `biClrUsed` entries (0 means 2^bits) of B,G,R,reserved (B,G,R for core headers), right
  after the info header. The reserved byte is not alpha. Entries that would overlap the pixel data are ignored.
  Missing entries are black.
- `TextureOptions::palette_index0_transparent` gives palette index 0 alpha 0, for masked classic materials; the WLD
  material decides when to set it.
- **Rows** run bottom-up unless the height is negative. Each row is padded to 4 bytes; the final row's padding may be
  missing.
- **Pixel formats:** 16-bit BI_RGB is X1R5G5B5. 24-bit is B,G,R. 32-bit BI_RGB is B,G,R,x, read with alpha 255.
  BI_BITFIELDS uses the masks: after a 40-byte header, or inside V2+ headers, with an alpha mask only from V3+ headers
  or BI_ALPHABITFIELDS.
- **RLE8/RLE4** (bottom-up only): encoded runs, and escapes 0 (end of line), 1 (end of bitmap), 2 (delta) and ≥3
  (absolute run, padded to 16 bits). Pixels never written get palette index 0. A bitmap larger than 128 pixels per
  byte of its data (plus 512 bytes) is refused: runs fill at most 255 pixels per two bytes.
- BMP images have a single level. Mips are generated by the renderer.

## TGA

From the Truevision TGA 2.0 specification.

- Types 1/9 (colour-mapped, raw/RLE), 2/10 (truecolour) and 3/11 (greyscale) are supported.
- Truecolour is B,G,R[,A] or 16-bit A1R5G5B5.
- Alpha is used only when the descriptor's attribute bits (low nibble) are non-zero.
- Descriptor bit 5 means rows run top-down; bit 4 means right-to-left.

`sky.s3d` holds 13 TGA files (Planes of Power and Bastion of Thunder sky layers, `glare.tga`). The 32-bit ones declare
8 alpha bits but every alpha value is 0 (`pofiresky1.tga`, for example), so the sky material must ignore texture alpha
or blend additively.

## Robustness

All reads go through `ByteReader`, which throws on a read past the end; `decode_texture` catches every exception and
returns `nullopt` with the message.

The decoder refuses dimensions over 16384 and more than 8192 × 8192 texels in all, as the PNG reader does (a 16384²
BC1 file would decode to 1 GiB of RGBA). It checks that the data can cover the image before it allocates, so a forged
header cannot force a huge allocation. It has been fuzzed under ASan and UBSan.

## Intel TSNC experiment

Only `hailstone_tests` reads this format. The game and texture pack loaders are unchanged. The test needs
no Intel runtime or training tools. The installed client excludes the probe shader.

`src/assets/tsnc_probe.cpp` accepts a tightly packed subset of TSNC v2. It checks the magic, sequential
offsets, network dimensions, finite weights and biases, and lengths of all mip levels. It requires four
BC1 textures up to 4096 by 4096 and an unpadded 12 → 16 → 16 → 9 network with half-precision parameters
and ReLU on the hidden layers. The probe skips the identity hash. Like Intel's standalone decoder at the revision in
[THIRD_PARTY.md](../../THIRD_PARTY.md), it ignores the two stored shifts per texture.

The compute shader has three modes.

- An 8 by 8 grid at level zero returns the 12 sampled inputs and nine raw network outputs. Comparing FP32
  inference with scalar double precision on the same inputs isolates the arithmetic from BC1 rounding.
- The full decode produces three opaque RGBA8 maps at the first latent's resolution and mip count.
  Each output pixel centre maps to the nearest texel in each latent. For output level
  `m` of `N`, each latent with `L` levels uses `(m / N) * (L - 1)`. The shader blends adjacent levels,
  rounds each input channel to eight bits, evaluates the network, clamps and rounds the outputs.
- The BC7 control samples three full mip chains directly and writes the same output layout. Using three BC7
  maps preserves all nine RGB channels. Hailstone's usual normal and roughness maps use BC5 and BC4 and
  carry fewer channels. The control uses the pack colour encoder for each map, so the source quality
  comparison covers only level zero.

### Running the comparison

Build `hailstone_tests` and run on a Vulkan device with BC support. On Linux with offscreen SDL, set
`data` to Intel's `tests/data` directory with the actual Git LFS objects and `reference` to the directory
with the decoder's PNG output.

```sh
cmake --build build --target hailstone_tests
SDL_VIDEO_DRIVER=offscreen HAILSTONE_TEST_SHADER_DIR="$PWD/build/shaders" \
  HAILSTONE_TEST_TSNC="$data/test1.tsnc" HAILSTONE_TEST_TSNC_REFERENCE="$reference" \
  HAILSTONE_TEST_TSNC_SOURCES="$data" build/hailstone_tests -tc='*TSNC*'
```

- Without `HAILSTONE_TEST_SHADER_DIR` the GPU case is skipped. With only the shader directory it checks
  synthetic colours, a partial workgroup, mixed mip counts, fractional blends and BC7 sampling.
- `HAILSTONE_TEST_TSNC` adds the real bundle. A full 4K run requires enough free memory for the inputs,
  output, staging buffer and host copies.
- `HAILSTONE_TEST_TSNC_REFERENCE` optionally checks every `tsnc_output_<map>_mip_<level>.png` against
  Vulkan. The test allows at most eight byte values of error per RGB component and requires over 40 dB
  for each complete chain. These tolerances guard against sampling and layout regressions.
- `HAILSTONE_TEST_TSNC_SOURCES` optionally enables timing and a comparison with
  `default_mat_0_ref_{diff,norm,arm}.bmp` in that order for `test1.tsnc`. The comparison uses the
  upright images, ignores alpha and measures normal directions after remapping RGB to signed vectors.

### Linux results for one 4K material

Radeon RX 9060 XT (RADV). The independent CPU reference used Intel's BC1 and FP16 inference kernels
compiled with ISPC for AVX2 in a local harness following the decoder's pixel and mip mapping.
Across 39 images the worst RGB channel differences were 3, 1 and 1 out of 255 respectively.
The grid's largest absolute network error was 3.43 × 10⁻⁷.

RGB peak signal-to-noise ratio in dB, higher is better. The first column checks decoder agreement
over all 13 levels. The other two compare each codec with the original 4096 by 4096 bitmap.

| Map | Vulkan vs CPU TSNC | TSNC vs source | BC7 vs source |
| --- | ---: | ---: | ---: |
| Diffuse | 55.24 | 34.98 | 48.36 |
| Normal | 59.14 | 39.80 | 47.72 |
| Occlusion, roughness, metalness | 59.80 | 41.84 | 48.82 |

Mean normal direction error was 1.403° for TSNC and 0.558° for BC7. GPU timestamps cover dispatches
for the whole chain, excluding pipeline creation, encoding, upload and readback. Each run discards one
warm-up and takes the median of nine measurements. The table reports the median of three runs.
Run medians ranged from 3.103 to 4.289 ms for TSNC and from 1.148 to 1.153 ms for BC7. Other builds
were running on the host. Repeat on an idle host before using these times as a performance baseline.
Memory is the sum of Vulkan allocation sizes for the images and, for TSNC, the network weights.

| Path | Compressed inputs (MiB) | GPU time to write all levels (ms) |
| --- | ---: | ---: |
| TSNC | 26.75 | 4.242 |
| BC7 | 64.13 | 1.149 |

Both paths write a separate 256 MiB output for comparison. BC7 can be sampled directly during play.
With the TSNC inputs resident, decoded pixels and bookkeeping together have to stay below 37.37 MiB
to save memory here. One 128 by 128 tile across three RGBA8 maps takes 192 KiB, giving an upper bound
of 199 such tiles before borders, alignment and page tables. The experiment measures a complete
conversion. Gameplay frame time, cache hit rate and the cost of filtering across tiles remain open.

### Bounded tile decode

The same test also dispatches up to 128 pages at once. Each page holds 128 by 128 pixels plus a
one-texel gutter on all four sides. The shader clamps the global output coordinate before looking up
the latent textures. Clamping only at the latent texture's boundary gave the wrong outer gutter on
a smaller mip. With the 4K material the test requests eight neighbouring base tiles, revisits them in
reverse order and adds one tile from mip 1. Duplicate requests share a slot in the batch. The test
compares every byte of the nine pages, including all gutters, with the full decode.

The nine pages use 1,825,536 bytes of output allocations on RADV. A full 128-page batch would need
about 24.76 MiB for decoded texels across the three maps, plus the 26.75 MiB of compressed inputs.
A game integration would also need a page table, feedback, replacement and sampling across mip levels.
The current test uses synchronous readback for comparison only.

## Sources

- Microsoft Learn: "DDS file layout", "DDS_HEADER", "DDS_PIXELFORMAT", "Opaque and 1-Bit Alpha Textures (Direct3D 9)", "Texture Block Compression in Direct3D 11", "D3DFORMAT", "BITMAPINFOHEADER", "BITMAPV5HEADER", "Bitmap Compression" (RLE).
- Truevision TGA File Format Specification, version 2.0.
- OpenEQ's DDS BC1 alpha survey and its `texture.rs` (sniffing magic rather than names). No OpenEQ code was ported.
