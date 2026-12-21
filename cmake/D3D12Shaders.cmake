# The shared source for these passes is the Vulkan GLSL. Use the actual
# SPIR-V outputs (including each preset) and ship only bytecode in the DLL.
function(hailstone_dx12_shaders target)
  find_program(HAILSTONE_SPIRV_CROSS NAMES spirv-cross)
  if(HAILSTONE_SPIRV_CROSS)
    set(cross "${HAILSTONE_SPIRV_CROSS}")
    set(cross_dependency "${cross}")
  else()
    if(CMAKE_CROSSCOMPILING)
      message(FATAL_ERROR "Set HAILSTONE_SPIRV_CROSS to a host spirv-cross executable")
    endif()
    set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(hailstone_spirv_cross
      GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Cross.git
      GIT_TAG d8e3e2b141b8c8a167b2e3984736a6baacff316c # vulkan-sdk-1.4.321.0
      GIT_SUBMODULES "")
    FetchContent_MakeAvailable(hailstone_spirv_cross)
    # MSVC no longer accepts the CLI project's /std:c++11 setting.
    if(MSVC)
      foreach(component spirv-cross spirv-cross-core spirv-cross-glsl spirv-cross-hlsl
                        spirv-cross-msl spirv-cross-reflect spirv-cross-util spirv-cross-cpp)
        if(TARGET ${component})
          target_compile_features(${component} PRIVATE cxx_std_17)
        endif()
      endforeach()
    endif()
    set(cross "$<TARGET_FILE:spirv-cross>")
    set(cross_dependency spirv-cross)
  endif()
  find_program(HAILSTONE_FXC NAMES fxc fxc.exe
    HINTS "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkVerBinPath}/arm64"
          "$ENV{WindowsSdkDir}/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
    REQUIRED)
  set(dir "${PROJECT_BINARY_DIR}/generated/dx12")
  set(passes rhi_reverse rhi_reverse_ms ao post temporal_camera clouds cloud_noise atmosphere atmosphere_vs bloom_down bloom_up smaa_blend fsr_easu fsr_rcas taa_camera)
  foreach(preset low medium high ultra)
    list(APPEND passes smaa_edges_${preset} smaa_weights_${preset})
  endforeach()
  # The portable G-buffer has conventional depth and no per-actor velocities.
  hailstone_compile_shader(taa_camera.frag shaders/taa_resolve.frag -DHAILSTONE_CAMERA_MOTION=1)
  hailstone_compile_shader(rhi_reverse.frag shaders/rhi_reverse.frag)
  hailstone_compile_shader(rhi_reverse_ms.frag shaders/rhi_reverse.frag -DHAILSTONE_MSAA_DEPTH=1)
  hailstone_compile_shader(temporal_camera.frag shaders/temporal_prep.frag -DHAILSTONE_CAMERA_MOTION=1)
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
    elseif(pass MATCHES "^cloud")
      set(input "${HAILSTONE_SHADER_OUT}/${pass}.comp.spv")
      set(profile cs_5_0)
    elseif(pass STREQUAL "atmosphere_vs")
      set(input "${HAILSTONE_SHADER_OUT}/atmosphere.vert.spv")
      set(profile vs_5_0)
    endif()
    set(source "${dir}/${pass}.hlsl")
    set(output "${dir}/${pass}.h")
    add_custom_command(OUTPUT "${output}" BYPRODUCTS "${source}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}"
      COMMAND "${cross}" "${input}" --hlsl --shader-model ${model} --force-zero-initialized-variables --output "${source}"
      ${flatten}
      COMMAND "${HAILSTONE_FXC}" /nologo /T ${profile} /E main /O3 /Vn dxbc_${pass} /Fh "${output}" "${source}"
      DEPENDS "${input}" "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/D3D12Space.cmake" ${cross_dependency} "${HAILSTONE_FXC}"
      COMMENT "Converting ${pass} to Direct3D bytecode"
      VERBATIM)
    target_sources(${target} PRIVATE "${output}")
  endforeach()
  target_include_directories(${target} PRIVATE "${HAILSTONE_SMAA_DIR}")
endfunction()
