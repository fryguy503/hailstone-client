# SPIRV-Cross translates the compiled shaders for the renderers that do not take SPIR-V (Direct3D 12, Metal). It is run as a
# program: HAILSTONE_SPIRV_CROSS, or one built here. Sets `program` and what a command that runs it depends on.
function(hailstone_spirv_cross program dependency)
  find_program(HAILSTONE_SPIRV_CROSS NAMES spirv-cross)
  if(HAILSTONE_SPIRV_CROSS)
    set(${program} "${HAILSTONE_SPIRV_CROSS}" PARENT_SCOPE)
    set(${dependency} "${HAILSTONE_SPIRV_CROSS}" PARENT_SCOPE)
    return()
  endif()
  # Built for the machine that builds, which under Wine is not the one Hailstone is built for.
  include(ExternalProject)
  set(host_compiler)
  if(CMAKE_CROSSCOMPILING)
    find_program(HAILSTONE_HOST_CXX NAMES c++ g++ clang++ REQUIRED)
    set(host_compiler "-DCMAKE_CXX_COMPILER=${HAILSTONE_HOST_CXX}")
  endif()
  set(cross "${PROJECT_BINARY_DIR}/spirv-cross/bin/spirv-cross${CMAKE_HOST_EXECUTABLE_SUFFIX}")
  ExternalProject_Add(hailstone_spirv_cross
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Cross.git
    GIT_TAG d8e3e2b141b8c8a167b2e3984736a6baacff316c # vulkan-sdk-1.4.321.0
    GIT_SUBMODULES ""
    PREFIX "${PROJECT_BINARY_DIR}/spirv-cross"
    PATCH_COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/SpirvCrossArrayLoad.cmake"
    CMAKE_ARGS ${host_compiler} -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17
      "-DCMAKE_INSTALL_PREFIX=${PROJECT_BINARY_DIR}/spirv-cross"
      -DSPIRV_CROSS_ENABLE_TESTS=OFF -DSPIRV_CROSS_ENABLE_C_API=OFF
    BUILD_BYPRODUCTS "${cross}"
    EXCLUDE_FROM_ALL TRUE)
  set(${program} "${cross}" PARENT_SCOPE)
  set(${dependency} hailstone_spirv_cross PARENT_SCOPE)
endfunction()
