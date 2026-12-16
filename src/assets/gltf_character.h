#pragma once

// A character model as a skinned, animated binary glTF 2.0 (.glb), for authoring animation packs in Blender
// (chrdump --gltf; docs/research/animation-packs.md "Export: the model into Blender"). A tool's output, never read by
// the client as it is written.
//
// - Nodes: one per bone, in the model's bone order (node i is bone i), named by its exact track name
//   ("DAMPEBIP01_TRACK"), parented as the skeleton is, its transform the bone's rest pose (the "" clip). Then one node
//   for the mesh.
// - Frame: EQ is Z up, glTF Y up. The turn between them (glTF (x, y, z) is EQ (x, -z, y), as assets/gltf_mesh.h) is
//   put on the root bones alone; every other bone's local transform is EQ's own. An importer that turns Y up back to
//   Z up (Blender's) sees the root at rest as EQ has it.
// - Mesh: skinned. A WLD vertex follows one bone and is stored in that bone's space, so it is written at its rest
//   place in model space with weights {1, 0, 0, 0}; the inverse bind matrices are the rest pose's inverses. An EQG
//   vertex is already in bind space and keeps its four weights and the model's inverse bind matrices. Triangles go out
//   counter-clockwise from the front. Triangles on a bone past the model's own (a held item's) are left out.
// - Materials: each names the image the caller gives for it (`image_uris`, by material; empty: untextured).
// - Animations: one per clip, named by its code ("L01", "C01B"); an EQG model's classic codes (clip_aliases) are
//   animations too, over the same keys. Every bone has a rotation and a translation channel in every clip, a scale
//   channel only where some pose of the bone scales it: an action that keyed only some bones would leave the others
//   as the last action left them in Blender. A channel whose value never changes in the clip has one key. Keys are
//   the clip's frames as the client samples them (CharacterModel::sample_local at each frame's time), LINEAR, so the
//   clip reads back with its frame_ms as the interval and its frame count as the keys; a looping clip's wrap from its
//   last frame to its first is not written as a key. The clip's frame_ms and whether it is borrowed are in the
//   animation's extras ("hailstone_frame_ms", "hailstone_borrowed").

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "assets/character.h"

namespace hailstone::assets {

std::vector<std::byte> write_character_glb(const CharacterModel& model, const CharacterMesh& mesh,
                                           std::span<const std::string> image_uris);

} // namespace hailstone::assets
