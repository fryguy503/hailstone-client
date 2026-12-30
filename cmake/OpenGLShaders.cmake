# The OpenGL renderer compiles the shared scene shaders on the player's machine: their text goes into the module.
# Reads the files when CMake runs, and runs it again when one changes.
#   hailstone_shader_text(name file [included files, in the order they are met])
#   VULKAN   the file is one of the Vulkan renderer's: written as GLSL 3.30 and GLSL ES 3.00 take it (below)
#   SKIP ... includes the OpenGL renderer has no use for, or puts in front itself
# One literal a line: MSVC limits the length of each.
function(hailstone_shader_literal variable)
  set(text "${${variable}}")
  string(REPLACE "\\" "\\\\" text "${text}")
  string(REPLACE "\"" "\\\"" text "${text}")
  string(REPLACE "\n" "\\n\"\n\"" text "${text}")
  set(${variable} "${text}" PARENT_SCOPE)
endfunction()
function(hailstone_shader_text name file)
  cmake_parse_arguments(PARSE_ARGV 2 arg "VULKAN;PARTS" "" "SKIP")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/shaders/${file}")
  file(READ "${PROJECT_SOURCE_DIR}/shaders/${file}" text)
  foreach(part IN LISTS arg_UNPARSED_ARGUMENTS)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/shaders/${part}")
    file(READ "${PROJECT_SOURCE_DIR}/shaders/${part}" body)
    get_filename_component(called "${part}" NAME)
    if(called STREQUAL "SMAA.hlsl") # half of its 50 KB are notes, in lines that start with a star
      string(REGEX REPLACE "\n[ \t]*/?\\*[^\n]*" "" body "\n${body}")
    elseif(called MATCHES "^ffx_") # its notes name #include, which the check below would refuse
      string(REGEX REPLACE "//[^\n]*" "" body "${body}")
      # GLSL 3.30 and ES 3.00 do not take an int for a uint by themselves.
      string(REGEX REPLACE "(con[0-9]?\\[[0-9]\\])=0;" "\\1=0u;" body "${body}") # FsrEasuCon's and FsrRcasCon's zeros
    endif()
    string(REPLACE "#include \"${called}\"" "${body}" text "${text}")
  endforeach()
  foreach(part IN LISTS arg_SKIP)
    string(REPLACE "#include \"${part}\"" "" text "${text}")
  endforeach()
  if(text MATCHES "#include")
    message(FATAL_ERROR "shaders/${file} includes a file the OpenGL renderer does not embed")
  endif()
  string(REPLACE "\r" "" text "${text}")
  if(arg_VULKAN)
    # The module names the version and defines HAILSTONE_OPENGL. No binding numbers, storage buffers, push constants or
    # numbered varyings there: a block is a uniform block (all of them are vec4s and mat4s, which std140 lays out as
    # std430 does), and varyings meet by name. GLSL 3.30 does not continue a line either.
    string(REGEX REPLACE "//[^\n]*" "" text "${text}")
    string(REGEX REPLACE "#(version|extension)[^\n]*" "" text "${text}")
    string(REPLACE "layout(push_constant) uniform" "layout(std140) uniform" text "${text}")
    string(REGEX REPLACE "layout\\(std430, set = [0-9], binding = [0-9]\\) readonly buffer" "layout(std140) uniform" text "${text}")
    string(REGEX REPLACE "layout\\(std140, set = [0-9], binding = [0-9]\\) uniform" "layout(std140) uniform" text "${text}")
    string(REGEX REPLACE "layout\\((set = [0-9], )?binding = [0-9]\\) uniform ([A-Z])" "layout(std140) uniform \\2" text "${text}")
    string(REGEX REPLACE "layout\\((set = [0-9], )?binding = [0-9]\\) " "" text "${text}")
    # Two steps: the release containers' older CMake refuses a reference to an optional group that matched nothing.
    string(REGEX REPLACE "layout\\(location = [0-9]+\\) flat (in|out) ([a-z0-9]+ v_)" "flat \\1 \\2" text "${text}")
    string(REGEX REPLACE "layout\\(location = [0-9]+\\) (in|out) ([a-z0-9]+ v_)" "\\1 \\2" text "${text}")
    string(REGEX REPLACE "layout\\(constant_id = [0-9]\\) const" "const" text "${text}") # its default
    # A local `const` there needs a constant value; the Vulkan sources also name values worked out as they run.
    string(REGEX REPLACE "\n([ \t]+)const " "\n\\1" text "${text}")
    # No sample masks either: a multisampled scene uses fixed alpha-to-coverage instead (shaders/coverage.glsl).
    string(REGEX REPLACE "gl_SampleMask\\[0\\] = [^;]*;" "" text "${text}")
    string(REPLACE "gl_VertexIndex" "gl_VertexID" text "${text}")
    string(REPLACE "unpackUnorm4x8" "unpack_unorm4x8" text "${text}") # the module's own, as the next two
    string(REPLACE "textureGather" "gather_corner" text "${text}")
    string(REPLACE "findMSB" "find_msb" text "${text}")
    string(REPLACE "noise2(" "value_noise2(" text "${text}") # GLSL 3.30's name for a function no driver has
    string(REPLACE "\\\n" " " text "${text}")
  endif()
  if(arg_PARTS)
    # MSVC also limits what a literal's lines join to (64 KB): the text in pieces, given to the driver as they are.
    set(body "")
    string(LENGTH "${text}" length)
    set(at 0)
    while(at LESS length)
      string(SUBSTRING "${text}" ${at} 48000 piece)
      string(LENGTH "${piece}" taken)
      math(EXPR end "${at} + ${taken}")
      if(end LESS length) # end it with a whole line
        string(FIND "${piece}" "\n" last REVERSE)
        math(EXPR taken "${last} + 1")
        string(SUBSTRING "${text}" ${at} ${taken} piece)
      endif()
      math(EXPR at "${at} + ${taken}")
      hailstone_shader_literal(piece)
      string(APPEND body "    \"${piece}\",\n")
    endwhile()
    string(TOUPPER "${name}" upper)
    file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/generated/opengl/${name}_shader.h"
      CONTENT "#pragma once\ninline constexpr const char* k@upper@_PARTS[] = {\n@body@};\n" @ONLY)
    return()
  endif()
  hailstone_shader_literal(text)
  string(TOUPPER "${name}" upper)
  string(REPLACE "\"\n\"" "\" \\\n\"" text "${text}")
  file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/generated/opengl/${name}_shader.h"
    CONTENT "#pragma once\n#define HAILSTONE_${upper}_SHADER \"@text@\"\n" @ONLY)
