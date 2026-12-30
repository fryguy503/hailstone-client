# Compiles GLSL to SPIR-V with glslc (shaderc) or glslangValidator.

find_program(HAILSTONE_GLSLC glslc)
find_program(HAILSTONE_GLSLANG NAMES glslangValidator glslang)
if(NOT HAILSTONE_GLSLC AND NOT HAILSTONE_GLSLANG)
  message(FATAL_ERROR "Need glslc (shaderc) or glslangValidator to compile shaders")
endif()

set(HAILSTONE_SHADER_OUT ${PROJECT_BINARY_DIR}/shaders)
# The run folder's copy (build/hailstone/shaders, where the executable looks): each shader is copied there when it
# is compiled, so a change to a shader alone reaches it without the executable being relinked.
set(HAILSTONE_SHADER_RUN ${PROJECT_BINARY_DIR}/hailstone/shaders)
# Files the shaders #include (GL_GOOGLE_include_directive): a change rebuilds every shader.
set(HAILSTONE_SHADER_INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/shaders/lighting.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/light_grid.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/blade_shadow.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/lawn_shape.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/local_light.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/texture_indexing.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/classic_light.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/zone_surface.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/actor_lava.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/actor_lamps.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/actor_surface.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/carried_even.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/actor_view.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/actor_textures.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/zone_textures.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/object_textures.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/equipment_surface.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ao_kernel.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ao_depth_mips.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/shadow_filter.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ao_blur.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/indirect.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ao_pack.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ao_half.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ao_share.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/far_steady.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/far_skip_tap.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ground_shade.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/sky_scatter.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/cloud_mask.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/zone_fog_span.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/zone_fog_over.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/bloom_filter.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/half.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ring_look.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ground_rings.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/motion.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/reactive.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/coverage.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/detail_fade.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/sample_coverage.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/weather.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/puddle_cover.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/preview_alpha.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/zone_motion.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fsr1/ffx_a.h
                          ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fsr1/ffx_fsr1.h
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/smaa_common.glsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smaa/SMAA.hlsl
                          ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ground_shade_hull.glsl)
# AMD's FSR 1 headers (fsr_easu.frag, fsr_rcas.frag).
set(HAILSTONE_SHADER_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fsr1)

# Both compilers use glslang. Check their actual SPIR-V before it can reach the run folder, including variants.
set(HAILSTONE_INDEX_CHECK ${CMAKE_CURRENT_LIST_DIR}/CheckShaderIndexing.cmake)
function(hailstone_shader_check src out)
  if(src MATCHES "\\.frag$")
    set(check COMMAND ${CMAKE_COMMAND} -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/${src}
                      -DMODULE=${out} -P ${HAILSTONE_INDEX_CHECK} PARENT_SCOPE)
  else()
    set(check "" PARENT_SCOPE)
  endif()
endfunction()

# A scene draw sees either one attachment (including previews), or three. Keep the ordinary filenames for
# colour only. Compile a second interface just for the stages that exchange motion or write a reactive mask.
# No extra permutations for coverage, material, render pass or sample count.
set(HAILSTONE_MOTION_STAGES
    actor.vert actor.frag actor_silhouette.frag object.vert object.frag zone.vert zone.frag
    flora.vert flora.frag lawn.vert lawn.frag fire.frag precipitation.frag particle.frag
    spell_fx.frag target_ring.frag world_decal.frag world_geometry.frag)

# These once more for a GPU with tile memory (docs/graphics.md "Tile memory"), as tile_<name>.spv; render/scene_shader.h
# chooses them, so the other GPUs' code stays as it is. Keep the tiles' specializations with motion as well.
set(HAILSTONE_TILE_STAGES zone.frag object.frag)
set(HAILSTONE_MOTION_VARIANTS tile_zone_light.frag object_solid.frag actor_solid.frag)

# And these with 16-bit colour maths (shaders/half.glsl, docs/graphics.md "16-bit maths"), for Metal's library alone:
# cmake/MetalShaders.cmake translates them in the place of the installed builds of the same names. Compiled on every
# platform, so a change to a shader cannot break them unseen.
set(HAILSTONE_HALF_STAGES
    post.frag post_fused.frag bloom_down.comp bloom_up.comp fsr_easu.frag fsr_rcas.frag
    zone.frag tile_zone.frag tile_zone_light.frag motion_zone.frag object.frag tile_object.frag object_solid.frag
    motion_object.frag actor.frag actor_solid.frag motion_actor.frag
    motion_tile_zone.frag motion_tile_zone_light.frag motion_tile_object.frag motion_object_solid.frag
    motion_actor_solid.frag)
set(HAILSTONE_SHADER_HALF ${PROJECT_BINARY_DIR}/shaders_half)

