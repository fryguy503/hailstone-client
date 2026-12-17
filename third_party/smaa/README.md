# SMAA (Enhanced Subpixel Morphological Antialiasing)

From github.com/iryoku/smaa, commit 71c806a838bdd7d517df19192a20f0c61b3ca29d (2013-11-06), by Jorge Jimenez, Jose I.
Echevarria, Belen Masia, Fernando Navarro and Diego Gutierrez; MIT (LICENSE.txt, which also says the notice need not
be included in binary distributions).

- `SMAA.hlsl`: the reference shader. Hailstone includes it in its GLSL mode (`SMAA_GLSL_4`), unchanged.
- `AreaTex.h`, `SearchTex.h`: the precomputed area (160 x 560, two channels) and search (64 x 16, one channel)
  textures, from the repository's `Textures/` folder, unchanged.

The files are byte for byte the upstream ones, with their CRLF line ends. Nothing else of the repository (the demo,
the DDS copies of the textures, the scripts that make them) is used.

Hailstone's side: `shaders/smaa_edges.frag`, `smaa_weights.frag` and `smaa_blend.frag` include `SMAA.hlsl`, and
`src/render/smaa.cpp` runs the three passes and uploads the two textures (docs/graphics.md "SMAA").