endfunction()
hailstone_shader_text(surface rhi_shared.glsl rhi_atmosphere.glsl rhi_fx.glsl)
# The flora, the lawn and the target ring: the Vulkan renderer's own shaders. lighting.glsl goes in front of the first
# four in the module (MSVC also limits a whole literal, to 64 KB).
hailstone_shader_text(lighting lighting.glsl shadow_filter.glsl classic_light.glsl VULKAN)
# The zone (zone_passes.inc), with lighting.glsl in front of the two that start from it.
hailstone_shader_text(zone_vert zone.vert detail_fade.glsl zone_motion.glsl scene_clip.glsl VULKAN
                      SKIP lighting.glsl motion.glsl far_steady.glsl)
hailstone_shader_text(zone_frag zone.frag coverage.glsl sample_coverage.glsl weather.glsl puddle_cover.glsl zone_surface.glsl detail_fade.glsl
                      ao_share.glsl zone_textures.glsl light_grid.glsl VULKAN PARTS
                      SKIP lighting.glsl motion.glsl texture_indexing.glsl ground_rings.glsl far_steady.glsl)
hailstone_shader_text(zone_depth zone_depth.frag coverage.glsl sample_coverage.glsl zone_textures.glsl VULKAN
                      SKIP lighting.glsl texture_indexing.glsl)
