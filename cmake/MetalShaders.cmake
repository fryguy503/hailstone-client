# Build the translator separately from the renderer. It needs SPIRV-Cross's
# reflection API to recover Metal resource slots and size runtime arrays.
function(hailstone_metal_shaders target)
  find_program(HAILSTONE_XCRUN xcrun REQUIRED)
  foreach(tool metal metallib)
    execute_process(COMMAND "${HAILSTONE_XCRUN}" --sdk macosx --find ${tool}
      RESULT_VARIABLE status OUTPUT_QUIET ERROR_QUIET)
    if(NOT status EQUAL 0)
      message(FATAL_ERROR "HAILSTONE_RENDER_METAL needs Xcode's Metal toolchain (${tool})")
    endif()
  endforeach()

  include(FetchContent)
  FetchContent_Declare(spirv_cross
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Cross.git
    GIT_TAG d8e3e2b141b8c8a167b2e3984736a6baacff316c # vulkan-sdk-1.4.321.0, as for Direct3D
    GIT_SUBMODULES ""
    SYSTEM)
  foreach(option CLI ENABLE_TESTS ENABLE_HLSL ENABLE_CPP ENABLE_REFLECT ENABLE_C_API ENABLE_UTIL)
    set(SPIRV_CROSS_${option} OFF CACHE BOOL "" FORCE)
  endforeach()
  set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(spirv_cross)
  set_target_properties(spirv-cross-core spirv-cross-glsl spirv-cross-msl PROPERTIES CXX_STANDARD 17)
  add_executable(hailstone_msl tools/metal/shaders.cpp)
  target_include_directories(hailstone_msl PRIVATE src)
  target_link_libraries(hailstone_msl PRIVATE spirv-cross-msl)
  target_compile_options(hailstone_msl PRIVATE ${HAILSTONE_WARNINGS})

  # Depend on the actual output list, including motion, preview and all
  # compute permutations. The probes and the optional ray query pass
  # require Vulkan extensions outside the Metal module's device features.
  set(spirv)
  foreach(group hailstone_shaders hailstone_actor_preview_shader hailstone_zone_light_shader
                hailstone_actor_solid_shader hailstone_object_solid_shader hailstone_point_shadow_layer_shaders
                hailstone_post_fused_shader hailstone_bloom_down_shader hailstone_bloom_up_shader
                hailstone_tile_zone_light_shader
                hailstone_fsr3_shaders hailstone_smaa_shaders)
    get_target_property(outputs ${group} HAILSTONE_SPIRV)
    list(APPEND spirv ${outputs})
  endforeach()
  list(REMOVE_ITEM spirv "${HAILSTONE_SHADER_OUT}/ray_lighting.comp.spv")
  set(dir "${PROJECT_BINARY_DIR}/generated/metal")
  set(sources)
  foreach(input IN LISTS spirv ITEMS imgui.vert.spv imgui.frag.spv)
    get_filename_component(stem "${input}" NAME_WLE)
    string(REPLACE "." "_" name "${stem}")
    list(APPEND sources "${dir}/hs_${name}.metal")
    if(name MATCHES "_vert$")
      list(APPEND sources "${dir}/hs_${name}_flip.metal")
    endif()
  endforeach()
  set(header "${dir}/metal_shaders.h")
  add_custom_command(OUTPUT "${header}" ${sources}
    COMMAND hailstone_msl "${dir}" "${imgui_vulkan_backend}" "${HAILSTONE_SHADER_HALF}" ${spirv}
    DEPENDS hailstone_msl "${imgui_vulkan_backend}" ${spirv}
    COMMENT "Translating the scene and UI shaders to Metal"
    VERBATIM)
  # The optional converter consumes zone_visibility.comp's draw list directly on Metal.
  list(APPEND sources "${PROJECT_SOURCE_DIR}/src/render/metal/zone_icb.metal")
  set(objects)
  foreach(source IN LISTS sources)
    get_filename_component(stem "${source}" NAME_WLE)
    set(object "${dir}/${stem}.air")
    add_custom_command(OUTPUT "${object}"
      COMMAND "${HAILSTONE_XCRUN}" --sdk macosx metal -std=metal3.1 -mmacosx-version-min=14.0
              -c "${source}" -o "${object}"
      DEPENDS "${source}" VERBATIM)
    list(APPEND objects "${object}")
  endforeach()
  set(library "${HAILSTONE_SHADER_OUT}/hailstone.metallib")
  set(runtime "${HAILSTONE_SHADER_RUN}/hailstone.metallib")
  add_custom_command(OUTPUT "${library}" "${runtime}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${HAILSTONE_SHADER_OUT}" "${HAILSTONE_SHADER_RUN}"
    COMMAND "${HAILSTONE_XCRUN}" --sdk macosx metallib ${objects} -o "${library}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${library}" "${runtime}"
    DEPENDS ${objects} VERBATIM)
  add_custom_target(hailstone_metal_shaders DEPENDS "${library}" "${runtime}" "${header}")
  add_dependencies(${target} hailstone_metal_shaders)
  target_include_directories(${target} PRIVATE "${dir}")
  install(FILES "${library}" DESTINATION shaders)
endfunction()
