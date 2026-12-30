include("${CMAKE_CURRENT_LIST_DIR}/SpirvCross.cmake")

# The shared source for these passes is the Vulkan GLSL. Use the actual
# SPIR-V outputs (including each preset) and ship only bytecode in the DLL.
function(hailstone_dx12_shaders target)
  hailstone_spirv_cross(cross cross_dependency)
  set(dir "${PROJECT_BINARY_DIR}/generated/dx12")
  set(passes rhi_reverse rhi_reverse_ms ao post sky_cover sun_shafts temporal_camera clouds cloud_noise sky_lut atmosphere atmosphere_vs bloom_down bloom_up smaa_blend fsr_easu fsr_rcas taa_camera target_ring_conventional target_ring_vs
              flora_portable flora_vs lawn_portable lawn_vs hud_cache clouds_masked cloud_mask lawn_cull lawn_cull_ms)
  foreach(preset low medium high ultra)
    list(APPEND passes smaa_edges_${preset} smaa_weights_${preset})
  endforeach()
  # The portable G-buffer has conventional depth and no per-actor velocities.
  hailstone_compile_shader(taa_camera.frag shaders/taa_resolve.frag -DHAILSTONE_CAMERA_MOTION=1)
  hailstone_compile_shader(rhi_reverse.frag shaders/rhi_reverse.frag)
  hailstone_compile_shader(rhi_reverse_ms.frag shaders/rhi_reverse.frag -DHAILSTONE_MSAA_DEPTH=1)
  hailstone_compile_shader(temporal_camera.frag shaders/temporal_prep.frag -DHAILSTONE_CAMERA_MOTION=1)
  # The target ring writes the portable scene's conventional depth.
  hailstone_compile_shader(target_ring_conventional.frag shaders/target_ring.frag -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  hailstone_compile_shader(target_ring_conventional.vert shaders/target_ring.vert -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  # The flora: its pictures as a fixed array with one sampler (shader model 5.1), and the classic scene's display
  # values. The vertex shaders are the Vulkan renderer's own, the lamps' shadows looked up once a plant from the lamp
  # map (t4 space1). HAILSTONE_CONVENTIONAL_DEPTH, here and for the zone, the objects, the characters and the particles:
  # their depth worked out without the rounding of a zone's far coordinates (shaders/scene_clip.glsl).
  hailstone_compile_shader(flora_portable.frag shaders/flora.frag -DHAILSTONE_FLORA_TEXTURES=64
                           -DHAILSTONE_DISPLAY_CLASSIC=1)
  hailstone_compile_shader(lawn_portable.frag shaders/lawn.frag -DHAILSTONE_DISPLAY_CLASSIC=1)
  hailstone_compile_shader(flora_portable.vert shaders/flora.vert -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  hailstone_compile_shader(lawn_portable.vert shaders/lawn.vert -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  # The sky reads the scattering table as Vulkan's does (Vulkan's own atmosphere.frag / .vert and sky_lut.comp), and
  # marches its clouds over the whole image: no sky mask, so the clouds' variant without one.
  hailstone_compile_shader(clouds_unmasked.comp shaders/clouds.comp -DHAILSTONE_NO_CLOUD_MASK=1)
  # Where the zone's depth pre-pass is drawn, the clouds only where sky shows, as Vulkan's: clouds.comp as it is
  # (clouds_masked) over cloud_mask.comp's tiles, made from the module's conventional depth.
  hailstone_compile_shader(cloud_mask_conventional.comp shaders/cloud_mask.comp -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  # Skipping hidden grass, over the module's conventional depth: one sample, or every sample of each pixel.
  hailstone_compile_shader(lawn_cull_conventional.comp shaders/lawn_cull.comp -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  hailstone_compile_shader(lawn_cull_ms_conventional.comp shaders/lawn_cull.comp -DHAILSTONE_CONVENTIONAL_DEPTH=1
                           -DHAILSTONE_MSAA_DEPTH=1)
  foreach(pass IN LISTS passes)
    set(model 50)
    set(flatten)
    set(input "${HAILSTONE_SHADER_OUT}/${pass}.frag.spv")
    set(profile ps_5_0)
    if(pass MATCHES "^(post|temporal_camera)$")
      # Cross gates integer gathers on SM 6.7. These shaders only use
      # GatherRed on the packed AO buffer, which FXC also accepts on 5.0.
      set(model 67)
      set(flatten COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${dir}/${pass}.hlsl"
          -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/D3D12Space.cmake")
    elseif(pass STREQUAL "clouds")
      set(input "${HAILSTONE_SHADER_OUT}/clouds_unmasked.comp.spv")
      set(profile cs_5_0)
    elseif(pass STREQUAL "clouds_masked")
      set(input "${HAILSTONE_SHADER_OUT}/clouds.comp.spv")
      set(profile cs_5_0)
    elseif(pass STREQUAL "cloud_mask")
      set(input "${HAILSTONE_SHADER_OUT}/cloud_mask_conventional.comp.spv")
      set(profile cs_5_0)
    elseif(pass MATCHES "^lawn_cull")
      set(input "${HAILSTONE_SHADER_OUT}/${pass}_conventional.comp.spv")
      set(profile cs_5_0)
    elseif(pass MATCHES "^cloud")
      set(input "${HAILSTONE_SHADER_OUT}/${pass}.comp.spv")
      set(profile cs_5_0)
    elseif(pass STREQUAL "sky_lut")
      set(input "${HAILSTONE_SHADER_OUT}/sky_lut.comp.spv")
      set(profile cs_5_0)
    elseif(pass STREQUAL "atmosphere")
      set(input "${HAILSTONE_SHADER_OUT}/atmosphere.frag.spv")
    elseif(pass STREQUAL "atmosphere_vs")
      set(input "${HAILSTONE_SHADER_OUT}/atmosphere.vert.spv")
      set(profile vs_5_0)
    elseif(pass STREQUAL "target_ring_vs")
      set(input "${HAILSTONE_SHADER_OUT}/target_ring_conventional.vert.spv")
      set(profile vs_5_0)
    elseif(pass MATCHES "^(flora|lawn)_")
      # Register spaces (the shadow map is set 1) and the pictures' array index need shader model 5.1.
      set(model 51)
      set(profile ps_5_1)
      if(pass MATCHES "_vs$")
        string(REGEX REPLACE "_vs$" "" stage "${pass}")
        set(input "${HAILSTONE_SHADER_OUT}/${stage}_portable.vert.spv")
        set(profile vs_5_1)
      endif()
    endif()
    set(source "${dir}/${pass}.hlsl")
    set(output "${dir}/${pass}.h")
    add_custom_command(OUTPUT "${output}" BYPRODUCTS "${source}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}"
      COMMAND "${cross}" "${input}" --hlsl --shader-model ${model} --force-zero-initialized-variables --output "${source}"
      ${flatten}
      COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${source}" -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/D3D12Warnings.cmake"
      COMMAND "${HAILSTONE_FXC}" /nologo /T ${profile} /E main /O3 /Vn dxbc_${pass} /Fh "${output}" "${source}"
      DEPENDS "${input}" "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/D3D12Space.cmake"
              "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/D3D12Warnings.cmake" ${cross_dependency} "${HAILSTONE_FXC}"
      COMMENT "Converting ${pass} to Direct3D bytecode"
      VERBATIM)
    target_sources(${target} PRIVATE "${output}")
  endforeach()
  # The characters (render/d3d12/actor_pipelines.inc): the Vulkan renderer's actor shaders with their textures as an
  # array of images (HAILSTONE_ACTOR_IMAGES, rhi::Actors::kMaxTextures) and one sampler and the classic scene's display
  # values, at shader model 5.1 (register
  # spaces, the images' array). One translation each; actor.frag's specialisation constants (SPIRV-Cross's
  # SPIRV_CROSS_CONSTANT_ID_n) are set per variant with FXC's /D, as ActorRenderer::create_pipelines sets them: 0 the
  # opaque pass's coverage, 1 the scene's samples, 2 the additive pass, 4 Character Lamp Light's records (kLampSum), 6
  # the pass (ao_share.glsl kScenePass: 0 opaque, 1 blended, 2 additive; here as for the zone and the objects).
  # Each entry: the bytecode's name, the translation, the profile, then the defines.
  # HAILSTONE_SHADOW_LEVEL_ZERO: its shadow comparisons at level zero, which FXC takes in the lamps' loops.
  hailstone_compile_shader(actor_portable.frag shaders/actor.frag -DHAILSTONE_ACTOR_IMAGES=4096
                           -DHAILSTONE_DISPLAY_CLASSIC=1 -DHAILSTONE_SHADOW_LEVEL_ZERO=1)
  hailstone_compile_shader(actor_shadow_portable.frag shaders/actor_shadow.frag -DHAILSTONE_ACTOR_IMAGES=4096)
  hailstone_compile_shader(actor_mirror_portable.frag shaders/actor_mirror.frag -DHAILSTONE_ACTOR_IMAGES=4096)
  # The lights' shadow cubes (rhi::Actors::lamp_faces): actor_point_shadow.frag with the images, its vertex shader with
  # clip y turned up (HAILSTONE_CLIP_Y_UP), as the zone's.
  hailstone_compile_shader(actor_point_shadow_portable.frag shaders/actor_point_shadow.frag
                           -DHAILSTONE_ACTOR_IMAGES=4096)
  hailstone_compile_shader(actor_point_shadow_portable.vert shaders/actor_point_shadow.vert -DHAILSTONE_CLIP_Y_UP=1)
  hailstone_compile_shader(actor_portable.vert shaders/actor.vert -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  set(actor_entries
    "actor_vs actor_portable.vert vs_5_1" "actor_shadow_vs actor_shadow.vert vs_5_1" "actor_mirror_vs actor_mirror.vert vs_5_1"
    "actor_shadow_ps actor_shadow_portable.frag ps_5_1" "actor_mirror_ps actor_mirror_portable.frag ps_5_1"
    "actor_point_vs actor_point_shadow_portable.vert vs_5_1" "actor_point_ps actor_point_shadow_portable.frag ps_5_1")
  foreach(lamps 0 1)
    set(suffix)
    set(lamp_define)
    if(lamps)
      set(suffix _lamps)
      set(lamp_define /DSPIRV_CROSS_CONSTANT_ID_4=true)
    endif()
    list(APPEND actor_entries
      "actor_opaque1${suffix} actor_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_1=1 ${lamp_define}"
      "actor_opaque2${suffix} actor_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_0=true /DSPIRV_CROSS_CONSTANT_ID_1=2 ${lamp_define}"
      "actor_opaque4${suffix} actor_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_0=true /DSPIRV_CROSS_CONSTANT_ID_1=4 ${lamp_define}"
      "actor_blended${suffix} actor_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_6=1 ${lamp_define}"
      "actor_additive${suffix} actor_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_2=true /DSPIRV_CROSS_CONSTANT_ID_6=2 ${lamp_define}")
  endforeach()
  # The zone (render/d3d12/zone_pipelines.inc), the same way: zone.frag's textures as an array of images
  # (HAILSTONE_ZONE_IMAGES) and one sampler, the classic scene's display values, its shadow comparisons at level zero.
  # Its constants as ZoneRenderer::create_pipelines sets them: 0 the opaque pass's coverage, 1 the scene's samples (a
  # level of detail's fade shares them out in every pass); 2 and 3 the light pass's (Coarse Lamp Light, one sample
  # alone): kLightOnly in zone_light1, built from zone.frag without its sample mask (HAILSTONE_ZONE_LIGHT, as Vulkan's
  # zone_light.frag: a shader that writes one is shaded at 1 x 1), and kLightFetched in zone_fetched1. That build
  # leaves the classic lighting out, so it names the inputs only that reads (HAILSTONE_ALL_ZONE_INPUTS, below).
  # HAILSTONE_FXC (zone.frag, zone_depth.frag): what FXC compiles badly written another way, the same picture: the
  # isometric cut's dither from its bits rather than a local table, the terrain detail's three corners without a
  # loop over a local array (FXC keeps both in indexable memory), the texture slots not marked non-uniform.
  hailstone_compile_shader(zone_portable.frag shaders/zone.frag -DHAILSTONE_ZONE_IMAGES=4096
                           -DHAILSTONE_DISPLAY_CLASSIC=1 -DHAILSTONE_SHADOW_LEVEL_ZERO=1 -DHAILSTONE_FXC=1)
  hailstone_compile_shader(zone_light_portable.frag shaders/zone.frag -DHAILSTONE_ZONE_IMAGES=4096
                           -DHAILSTONE_DISPLAY_CLASSIC=1 -DHAILSTONE_SHADOW_LEVEL_ZERO=1 -DHAILSTONE_ZONE_LIGHT=1
                           -DHAILSTONE_ALL_ZONE_INPUTS=1 -DHAILSTONE_FXC=1)
  hailstone_compile_shader(zone_shadow_portable.frag shaders/zone_shadow.frag -DHAILSTONE_ZONE_IMAGES=4096)
  hailstone_compile_shader(zone_mirror_portable.frag shaders/zone_mirror.frag -DHAILSTONE_ZONE_IMAGES=4096)
  # The depth pre-pass's pixels (ZoneRenderer::draw_depth): zone_depth.frag with the zone's images, its coverage as
  # the opaque pass's (constant 0 over 1, the scene's samples), so an edge covers the same samples in both. It takes
  # all of zone.vert's outputs that zone.frag takes (HAILSTONE_ALL_ZONE_INPUTS): Direct3D 12 refuses a pipeline whose
  # pixel shader's inputs do not line up with its vertex shader's outputs.
  hailstone_compile_shader(zone_depth_portable.frag shaders/zone_depth.frag -DHAILSTONE_ZONE_IMAGES=4096
                           -DHAILSTONE_ALL_ZONE_INPUTS=1 -DHAILSTONE_FXC=1)
  # The zone lights' shadow cubes (render/point_shadows.h, rhi::Zone::lamp_faces): zone_point_shadow.frag with the zone's
  # images, and its vertex shader with clip y turned up (HAILSTONE_CLIP_Y_UP), so a face's rows lie as Vulkan's do.
  hailstone_compile_shader(zone_point_shadow_portable.frag shaders/zone_point_shadow.frag -DHAILSTONE_ZONE_IMAGES=4096)
  hailstone_compile_shader(zone_point_shadow_portable.vert shaders/zone_point_shadow.vert -DHAILSTONE_CLIP_Y_UP=1)
  hailstone_compile_shader(zone_portable.vert shaders/zone.vert -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  list(APPEND actor_entries
    "zone_point_vs zone_point_shadow_portable.vert vs_5_1" "zone_point_ps zone_point_shadow_portable.frag ps_5_1"
    "zone_vs zone_portable.vert vs_5_1" "zone_shadow_vs zone_shadow.vert vs_5_1" "zone_mirror_vs zone_mirror.vert vs_5_1"
    "zone_shadow_ps zone_shadow_portable.frag ps_5_1" "zone_mirror_ps zone_mirror_portable.frag ps_5_1"
    "zone_light1 zone_light_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_2=true /DSPIRV_CROSS_CONSTANT_ID_1=1"
    "zone_fetched1 zone_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_3=true /DSPIRV_CROSS_CONSTANT_ID_1=1")
  # The world's objects (render/d3d12/object_pipelines.inc), the same way: object.frag's textures as an array of images
  # (HAILSTONE_OBJECT_IMAGES) and one sampler, the classic scene's display values, its shadow comparisons at level zero;
  # its constants as ObjectRenderer::create_pipelines sets them: 0 the opaque pass's coverage over 1, the scene's
  # samples (read by the coverage alone). The reflection's pixels are dynamic_mirror.frag's.
  hailstone_compile_shader(object_portable.frag shaders/object.frag -DHAILSTONE_OBJECT_IMAGES=4096
                           -DHAILSTONE_DISPLAY_CLASSIC=1 -DHAILSTONE_SHADOW_LEVEL_ZERO=1)
  hailstone_compile_shader(object_shadow_portable.frag shaders/object_shadow.frag -DHAILSTONE_OBJECT_IMAGES=4096)
  hailstone_compile_shader(object_mirror_portable.frag shaders/dynamic_mirror.frag -DHAILSTONE_OBJECT_IMAGES=4096)
  hailstone_compile_shader(object_point_shadow_portable.frag shaders/object_point_shadow.frag
                           -DHAILSTONE_OBJECT_IMAGES=4096)
  hailstone_compile_shader(object_point_shadow_portable.vert shaders/object_point_shadow.vert -DHAILSTONE_CLIP_Y_UP=1)
  hailstone_compile_shader(object_portable.vert shaders/object.vert -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  list(APPEND actor_entries
    "object_point_vs object_point_shadow_portable.vert vs_5_1" "object_point_ps object_point_shadow_portable.frag ps_5_1"
    "object_vs object_portable.vert vs_5_1" "object_shadow_vs object_shadow.vert vs_5_1"
    "object_mirror_vs object_mirror.vert vs_5_1" "object_shadow_ps object_shadow_portable.frag ps_5_1"
    "object_mirror_ps object_mirror_portable.frag ps_5_1"
    "object_opaque1 object_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_1=1"
    "object_opaque2 object_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_0=true /DSPIRV_CROSS_CONSTANT_ID_1=2"
    "object_opaque4 object_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_0=true /DSPIRV_CROSS_CONSTANT_ID_1=4"
    "object_blended object_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_6=1"
    "object_additive object_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_6=2")
  # The particles (render/d3d12/particle_pipelines.inc): particle.frag's textures as an array of images
  # (HAILSTONE_PARTICLE_IMAGES, rhi::Particles::kMaxTextures) and one sampler, the classic scene's display values, and
  # the module's conventional depth turned round against the reverse-Z copy it reads.
  hailstone_compile_shader(particle_portable.frag shaders/particle.frag -DHAILSTONE_PARTICLE_IMAGES=4096
                           -DHAILSTONE_DISPLAY_CLASSIC=1 -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  hailstone_compile_shader(particle_portable.vert shaders/particle.vert -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  list(APPEND actor_entries "particle_vs particle_portable.vert vs_5_1" "particle_ps particle_portable.frag ps_5_1")
  foreach(samples 1 2 4)
    set(coverage)
    if(samples GREATER 1)
      set(coverage /DSPIRV_CROSS_CONSTANT_ID_0=true)
    endif()
    list(APPEND actor_entries
      "zone_opaque${samples} zone_portable.frag ps_5_1 ${coverage} /DSPIRV_CROSS_CONSTANT_ID_1=${samples}"
      "zone_blended${samples} zone_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_1=${samples} /DSPIRV_CROSS_CONSTANT_ID_6=1"
      "zone_additive${samples} zone_portable.frag ps_5_1 /DSPIRV_CROSS_CONSTANT_ID_1=${samples} /DSPIRV_CROSS_CONSTANT_ID_6=2"
      "zone_depth${samples} zone_depth_portable.frag ps_5_1 ${coverage} /DSPIRV_CROSS_CONSTANT_ID_1=${samples}")
  endforeach()
  # The name plates' text (render/d3d12/backend.cpp, Pipelines::plate): the Vulkan renderer's plate_depth.vert and
  # plate_depth.frag, the latter with the module's conventional scene depth, single- or multisampled. Their descriptor
  # sets become register spaces (shader model 5.1), which the module's root signature gives them beside its own.
  hailstone_compile_shader(plate_depth_conventional.frag shaders/plate_depth.frag -DHAILSTONE_CONVENTIONAL_DEPTH=1)
  hailstone_compile_shader(plate_depth_conventional_ms.frag shaders/plate_depth.frag -DHAILSTONE_CONVENTIONAL_DEPTH=1
                           -DHAILSTONE_MSAA_DEPTH=1)
  list(APPEND actor_entries "plate_vs plate_depth.vert vs_5_1" "plate_ps plate_depth_conventional.frag ps_5_1"
       "plate_ms_ps plate_depth_conventional_ms.frag ps_5_1")
  # The zone's shaders through DXC where it is found (HAILSTONE_DXC: the Windows SDK's, or a native build on the
  # machine that builds, which signs its output too): translated at shader model 6.0 and compiled to DXIL, every zone
  # pipeline's shaders together (Direct3D 12 takes no pipeline that mixes DXBC and DXIL), under the same names
  # (dxbc_zone_*), so the module's code is the same; it then asks for shader model 6.0 (HAILSTONE_ZONE_DXIL). FXC's
  # code for zone.frag's heaviest paths took twice Vulkan's GPU time (docs/todo.md). SPIRV-Cross shifts literal ones
  # (Wambig-lit-shift), as it means to.
  if(HAILSTONE_DXC)
    target_compile_definitions(${target} PRIVATE HAILSTONE_ZONE_DXIL=1)
  endif()
  set(translated)
  foreach(entry IN LISTS actor_entries)
    string(STRIP "${entry}" entry)
    string(REPLACE " " ";" entry "${entry}")
    list(POP_FRONT entry pass stage profile)
    string(REPLACE "." "_" translation "${stage}")
    set(model 51)
    set(dxil OFF)
    if(HAILSTONE_DXC AND pass MATCHES "^zone_")
      set(dxil ON)
      set(model 60)
      string(APPEND translation "_sm6")
    endif()
    set(source "${dir}/${translation}.hlsl")
    if(NOT translation IN_LIST translated)
      list(APPEND translated "${translation}")
      add_custom_command(OUTPUT "${source}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}"
        COMMAND "${cross}" "${HAILSTONE_SHADER_OUT}/${stage}.spv" --hlsl --shader-model ${model}
                --force-zero-initialized-variables --output "${source}"
        COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${source}" -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/D3D12Warnings.cmake"
        DEPENDS "${HAILSTONE_SHADER_OUT}/${stage}.spv" "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/D3D12Warnings.cmake"
                ${cross_dependency}
        COMMENT "Translating ${stage} for Direct3D"
        VERBATIM)
    endif()
    set(output "${dir}/${pass}.h")
    if(dxil)
      string(REPLACE "_5_1" "_6_0" profile "${profile}")
      string(REPLACE "/D" "-D" defines "${entry}")
      add_custom_command(OUTPUT "${output}"
        COMMAND "${HAILSTONE_DXC}" -nologo -T ${profile} -E main -O3 -Wno-ambig-lit-shift ${defines}
                -Vn dxbc_${pass} -Fh "${output}" "${source}"
        DEPENDS "${source}" "${HAILSTONE_DXC}"
        COMMENT "Converting ${pass} to DXIL"
        VERBATIM)
    else()
      add_custom_command(OUTPUT "${output}"
        COMMAND "${HAILSTONE_FXC}" /nologo /T ${profile} /E main /O3 ${entry} /Vn dxbc_${pass} /Fh "${output}"
                "${source}"
        DEPENDS "${source}" "${HAILSTONE_FXC}"
        COMMENT "Converting ${pass} to Direct3D bytecode"
        VERBATIM)
    endif()
    target_sources(${target} PRIVATE "${output}")
  endforeach()
  # The scene's own shaders: output, profile, entry point, then options. Water, fire and spells are long noise and march
  # loops that FXC's full optimisation unrolls for seconds each.
  set(hlsl "${PROJECT_SOURCE_DIR}/src/render/d3d12/surface.hlsl")
  set(loops "/O1 /Gfp")
  set(entries
    "classic_vs vs_5_0 vertex /O3" "classic_ps ps_5_0 pixel /O3" "classic_cut ps_5_0 cutout /O3"
    "shadow_vs vs_5_0 shadowVertex /O3" "shadow_cut_vs vs_5_0 maskedVertex /O3" "shadow_cut_ps ps_5_0 shadowCutout /O3"
    "surface_vs vs_5_0 surfaceVertex /O3" "surface_ps ps_5_0 surfacePixel /O3" "surface_cut ps_5_0 surfaceCutout /O3"
    "water_ps ps_5_0 waterPixel ${loops} /DHAILSTONE_WATER_CAPTURE"
    "water_ms_ps ps_5_0 waterPixel ${loops} /DHAILSTONE_WATER_CAPTURE /DHAILSTONE_MSAA_WATER"
    "fire_ps ps_5_0 firePixel ${loops}" "spell_ps ps_5_0 spellPixel ${loops}"
    "screen_vs vs_5_0 screenVertex /O3" "screen_ps ps_5_0 screenPixel /O3"
    "screen_ms_ps ps_5_0 screenPixel /O3 /DHAILSTONE_MSAA_POST")
  foreach(entry IN LISTS entries)
    string(REPLACE " " ";" entry "${entry}")
    list(POP_FRONT entry pass profile function)
    set(output "${dir}/${pass}.h")
    add_custom_command(OUTPUT "${output}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}"
      COMMAND "${HAILSTONE_FXC}" /nologo /Ges /T ${profile} /E ${function} ${entry} /I "${PROJECT_SOURCE_DIR}/shaders"
              /Vn dxbc_${pass} /Fh "${output}" "${hlsl}"
      DEPENDS "${hlsl}" shaders/rhi_shared.glsl shaders/rhi_atmosphere.glsl shaders/rhi_fx.glsl
              "${HAILSTONE_FXC}"
      COMMENT "Compiling ${function} (${pass}) to Direct3D bytecode"
      VERBATIM)
    target_sources(${target} PRIVATE "${output}")
  endforeach()
  target_include_directories(${target} PRIVATE "${HAILSTONE_SMAA_DIR}")
endfunction()
