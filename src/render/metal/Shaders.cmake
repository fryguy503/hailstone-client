# Compile the same SPIR-V as the portable Vulkan path. Descriptor sets 0 and 1
# use distinct Metal indices within each of the buffer, texture and sampler tables.
find_program(HAILSTONE_SPIRV_CROSS NAMES spirv-cross HINTS "$ENV{VULKAN_SDK}/bin")
find_program(HAILSTONE_XCRUN NAMES xcrun)
if(NOT HAILSTONE_SPIRV_CROSS OR NOT HAILSTONE_XCRUN)
  message(FATAL_ERROR "HAILSTONE_RENDER_METAL needs spirv-cross and Xcode's xcrun. Set HAILSTONE_SPIRV_CROSS to the spirv-cross executable if it is outside PATH.")
endif()
foreach(tool metal metallib)
  execute_process(COMMAND "${HAILSTONE_XCRUN}" --sdk macosx --find ${tool}
    RESULT_VARIABLE status OUTPUT_QUIET ERROR_QUIET)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "HAILSTONE_RENDER_METAL needs xcrun --sdk macosx ${tool}. Install the Metal toolchain in Xcode.")
  endif()
endforeach()

set(metal_out "${PROJECT_BINARY_DIR}/generated/metal")
set(metal_sources)
set(metal_objects)
foreach(file rhi.vert rhi.frag rhi_shadow.vert rhi_shadow.frag rhi_post.vert rhi_post.frag)
  string(REPLACE "." "_" entry "${file}")
  get_filename_component(stage "${file}" LAST_EXT)
  string(SUBSTRING "${stage}" 1 -1 stage)
  set(source "${metal_out}/${entry}.metal")
  set(spv "${HAILSTONE_SHADER_OUT}/${file}.spv")
  add_custom_command(OUTPUT "${source}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${metal_out}"
    COMMAND "${HAILSTONE_SPIRV_CROSS}" "${spv}" --msl --msl-version 20300 --msl-decoration-binding
            --rename-entry-point main "${entry}" "${stage}" --output "${source}"
    DEPENDS "${spv}" "${HAILSTONE_SPIRV_CROSS}"
    COMMENT "Translating ${file} to Metal"
    VERBATIM)
  list(APPEND metal_sources "${source}")
endforeach()
list(APPEND metal_sources "${CMAKE_CURRENT_LIST_DIR}/depth.metal")
foreach(source IN LISTS metal_sources)
  get_filename_component(entry "${source}" NAME_WE)
  set(object "${metal_out}/${entry}.air")
  add_custom_command(OUTPUT "${object}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${metal_out}"
    COMMAND "${HAILSTONE_XCRUN}" --sdk macosx metal -std=metal2.3
            "-mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}" -c "${source}" -o "${object}"
    DEPENDS "${source}" VERBATIM)
  list(APPEND metal_objects "${object}")
endforeach()
set(metal_library "${metal_out}/hailstone.metallib")
add_custom_command(OUTPUT "${metal_library}"
  COMMAND "${HAILSTONE_XCRUN}" --sdk macosx metallib ${metal_objects} -o "${metal_library}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${HAILSTONE_SHADER_RUN}"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${metal_library}" "${HAILSTONE_SHADER_RUN}/hailstone.metallib"
  DEPENDS ${metal_objects} VERBATIM)
add_custom_target(hailstone_metal_shaders DEPENDS "${metal_library}")
add_dependencies(hailstone_metal_shaders hailstone_shaders)
add_dependencies(hailstone_metal hailstone_metal_shaders)
install(FILES "${metal_library}" DESTINATION shaders)
