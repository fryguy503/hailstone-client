#pragma once

// The calm distance beside SMAA (shaders/far_steady.glsl): how far the triangles round each of the zone's vertices
// reach, so that the frame's jitter moves only what lies far as a whole.

namespace hailstone::render {

struct ZoneBuild;

// Writes -(kFarReachBase + the reach) into light_or_sway.w of the zone's own still vertices: the reach is the longest
// edge of the triangles that meet at the vertex's place, in world units, rounded up. A vertex keeps its w where it is
// not -1, where an instanced, moving, distant, banded, tree or liquid draw uses its place, and where any vertex at the
// place sways or is moving scenery. Runs after everything else in the build that reads light_or_sway.
void far_reach(ZoneBuild& zone);

} // namespace hailstone::render