# The command that compiles `src` into `out` with the given flags, in `variable`.
function(hailstone_shader_command variable src out)
  if(HAILSTONE_GLSLC)
    set(cmd ${HAILSTONE_GLSLC} --target-env=vulkan1.3 -O -I ${HAILSTONE_SHADER_INCLUDE_DIR} ${ARGN} -o ${out} ${CMAKE_CURRENT_SOURCE_DIR}/${src})
  else()
    set(cmd ${HAILSTONE_GLSLANG} -V --target-env vulkan1.3 -I${HAILSTONE_SHADER_INCLUDE_DIR} ${ARGN} -o ${out} ${CMAKE_CURRENT_SOURCE_DIR}/${src})
  endif()
  set(${variable} ${cmd} PARENT_SCOPE)
endfunction()

function(hailstone_compile_shader name src)
  set(out ${HAILSTONE_SHADER_OUT}/${name}.spv)
  hailstone_shader_check(${src} ${out})
  hailstone_shader_command(cmd ${src} ${out} ${ARGN})
  set(half)
  if(name IN_LIST HAILSTONE_HALF_STAGES)
    hailstone_shader_command(half_cmd ${src} ${HAILSTONE_SHADER_HALF}/${name}.spv ${ARGN} -DHAILSTONE_HALF=1)
    set(half COMMAND ${CMAKE_COMMAND} -E make_directory ${HAILSTONE_SHADER_HALF} COMMAND ${half_cmd})
  endif()
  add_custom_command(OUTPUT ${out}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${HAILSTONE_SHADER_OUT} ${HAILSTONE_SHADER_RUN}
    COMMAND ${cmd}
    ${check}
    ${half}
    COMMAND ${CMAKE_COMMAND} -E copy ${out} ${HAILSTONE_SHADER_RUN}/${name}.spv
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${src} ${HAILSTONE_SHADER_INCLUDES} ${HAILSTONE_INDEX_CHECK}
    COMMENT "Compiling shader ${name}"
    VERBATIM)
endfunction()

function(hailstone_add_shaders target)
  set(outputs)
  foreach(src ${ARGN})
    get_filename_component(name ${src} NAME)
    hailstone_compile_shader(${name} ${src})
    list(APPEND outputs ${HAILSTONE_SHADER_OUT}/${name}.spv)
    if(name IN_LIST HAILSTONE_MOTION_STAGES)
      hailstone_compile_shader(motion_${name} ${src} -DHAILSTONE_SCENE_MOTION=1)
      list(APPEND outputs ${HAILSTONE_SHADER_OUT}/motion_${name}.spv)
    endif()
    if(name IN_LIST HAILSTONE_TILE_STAGES)
      hailstone_compile_shader(tile_${name} ${src} -DHAILSTONE_TILE=1)
      list(APPEND outputs ${HAILSTONE_SHADER_OUT}/tile_${name}.spv)
      hailstone_compile_shader(motion_tile_${name} ${src} -DHAILSTONE_TILE=1 -DHAILSTONE_SCENE_MOTION=1)
      list(APPEND outputs ${HAILSTONE_SHADER_OUT}/motion_tile_${name}.spv)
    endif()
  endforeach()
  add_custom_target(${target} DEPENDS ${outputs})
  set_property(TARGET ${target} PROPERTY HAILSTONE_SPIRV "${outputs}")
endfunction()

# The scene's solid variants need both interfaces. Preview fragments never bind motion attachments.
function(hailstone_add_shader_variant target name src)
  hailstone_compile_shader(${name} ${src} ${ARGN})
  set(outputs ${HAILSTONE_SHADER_OUT}/${name}.spv)
  if(name IN_LIST HAILSTONE_MOTION_VARIANTS)
    hailstone_compile_shader(motion_${name} ${src} ${ARGN} -DHAILSTONE_SCENE_MOTION=1)
    list(APPEND outputs ${HAILSTONE_SHADER_OUT}/motion_${name}.spv)
  endif()
  add_custom_target(${target} DEPENDS ${outputs})
  set_property(TARGET ${target} PROPERTY HAILSTONE_SPIRV "${outputs}")
endfunction()

# The lamps' shadow cubes in one layered rendering (render/vk_context.h begin_point_shadow_layers): their vertex
# shaders once more, choosing the layer, as <caster>_point_shadow_layer.vert.spv.
function(hailstone_add_point_shadow_layer_shaders target)
  set(outputs)
  foreach(caster zone actor object)
    hailstone_compile_shader(${caster}_point_shadow_layer.vert shaders/${caster}_point_shadow.vert -DHAILSTONE_LAYERED=1)
    list(APPEND outputs ${HAILSTONE_SHADER_OUT}/${caster}_point_shadow_layer.vert.spv)
  endforeach()
  add_custom_target(${target} DEPENDS ${outputs})
  set_property(TARGET ${target} PROPERTY HAILSTONE_SPIRV "${outputs}")
endfunction()

