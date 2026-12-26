# The browser build (docs/web.md): the page, the program and its data package in <build>/web.
set(HAILSTONE_WEB_DIR ${PROJECT_BINARY_DIR}/web)
set(emscripten_wasmfs "${EMSCRIPTEN_ROOT_PATH}/system/lib/wasmfs")
if(NOT EXISTS "${emscripten_wasmfs}/backend.h")
  message(FATAL_ERROR "This Emscripten has no system/lib/wasmfs/backend.h, which the game folder needs (tested with 7.0.5)")
endif()
# A plugin loads only in a client of the Emscripten it was built with, and released packages are built with this one
# (cmake/toolchains/web-plugin.cmake).
file(STRINGS ${PROJECT_SOURCE_DIR}/cmake/Emscripten.version web_emscripten LIMIT_COUNT 1)
if(NOT EMSCRIPTEN_VERSION STREQUAL web_emscripten)
  message(WARNING "Emscripten ${EMSCRIPTEN_VERSION}, not ${web_emscripten}: this client will refuse the plugins released "
                  "for the browser build")
endif()
target_sources(hailstone PRIVATE src/platform/web/launcher_folder.cpp src/platform/web/picked_folder.cpp src/platform/web/web_canvas.cpp
  src/platform/web/web_clipboard.cpp src/platform/web/web_http.cpp src/platform/web/web_udp.cpp)
set_property(SOURCE src/platform/web/launcher_folder.cpp src/platform/web/picked_folder.cpp APPEND PROPERTY COMPILE_OPTIONS "-isystem${emscripten_wasmfs}")

set_target_properties(hailstone PROPERTIES OUTPUT_NAME hailstone-client SUFFIX ".mjs"
  RUNTIME_OUTPUT_DIRECTORY ${HAILSTONE_WEB_DIR})
target_link_options(hailstone PRIVATE -pthread -fwasm-exceptions
  -sWASMFS -sPROXY_TO_PTHREAD -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=web,worker
  -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2
  -sALLOW_MEMORY_GROWTH -sINITIAL_MEMORY=256MB -sMAXIMUM_MEMORY=4GB -sMALLOC=mimalloc
  -sSTACK_SIZE=8MB -sDEFAULT_PTHREAD_STACK_SIZE=2MB
  -sEXPORTED_RUNTIME_METHODS=callMain,HEAP32,wasmMemory -sINVOKE_RUN=0 -sEXIT_RUNTIME -sJSPI
  -Wno-pthreads-mem-growth)
# Compiled plugins are loaded at run time and use the program's C and C++ libraries. Which parts is not known here, so
# all of both stays in (MAIN_MODULE=1).
set(web_plugin_loading ${PROJECT_SOURCE_DIR}/src/platform/web/plugin_loading.js)
target_link_options(hailstone PRIVATE -sMAIN_MODULE=1 -Wno-experimental "SHELL:--js-library ${web_plugin_loading}")
set_property(TARGET hailstone APPEND PROPERTY LINK_DEPENDS ${web_plugin_loading})
foreach(folder ui icons pictures flora scenes fonts)
  target_link_options(hailstone PRIVATE "SHELL:--preload-file ${PROJECT_SOURCE_DIR}/${folder}@/hailstone/${folder}")
endforeach()
# A page cannot see the system's fonts, so it brings some to choose from (ClientApp::font_faces reads the folder's own).
target_link_options(hailstone PRIVATE "SHELL:--preload-file ${PROJECT_SOURCE_DIR}/web/fonts@/hailstone/fonts/more")
add_custom_command(TARGET hailstone POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PROJECT_SOURCE_DIR}/web/index.html ${PROJECT_SOURCE_DIR}/web/hailstone.js
          ${HAILSTONE_WEB_DIR} VERBATIM)
FetchContent_GetProperties(SDL3 SOURCE_DIR hailstone_web_sdl)
set_property(SOURCE ${hailstone_web_sdl}/src/joystick/emscripten/SDL_sysjoystick.c TARGET_DIRECTORY SDL3-static
  APPEND PROPERTY COMPILE_OPTIONS -include "${PROJECT_SOURCE_DIR}/src/platform/web/sdl_page_thread.h")