hailstone_shader_text(zone_shadow_vert zone_shadow.vert zone_motion.glsl VULKAN SKIP lighting.glsl)
hailstone_shader_text(zone_shadow_frag zone_shadow.frag zone_textures.glsl VULKAN SKIP texture_indexing.glsl)
hailstone_shader_text(zone_point_shadow_vert zone_point_shadow.vert zone_motion.glsl VULKAN SKIP lighting.glsl)
hailstone_shader_text(zone_point_shadow_frag zone_point_shadow.frag zone_textures.glsl VULKAN SKIP texture_indexing.glsl)
hailstone_shader_text(zone_mirror_vert zone_mirror.vert VULKAN)
hailstone_shader_text(zone_mirror_frag zone_mirror.frag zone_textures.glsl VULKAN SKIP texture_indexing.glsl)
# The world's objects (object_passes.inc): doors and ground objects, with lighting.glsl in front of object.frag.
hailstone_shader_text(object_vert object.vert scene_clip.glsl VULKAN SKIP motion.glsl)
hailstone_shader_text(object_frag object.frag coverage.glsl sample_coverage.glsl weather.glsl puddle_cover.glsl zone_surface.glsl
                      ao_share.glsl object_textures.glsl light_grid.glsl local_light.glsl equipment_surface.glsl VULKAN PARTS
                      SKIP lighting.glsl motion.glsl texture_indexing.glsl ground_rings.glsl)
hailstone_shader_text(object_shadow_vert object_shadow.vert VULKAN)
hailstone_shader_text(object_shadow_frag object_shadow.frag object_textures.glsl VULKAN SKIP texture_indexing.glsl)
hailstone_shader_text(object_point_shadow_vert object_point_shadow.vert VULKAN SKIP lighting.glsl)
hailstone_shader_text(object_point_shadow_frag object_point_shadow.frag object_textures.glsl VULKAN SKIP texture_indexing.glsl)
hailstone_shader_text(object_mirror_vert object_mirror.vert VULKAN)
hailstone_shader_text(object_mirror_frag dynamic_mirror.frag object_textures.glsl VULKAN SKIP texture_indexing.glsl)
# The characters (actor_passes.inc), with lighting.glsl in front of the shaders that include it.
hailstone_shader_text(actor_vert actor.vert actor_view.glsl actor_bones.glsl scene_clip.glsl VULKAN SKIP motion.glsl)
hailstone_shader_text(actor_frag actor.frag carried_even.glsl coverage.glsl sample_coverage.glsl weather.glsl
                      puddle_cover.glsl preview_alpha.glsl zone_surface.glsl actor_lava.glsl ao_share.glsl actor_view.glsl
                      actor_surface.glsl actor_textures.glsl light_grid.glsl local_light.glsl actor_lamps.glsl
                      equipment_surface.glsl VULKAN PARTS SKIP lighting.glsl motion.glsl texture_indexing.glsl)
hailstone_shader_text(actor_shadow_vert actor_shadow.vert actor_view.glsl actor_bones.glsl VULKAN)
hailstone_shader_text(actor_shadow_frag actor_shadow.frag actor_surface.glsl actor_view.glsl actor_textures.glsl
                      VULKAN SKIP lighting.glsl texture_indexing.glsl)
hailstone_shader_text(actor_point_shadow_vert actor_point_shadow.vert actor_view.glsl actor_bones.glsl
                      VULKAN SKIP lighting.glsl)
hailstone_shader_text(actor_point_shadow_frag actor_point_shadow.frag actor_surface.glsl actor_view.glsl
                      actor_textures.glsl VULKAN SKIP lighting.glsl texture_indexing.glsl)
