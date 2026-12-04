# BLP textures

BLP is the texture format of M2 and WMO models ([m2-models.md](../m2-models.md)). Hailstone reads version 2, the
`BLP2` files, into the engine's own images ([src/assets/blp/blp.h](../../src/assets/blp/blp.h)). The M2
extension registers the decoder with `decode_texture` ([extensions.md](../extensions.md) "Hooks"), so a BLP
decodes wherever a texture does.

Sources: the community's BLP documentation, as format knowledge only ([THIRD_PARTY.md](../../THIRD_PARTY.md)),
checked against the BLP files of a reference data folder.

## Layout

All numbers are little-endian. The header is 148 bytes; a 1024-byte palette always follows it.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `BLP2` |
| 4 | 4 | type: 1 for these texels, 0 for a JPEG BLP |
| 8 | 1 | encoding: 1 palettized, 2 DXT, 3 BGRA |
| 9 | 1 | alpha depth: 0, 1, 4 or 8 bits a texel |
| 10 | 1 | alpha type: for DXT, which DXT |
| 11 | 1 | mip flag: 0 for the first level only, any other value for a chain (1, 2 and 17 occur) |
| 12 | 4, 4 | width, height |
| 20 | 16 x 4 | each level's offset in the file |
| 84 | 16 x 4 | each level's size |
| 148 | 1024 | the palette: 256 entries stored B, G, R and an unused byte |

Level `n` is `max(1, width >> n)` by `max(1, height >> n)`. Rows run from the top.

## Texels

- **Palettized** (encoding 1): one index a texel, then the alpha. The alpha depends on the depth:
  - 0: none, so the texel is opaque.
  - 1: one bit a texel, the lowest bit of each byte first, giving 0 or 255.
  - 4: one nibble a texel, the low nibble first, scaled by 17.
  - 8: one byte a texel.

  Hailstone decodes these to RGBA8.
- **DXT** (encoding 2): blocks as stored, kept as BC1, BC2 or BC3 with every stored level. The alpha type decides
  which, not the depth: 0 is DXT1, 1 is DXT3 and 7 is DXT5. A reference data folder has DXT5 files of depth 0 and DXT3
  files of depth 4, and every file's level sizes fit its alpha type. A DXT1 file of depth 0 still has DXT1's
  punch-through texels where its blocks use them; whether a model draws them is the material's choice.
- **BGRA** (encoding 3): 4 bytes a texel, swapped to RGBA8, the stored alpha kept. At depth 0 the texel is made
  opaque, as a palettized file of depth 0 is. A reference data folder has three BGRA files, of depths 1, 8 and 136; none
  has depth 0 to check that rule against.

## Levels

Without the mip flag only the first level is read. With it, every level down to 1x1 is read while its offset and
size are set, it lies inside the file, and it holds its texels. The chain stops at the first level that fails, and
the levels before it are kept. A missing, cut or short first level refuses the file.

## Refused

Each is refused with an error that names it:

- `BLP0` and `BLP1`;
- the JPEG kind (type 0);
- an encoding, alpha type or palettized alpha depth the format does not define;
- a width or height of 0 or over 16384.

None of a reference data folder's BLP files is of these kinds (docs/m2-models.md "Checked against").
