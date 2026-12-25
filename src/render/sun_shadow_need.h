#pragma once

// When the modern lighting needs the sun's shadow map: its seven layers are the four cascade layers, the cover map,
// the water map and the under layer, 224 MiB at 4096 texels and 16 bits. Inside a zone with no sun and no water
// nothing draws into them and nothing reads them (the shaders' lookups are off by shadow_params and cover_params).

namespace hailstone::render {

// `modern_lighting`: SceneOptions::modern_lighting; the classic lighting asks for no map at any size (lighting_budgets
// sets shadow_size 0). `zone_known`: the zone in play has its own time type and water (ClientApp::load_zone). Until a
// zone's type is known the map counts as needed; the client does not ask then (the login, a zone's load) and holds the
// map as it was. `outdoor`: OP_NewZone time types 1, 2 and 5, as render::daylight's `outdoor`.
// `water`: the zone has water surfaces, which draw the water layer (ZoneRenderer::has_water).
inline bool sun_shadow_map_needed(bool modern_lighting, bool zone_known, bool outdoor, bool water) {
    if (!modern_lighting) return false;
    return !zone_known || outdoor || water;
}

} // namespace hailstone::render