# SMAA's passes (shaders/smaa_*.frag, which include third_party/smaa/SMAA.hlsl): the edges and the weights once per
# preset of the reference's (render/smaa.h SmaaPreset), as smaa_<pass>_<preset>.frag.spv; the blend, which no preset
# changes, once.
set(HAILSTONE_SMAA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smaa)
function(hailstone_add_smaa_shaders target)
  set(outputs)
  foreach(preset low medium high ultra)
    string(TOUPPER ${preset} define)
    foreach(pass edges weights)
      set(name smaa_${pass}_${preset}.frag)
      hailstone_compile_shader(${name} shaders/smaa_${pass}.frag -I${HAILSTONE_SMAA_DIR} -DSMAA_PRESET_${define}=1)
      list(APPEND outputs ${HAILSTONE_SHADER_OUT}/${name}.spv)
    endforeach()
  endforeach()
  hailstone_compile_shader(smaa_blend.frag shaders/smaa_blend.frag -I${HAILSTONE_SMAA_DIR})
  list(APPEND outputs ${HAILSTONE_SHADER_OUT}/smaa_blend.frag.spv)
  add_custom_target(${target} DEPENDS ${outputs})
  set_property(TARGET ${target} PROPERTY HAILSTONE_SPIRV "${outputs}")
endfunction()

# AMD FSR 3.1's upscaler passes (third_party/fidelityfx, compute): each pass compiled once in the permutation
# Hailstone uses (render/fsr3_upscaler.cpp): HDR colour, reverse depth, motion vectors at the render size and
# without jitter, 32-bit maths; the accumulate pass twice, with and without sharpening. The history is reprojected
# with the Lanczos table (REPROJECT_USE_LANCZOS_TYPE=1, the r_lanczos_lut image), the permutation AMD's runtime picks
# on its own GPUs (ffx_fsr3upscaler.cpp useLut; the reference elsewhere): the reference's sin() per tap made the
# accumulate pass take 3.7 ms of a 6.4 ms frame on an Intel Iris Xe (1280x720 from 67 %), the table 2.0 ms.
# Output as build/hailstone/shaders/fsr3_<pass>.spv.
set(HAILSTONE_FSR3_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fidelityfx)
file(GLOB HAILSTONE_FSR3_HEADERS ${HAILSTONE_FSR3_DIR}/gpu/*.h ${HAILSTONE_FSR3_DIR}/gpu/*/*.h)
function(hailstone_add_fsr3_shaders target)
  set(defines -DFFX_GPU=1 -DFFX_GLSL=1 -DFFX_HALF=0
              -DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0
              -DFFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0
              -DFFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=0
              -DFFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0
              -DFFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2
              -DFFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE=1
              -DFFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT=1
              -DFFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS=1
              -DFFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS=0
              -DFFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH=1)
  set(outputs)
  # pass name, then the sharpening option
  set(passes prepare_inputs:0 luma_pyramid:0 shading_change_pyramid:0 shading_change:0 prepare_reactivity:0
             luma_instability:0 accumulate:0 accumulate:1 rcas:0)
  foreach(entry ${passes})
    string(REPLACE ":" ";" parts ${entry})
    list(GET parts 0 pass)
    list(GET parts 1 sharpen)
    set(name fsr3_${pass})
    if(sharpen)
      set(name fsr3_${pass}_sharpen)
    endif()
    set(src ${HAILSTONE_FSR3_DIR}/shaders/ffx_fsr3upscaler_${pass}_pass.glsl)
    set(out ${HAILSTONE_SHADER_OUT}/${name}.spv)
    if(HAILSTONE_GLSLC)
      set(cmd ${HAILSTONE_GLSLC} -fshader-stage=comp --target-env=vulkan1.3 -O ${defines}
              -DFFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING=${sharpen}
              -I ${HAILSTONE_FSR3_DIR}/gpu -I ${HAILSTONE_FSR3_DIR}/gpu/fsr3upscaler -o ${out} ${src})
    else()
      set(cmd ${HAILSTONE_GLSLANG} -V -S comp --target-env vulkan1.3 ${defines}
              -DFFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING=${sharpen}
              -I${HAILSTONE_FSR3_DIR}/gpu -I${HAILSTONE_FSR3_DIR}/gpu/fsr3upscaler -o ${out} ${src})
    endif()
    add_custom_command(OUTPUT ${out}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${HAILSTONE_SHADER_OUT}
      COMMAND ${cmd}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${HAILSTONE_SHADER_RUN}
      COMMAND ${CMAKE_COMMAND} -E copy ${out} ${HAILSTONE_SHADER_RUN}/${name}.spv
      DEPENDS ${src} ${HAILSTONE_FSR3_HEADERS}
      COMMENT "Compiling shader ${name}"
      VERBATIM)
    list(APPEND outputs ${out})
  endforeach()
  add_custom_target(${target} DEPENDS ${outputs})
  set_property(TARGET ${target} PROPERTY HAILSTONE_SPIRV "${outputs}")
endfunction()
