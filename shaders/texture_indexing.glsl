// A slot from a push constant is uniform within the draw, but is still a dynamic sampler array index
// (VUID-StandaloneSpirv-SampledImageArrayDynamicIndexing-10128). glslang can omit the corresponding capability
// even with a runtime array or a nonuniformEXT lookup. Ask for SampledImageArrayDynamicIndexing (29) explicitly.
// Declaring the OpCopyObject (83) intrinsic carries the requirement without adding a per-sample instruction.
#extension GL_EXT_spirv_intrinsics : require
spirv_instruction(capabilities = [29], id = 83) uint sampled_image_index(uint slot);