hailstone_shader_text(actor_mirror_vert actor_mirror.vert actor_view.glsl actor_bones.glsl VULKAN)
hailstone_shader_text(actor_mirror_frag actor_mirror.frag actor_view.glsl actor_textures.glsl
                      VULKAN SKIP texture_indexing.glsl)
hailstone_shader_text(flora_vert flora.vert scene_clip.glsl VULKAN SKIP lighting.glsl motion.glsl)
hailstone_shader_text(flora_frag flora.frag ao_share.glsl blade_shadow.glsl VULKAN SKIP lighting.glsl motion.glsl coverage.glsl texture_indexing.glsl)
hailstone_shader_text(lawn_vert lawn.vert lawn_shape.glsl scene_clip.glsl VULKAN SKIP lighting.glsl motion.glsl)
hailstone_shader_text(lawn_frag lawn.frag ao_share.glsl blade_shadow.glsl VULKAN SKIP lighting.glsl motion.glsl)
hailstone_shader_text(ring_vert target_ring.vert scene_clip.glsl VULKAN)
hailstone_shader_text(ring_frag target_ring.frag ring_look.glsl VULKAN SKIP reactive.glsl)
hailstone_shader_text(particle_vert particle.vert scene_clip.glsl VULKAN)
hailstone_shader_text(particle_frag particle.frag preview_alpha.glsl VULKAN SKIP lighting.glsl texture_indexing.glsl reactive.glsl)
# The sky, its clouds and the passes after the scene.
hailstone_shader_text(atmosphere_vert atmosphere.vert sky_scatter.glsl VULKAN)
hailstone_shader_text(atmosphere_frag atmosphere.frag sky_scatter.glsl VULKAN)
hailstone_shader_text(clouds clouds.comp VULKAN SKIP cloud_mask.glsl)
hailstone_shader_text(cloud_noise cloud_noise.comp VULKAN)
hailstone_shader_text(reverse rhi_reverse.frag VULKAN)
hailstone_shader_text(ao ao.frag ao_kernel.glsl ao_depth_mips.glsl ao_half.glsl ao_pack.glsl VULKAN)
hailstone_shader_text(post post.frag ao_blur.glsl ao_half.glsl ao_pack.glsl classic_light.glsl half.glsl indirect.glsl VULKAN
                      SKIP zone_fog_over.glsl far_steady.glsl far_skip_tap.glsl)
hailstone_shader_text(sky_cover sky_cover.frag VULKAN)
hailstone_shader_text(sun_shafts sun_shafts.frag VULKAN)
hailstone_shader_text(zone_fog zone_fog.frag zone_fog_span.glsl VULKAN)
hailstone_shader_text(zone_fog_up zone_fog_up.frag zone_fog_over.glsl VULKAN)
hailstone_shader_text(bloom_down bloom_down.frag bloom_filter.glsl half.glsl VULKAN)
hailstone_shader_text(bloom_up bloom_up.frag bloom_filter.glsl half.glsl VULKAN)
hailstone_shader_text(smaa_common smaa_common.glsl ../third_party/smaa/SMAA.hlsl VULKAN)
hailstone_shader_text(smaa_edges smaa_edges.frag VULKAN SKIP smaa_common.glsl)
hailstone_shader_text(smaa_weights smaa_weights.frag VULKAN SKIP smaa_common.glsl)
hailstone_shader_text(smaa_blend smaa_blend.frag VULKAN SKIP smaa_common.glsl)
# FSR 1 (post_passes.inc), for a scene below the window's size.
hailstone_shader_text(fsr_easu fsr_easu.frag ../third_party/fsr1/ffx_a.h ../third_party/fsr1/ffx_fsr1.h VULKAN PARTS)
hailstone_shader_text(fsr_rcas fsr_rcas.frag ../third_party/fsr1/ffx_a.h ../third_party/fsr1/ffx_fsr1.h VULKAN PARTS)
hailstone_shader_text(hud_cache hud_cache.frag VULKAN)
