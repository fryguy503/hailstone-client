# Third-party dependencies. Each is taken from the system when a usable
# version is installed, otherwise fetched at a pinned commit (the release tag it is, in a comment). A commit
# cannot be cloned shallow, so these are full clones; the first configure takes longer.

include(FetchContent)

# SDL3: window, input, audio device, Vulkan surface.
find_package(SDL3 3.2 CONFIG QUIET)
if(NOT SDL3_FOUND)
  FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG a8589a84226a6202831a3d49ff4edda4acab9acd # release-3.2.24
    SYSTEM)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(SDL3)
  # SDL finds Wayland only through pkg-config and quietly builds without it when a package is missing, which left
  # every Linux release up to 0.7.0-beta X11-only. Stop instead; HAILSTONE_ALLOW_NO_WAYLAND=ON builds X11-only on purpose.
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    option(HAILSTONE_ALLOW_NO_WAYLAND "Allow a fetched SDL3 built without Wayland (X11 only)" OFF)
    get_directory_property(hailstone_sdl_has_wayland DIRECTORY "${sdl3_SOURCE_DIR}" DEFINITION HAVE_WAYLAND)
    if(NOT hailstone_sdl_has_wayland AND NOT HAILSTONE_ALLOW_NO_WAYLAND)
      message(FATAL_ERROR "SDL3 was configured without Wayland. Install pkg-config and the development packages of "
        "wayland-client, wayland-egl, wayland-cursor, egl and xkbcommon (Debian/Ubuntu: pkg-config libwayland-dev "
        "wayland-protocols libegl-dev libxkbcommon-dev, and libdecor-0-dev for window borders on GNOME), delete "
        "the build folder and configure again; or pass -DHAILSTONE_ALLOW_NO_WAYLAND=ON for an X11-only build.")
    endif()
  endif()
endif()

# Vulkan headers and the volk loader (no link-time libvulkan dependency).
FetchContent_Declare(VulkanHeaders
  GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
  GIT_TAG b5c8f996196ba4aa6d8f97e52b5d3b6e70f7e4e2 # vulkan-sdk-1.4.341.0
  SYSTEM)
FetchContent_MakeAvailable(VulkanHeaders)

set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
set(VOLK_HEADERS_ONLY ON CACHE BOOL "" FORCE)
FetchContent_Declare(volk
  GIT_REPOSITORY https://github.com/zeux/volk.git
  GIT_TAG d979819fd03de3a7606d6e23d6ff4968942599da # vulkan-sdk-1.4.341.0
  SYSTEM)
FetchContent_MakeAvailable(volk)
target_link_libraries(volk_headers INTERFACE Vulkan::Headers)

FetchContent_Declare(VulkanMemoryAllocator
  GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
  GIT_TAG 1d8f600fd424278486eade7ed3e877c99f0846b1 # v3.3.0
  SYSTEM)
FetchContent_MakeAvailable(VulkanMemoryAllocator)

find_package(glm 1.0 CONFIG QUIET)
if(NOT glm_FOUND)
  FetchContent_Declare(glm
    GIT_REPOSITORY https://github.com/g-truc/glm.git
    GIT_TAG 0af55ccecd98d4e5a8d1fad7de25ba429d60e863 # 1.0.1
    SYSTEM)
  FetchContent_MakeAvailable(glm)
endif()

if(HAILSTONE_BUILD_TESTS)
  FetchContent_Declare(doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG 6804767ee637789db8a5cb281381cae98dc36906 # v2.5.2
    SYSTEM)
  set(DOCTEST_NO_INSTALL ON CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(doctest)
endif()

# zlib: PFS archive blocks and the SOE session layer.
find_package(ZLIB QUIET)
if(NOT ZLIB_FOUND)
  set(ZLIB_COMPAT ON CACHE BOOL "" FORCE)
  set(ZLIB_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
  set(ZLIBNG_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
  set(WITH_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(zlibng
    GIT_REPOSITORY https://github.com/zlib-ng/zlib-ng.git
    GIT_TAG 860e4cff7917d93f54f5d7f0bc1d0e8b1a3cb988 # 2.2.4
    SYSTEM)
  FetchContent_MakeAvailable(zlibng)
  add_library(ZLIB::ZLIB ALIAS zlib)
endif()

# SQLite (public domain): the MQ-style scripts' databases, through the vendored lsqlite3 (third_party/lsqlite3,
# src/mq/lua_mq_sqlite.cpp, docs/plugins.md "Databases and files"). Always this pinned amalgamation, never the
# system's: the scripts' sandbox depends on how it is built (no extension loading, no deprecated pragmas that set a
# folder, no URI file names, temporary tables in memory). The download page publishes SHA3-256 hashes.
FetchContent_Declare(sqlite
  URL https://sqlite.org/2026/sqlite-amalgamation-3540100.zip # 3.54.1
  URL_HASH SHA3_256=92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30
  DOWNLOAD_EXTRACT_TIMESTAMP ON
  SOURCE_SUBDIR hailstone-sources-only
  SYSTEM)
FetchContent_MakeAvailable(sqlite)
add_library(hailstone_sqlite STATIC ${sqlite_SOURCE_DIR}/sqlite3.c)
target_include_directories(hailstone_sqlite SYSTEM PUBLIC ${sqlite_SOURCE_DIR})
# Double-quoted string literals stay accepted (SQLite's default, not SQLITE_DQS=0): MQ scripts write SQL in single-quoted
# Lua strings, with their text values in double quotes.
target_compile_definitions(hailstone_sqlite PRIVATE SQLITE_OMIT_LOAD_EXTENSION SQLITE_OMIT_DEPRECATED SQLITE_USE_URI=0
                           SQLITE_TEMP_STORE=3) # 3: always in memory, whatever PRAGMA temp_store says
set_target_properties(hailstone_sqlite PROPERTIES LINKER_LANGUAGE C POSITION_INDEPENDENT_CODE ON)
target_compile_options(hailstone_sqlite PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/w,-w>)
find_package(Threads REQUIRED)
target_link_libraries(hailstone_sqlite PUBLIC Threads::Threads $<$<PLATFORM_ID:Linux>:m>)

# Dear ImGui: the temporary developer UI until the SIDL UI engine (M5).
# Built with the SDL3 platform backend and the Vulkan backend on our volk loader.
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG c1aaac65e896a45f81f47a4d68f9959e0f86c859 # v1.93.0
  SYSTEM)
FetchContent_MakeAvailable(imgui)
# Guard the backend's texture bind in a build-local copy. It runs after texture uploads and can skip both the bind
# and the draw. Fail configuration if an ImGui update changes the draw loop, so the guard is never silently dropped.
set(imgui_vulkan_original "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${imgui_vulkan_original}")
file(READ "${imgui_vulkan_original}" imgui_vulkan_source)
string(REPLACE "\r\n" "\n" imgui_vulkan_source "${imgui_vulkan_source}")
set(imgui_texture_bind "VkDescriptorSet image_view = (VkDescriptorSet)pcmd->GetTexID();")
string(FIND "${imgui_vulkan_source}" "${imgui_texture_bind}" imgui_texture_bind_offset)
if(imgui_texture_bind_offset EQUAL -1)
  message(FATAL_ERROR "Update Hailstone's ImGui Vulkan texture guard for the new backend")
endif()
string(REPLACE "${imgui_texture_bind}" [=[const ImTextureID texture_id = hailstone::ui::imgui_draw_texture(
                    pcmd->TexRef, draw_data->Textures, [](const ImTextureData& data) -> ImTextureID {
                        const auto* texture = static_cast<const ImGui_ImplVulkan_Texture*>(data.BackendUserData);
                        return texture ? (ImTextureID)texture->DescriptorSet : ImTextureID_Invalid;
                    });
                if (texture_id == ImTextureID_Invalid)
                    continue;
                VkDescriptorSet image_view = (VkDescriptorSet)texture_id;]=] imgui_vulkan_source "${imgui_vulkan_source}")

# The pinned backend reports a failed map through its logging callback, then copies to the unmapped pointer.
# Stop the affected upload before any copy, and leave texture updates pending so the next frame can retry.
function(imgui_vulkan_replace old new)
  string(FIND "${imgui_vulkan_source}" "${old}" offset)
  if(offset EQUAL -1)
    message(FATAL_ERROR "Update Hailstone's ImGui Vulkan upload guard for the new backend")
  endif()
  string(REPLACE "${old}" "${new}" imgui_vulkan_source "${imgui_vulkan_source}")
  set(imgui_vulkan_source "${imgui_vulkan_source}" PARENT_SCOPE)
endfunction()

imgui_vulkan_replace([=[        ImDrawVert* vtx_dst = nullptr;
        ImDrawIdx* idx_dst = nullptr;
        VkResult err = vkMapMemory(v->Device, rb->VertexBufferMemory, 0, vertex_size, 0, (void**)&vtx_dst);
        check_vk_result(err);
        err = vkMapMemory(v->Device, rb->IndexBufferMemory, 0, index_size, 0, (void**)&idx_dst);
        check_vk_result(err);]=]
  [=[        const hailstone::ui::ImGuiVulkanMapping vertices(v->Device, rb->VertexBufferMemory, vertex_size,
                                                        vkMapMemory, vkUnmapMemory);
        check_vk_result(vertices.result());
        if (vertices.result() != VK_SUCCESS)
            return;
        const hailstone::ui::ImGuiVulkanMapping indices(v->Device, rb->IndexBufferMemory, index_size,
                                                       vkMapMemory, vkUnmapMemory);
        check_vk_result(indices.result());
        if (indices.result() != VK_SUCCESS)
            return;
        auto* vtx_dst = static_cast<ImDrawVert*>(vertices.data());
        auto* idx_dst = static_cast<ImDrawIdx*>(indices.data());]=])
imgui_vulkan_replace([=[        err = vkFlushMappedMemoryRanges(v->Device, 2, range);
        check_vk_result(err);
        vkUnmapMemory(v->Device, rb->VertexBufferMemory);
        vkUnmapMemory(v->Device, rb->IndexBufferMemory);]=]
  [=[        const VkResult err = vkFlushMappedMemoryRanges(v->Device, 2, range);
        check_vk_result(err);
        if (err != VK_SUCCESS)
            return;]=])

imgui_vulkan_replace([=[            if (tex->Status != ImTextureStatus_OK)
                ImGui_ImplVulkan_UpdateTexture(tex);]=]
  [=[        {
            if (tex->Status != ImTextureStatus_OK)
                ImGui_ImplVulkan_UpdateTexture(tex);
            if (tex->Status == ImTextureStatus_WantCreate || tex->Status == ImTextureStatus_WantUpdates)
                return;
        }]=])
imgui_vulkan_replace([=[        // Upload to Buffer:
        {
            char* map = nullptr;
            err = vkMapMemory(v->Device, upload_buffer_memory, 0, upload_size, 0, (void**)(&map));
            check_vk_result(err);
            for (int y = 0; y < upload_h; y++)
                memcpy(map + upload_pitch * y, tex->GetPixelsAt(upload_x, upload_y + y), (size_t)upload_pitch);
            VkMappedMemoryRange range[1] = {};
            range[0].sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            range[0].memory = upload_buffer_memory;
            range[0].size = upload_size;
            err = vkFlushMappedMemoryRanges(v->Device, 1, range);
            check_vk_result(err);
            vkUnmapMemory(v->Device, upload_buffer_memory);
        }]=]
  [=[        // Upload to Buffer:
        {
            const hailstone::ui::ImGuiVulkanMapping mapped(v->Device, upload_buffer_memory, upload_size,
                                                          vkMapMemory, vkUnmapMemory);
            err = mapped.result();
            if (err == VK_SUCCESS)
            {
                auto* pixels = static_cast<char*>(mapped.data());
                for (int y = 0; y < upload_h; y++)
                    memcpy(pixels + upload_pitch * y, tex->GetPixelsAt(upload_x, upload_y + y), (size_t)upload_pitch);
                VkMappedMemoryRange range[1] = {};
                range[0].sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
                range[0].memory = upload_buffer_memory;
                range[0].size = upload_size;
                err = vkFlushMappedMemoryRanges(v->Device, 1, range);
            }
        }
        if (err != VK_SUCCESS)
        {
            check_vk_result(err);
            vkDestroyBuffer(v->Device, upload_buffer, v->Allocator);
            vkFreeMemory(v->Device, upload_buffer_memory, v->Allocator);
            if (tex->Status == ImTextureStatus_WantCreate)
                ImGui_ImplVulkan_DestroyTexture(tex); // ImGui requests recreation if the pixels are still wanted.
            return;
        }]=])

string(PREPEND imgui_vulkan_source "#include \"ui/imgui_draw_texture.h\"\n#include \"ui/imgui_vulkan_mapping.h\"\n")
set(imgui_vulkan_backend "${CMAKE_CURRENT_BINARY_DIR}/imgui_impl_vulkan.cpp")
file(CONFIGURE OUTPUT "${imgui_vulkan_backend}" CONTENT "${imgui_vulkan_source}" @ONLY)
add_library(imgui SHARED
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/imgui_demo.cpp
  ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp)
if(WIN32)
  # imgui_internal.h refers to the current context through an exported data symbol.
  target_compile_definitions(imgui PRIVATE "IMGUI_API=__declspec(dllexport)")
  target_compile_definitions(imgui INTERFACE "IMGUI_API=__declspec(dllimport)" IMGUI_IMPL_API=)
endif()
target_include_directories(imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${imgui_SOURCE_DIR}/misc/cpp)
target_include_directories(imgui PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(imgui PUBLIC IMGUI_IMPL_VULKAN_USE_VOLK VK_NO_PROTOTYPES IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(imgui PUBLIC SDL3::SDL3 Vulkan::Headers volk::volk_headers)

# netImgui (MIT): a headless box's windows drawn on the display (docs/research/headless-boxes.md "Which windows are
# the box's"). Only its draw frame command is used (convert, delta-compress, decompress), carried over the box's own
# link: not its client, server or sockets. Populated only; the one file is built from a build-local copy that reads
# ImDrawData::CmdLists.Size (ImGui 1.93 has no CmdListsCount with IMGUI_DISABLE_OBSOLETE_FUNCTIONS, and building it
# without that would give it another ImDrawData). Configuration fails if an update changes what is patched.
FetchContent_Declare(netimgui
  GIT_REPOSITORY https://github.com/sammyfreg/netImgui.git
  GIT_TAG 264e5f4ad1230384adbdec44d9604c9ad673f823 # v1.13
  SOURCE_SUBDIR hailstone-headers-only
  SYSTEM)
FetchContent_MakeAvailable(netimgui)
set(netimgui_draw_frame_original "${netimgui_SOURCE_DIR}/Code/Client/Private/NetImgui_CmdPackets_DrawFrame.cpp")
file(READ "${netimgui_draw_frame_original}" netimgui_draw_frame_source)
string(FIND "${netimgui_draw_frame_source}" "pDearImguiData->CmdListsCount" netimgui_cmdlists_at)
if(netimgui_cmdlists_at EQUAL -1)
  message(FATAL_ERROR "netImgui's NetImgui_CmdPackets_DrawFrame.cpp changed: review cmake/Dependencies.cmake's patch")
endif()
string(REPLACE "pDearImguiData->CmdListsCount" "pDearImguiData->CmdLists.Size" netimgui_draw_frame_source
       "${netimgui_draw_frame_source}")
set(netimgui_draw_frame "${CMAKE_CURRENT_BINARY_DIR}/NetImgui_CmdPackets_DrawFrame.cpp")
file(CONFIGURE OUTPUT "${netimgui_draw_frame}" CONTENT "${netimgui_draw_frame_source}" @ONLY)
add_library(hailstone_netimgui STATIC ${netimgui_draw_frame})
target_include_directories(hailstone_netimgui SYSTEM PUBLIC ${netimgui_SOURCE_DIR}/Code/Client
                           ${netimgui_SOURCE_DIR}/Code/Client/Private)
target_compile_definitions(hailstone_netimgui PUBLIC NETIMGUI_ENABLED=1)
target_compile_options(hailstone_netimgui PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>)
target_link_libraries(hailstone_netimgui PUBLIC imgui)

# Audio decoding and synthesis (src/audio): dr_wav and dr_mp3 (public domain / MIT-0) decode
# the game's WAV and MP3 files; TinySoundFont (MIT) synthesises the XMI music with a SoundFont.
# Single headers: populated only, never added as subprojects.
FetchContent_Declare(dr_libs
  GIT_REPOSITORY https://github.com/mackron/dr_libs.git
  GIT_TAG 35b5c392cc15456736c440a68dbe073178bbffe0 # wav-0.14.6 (with mp3-0.7.4)
  SOURCE_SUBDIR hailstone-headers-only
  SYSTEM)
FetchContent_MakeAvailable(dr_libs)
FetchContent_Declare(tinysoundfont
  GIT_REPOSITORY https://github.com/schellingb/TinySoundFont.git
  GIT_TAG 853a0a171759f1ddba0de1442133a75912bbeffa
  SOURCE_SUBDIR hailstone-headers-only
  SYSTEM)
FetchContent_MakeAvailable(tinysoundfont)
add_library(hailstone_audio_headers INTERFACE)
target_include_directories(hailstone_audio_headers SYSTEM INTERFACE ${dr_libs_SOURCE_DIR} ${tinysoundfont_SOURCE_DIR})

# bcdec (MIT): BC7 block decoding, for texture packs on devices without BC formats (src/assets/texture.cpp).
# A single header: populated only, never added as a subproject.
FetchContent_Declare(bcdec
  GIT_REPOSITORY https://github.com/iOrange/bcdec.git
  GIT_TAG 80859ed3b7afb1c527a2a99d70c61457bea72d0c
  SOURCE_SUBDIR hailstone-headers-only
  SYSTEM)
FetchContent_MakeAvailable(bcdec)
add_library(hailstone_bcdec INTERFACE)
target_include_directories(hailstone_bcdec SYSTEM INTERFACE ${bcdec_SOURCE_DIR})

# stb_image (public domain / MIT): JPEG decoding for the pre-game screens' pictures (src/assets/jpeg_read.cpp).
# A single header: populated only, never added as a subproject.
FetchContent_Declare(stb
  GIT_REPOSITORY https://github.com/nothings/stb.git
  GIT_TAG 2c980bb59875b0d32144a71867fbdebb2f77cd20
  SOURCE_SUBDIR hailstone-headers-only
  SYSTEM)
FetchContent_MakeAvailable(stb)
add_library(hailstone_stb INTERFACE)
target_include_directories(hailstone_stb SYSTEM INTERFACE ${stb_SOURCE_DIR})

# libogg and libvorbis (BSD-3-Clause, Xiph.org): Ogg Vorbis sounds, a newer client's (src/audio/pcm.cpp decode_ogg),
# the reference decoder (stb_vorbis crashed on damaged files the fuzz tests made). Populated only: their decoding
# sources (not the encoder's, nor the tools) are built here as one static library, libogg's config_types.h written
# from <stdint.h> in place of its configure step.
FetchContent_Declare(ogg
  GIT_REPOSITORY https://github.com/xiph/ogg.git
  GIT_TAG be05b13e98b048f0b5a0f5fa8ce514d56db5f822 # v1.3.6
  SOURCE_SUBDIR hailstone-sources-only
  SYSTEM)
FetchContent_Declare(vorbis
  GIT_REPOSITORY https://github.com/xiph/vorbis.git
  GIT_TAG 0657aee69dec8508a0011f47f3b69d7538e9d262 # v1.3.7
  SOURCE_SUBDIR hailstone-sources-only
  SYSTEM)
FetchContent_MakeAvailable(ogg vorbis)
file(WRITE ${PROJECT_BINARY_DIR}/generated/ogg/config_types.h
  "#ifndef __CONFIG_TYPES_H__\n#define __CONFIG_TYPES_H__\n#include <stdint.h>\n"
  "typedef int16_t ogg_int16_t;\ntypedef uint16_t ogg_uint16_t;\ntypedef int32_t ogg_int32_t;\n"
  "typedef uint32_t ogg_uint32_t;\ntypedef int64_t ogg_int64_t;\ntypedef uint64_t ogg_uint64_t;\n#endif\n")
set(hailstone_vorbis_sources
  mdct.c smallft.c block.c envelope.c window.c lsp.c lpc.c analysis.c synthesis.c psy.c info.c floor1.c floor0.c
  res0.c mapping0.c registry.c codebook.c sharedbook.c lookup.c bitrate.c vorbisfile.c)
list(TRANSFORM hailstone_vorbis_sources PREPEND ${vorbis_SOURCE_DIR}/lib/)
add_library(hailstone_vorbis STATIC ${ogg_SOURCE_DIR}/src/bitwise.c ${ogg_SOURCE_DIR}/src/framing.c
            ${hailstone_vorbis_sources})
target_include_directories(hailstone_vorbis SYSTEM PUBLIC ${PROJECT_BINARY_DIR}/generated ${ogg_SOURCE_DIR}/include
                           ${vorbis_SOURCE_DIR}/include PRIVATE ${vorbis_SOURCE_DIR}/lib)
set_target_properties(hailstone_vorbis PROPERTIES LINKER_LANGUAGE C POSITION_INDEPENDENT_CODE ON)
target_compile_options(hailstone_vorbis PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/w,-w>)
if(NOT WIN32)
  target_link_libraries(hailstone_vorbis PRIVATE m)
endif()
# sharedbook.c builds its lookup hints with an int shifted into the sign bit (16 << 27 in vorbis_book_init_decode), which
# is undefined in C but gives the intended bits on every target we build; the sanitizer build stops on the first
# report, so that check is off for the vorbis sources only.
if(HAILSTONE_SANITIZE AND NOT MSVC)
  target_compile_options(hailstone_vorbis PRIVATE -fno-sanitize=shift-base)
endif()

# cgltf (MIT): binary glTF reading for replacement models (src/assets/gltf_mesh.cpp, docs/graphics.md "Model
# overrides"). A single header: populated only; its implementation is built here as one C file.
FetchContent_Declare(cgltf
  GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
  GIT_TAG 360db1a95480fe102ae9c69b27c5d101167ff5ba # v1.15
  SOURCE_SUBDIR hailstone-headers-only
  SYSTEM)
FetchContent_MakeAvailable(cgltf)
file(WRITE ${PROJECT_BINARY_DIR}/generated/cgltf_impl.c "#define CGLTF_IMPLEMENTATION\n#include <cgltf.h>\n")
add_library(hailstone_cgltf STATIC ${PROJECT_BINARY_DIR}/generated/cgltf_impl.c)
target_include_directories(hailstone_cgltf SYSTEM PUBLIC ${cgltf_SOURCE_DIR})
set_target_properties(hailstone_cgltf PROPERTIES LINKER_LANGUAGE C POSITION_INDEPENDENT_CODE ON)
target_compile_options(hailstone_cgltf PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/w,-w>)

# Monocypher (BSD-2-Clause or CC0): Ed25519 (with SHA-512, RFC 8032) checks the update manifest's signature
# (core/ed25519.h, docs/updater.md). Populated only: its two C files are built here as one static library.
FetchContent_Declare(monocypher
  GIT_REPOSITORY https://github.com/LoupVaillant/Monocypher.git
  GIT_TAG 0d85f98c9d9b0227e42cf795cb527dff372b40a4 # 4.0.2
  SOURCE_SUBDIR hailstone-headers-only
  SYSTEM)
FetchContent_MakeAvailable(monocypher)
add_library(hailstone_monocypher STATIC ${monocypher_SOURCE_DIR}/src/monocypher.c
            ${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c)
target_include_directories(hailstone_monocypher SYSTEM PUBLIC ${monocypher_SOURCE_DIR}/src
                           ${monocypher_SOURCE_DIR}/src/optional)
set_target_properties(hailstone_monocypher PROPERTIES LINKER_LANGUAGE C POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
  target_compile_options(hailstone_monocypher PRIVATE -w)
endif()

# Meshoptimizer (MIT): reorder the zone's render geometry after culling splits it into chunks.
FetchContent_Declare(meshoptimizer
  GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
  GIT_TAG 9e1f07b159d3cb777f1c67ed31fc11fd117986f4 # v1.3
  SYSTEM)
set(MESHOPT_INSTALL OFF)
FetchContent_MakeAvailable(meshoptimizer)

# Tracy (BSD-3-Clause): the profiler of a HAILSTONE_TRACY build (core/profile.h), fetched for one only. Its viewer must
# be the same version (docs/dev-ui.md "A Tracy build"). Populated only: the client is one source file.
if(HAILSTONE_TRACY)
  FetchContent_Declare(tracy
    GIT_REPOSITORY https://github.com/wolfpld/tracy.git
    GIT_TAG 460c346d4ffae20469ce628e102ba13aace947e7 # v0.15.1
    SOURCE_SUBDIR hailstone-sources-only
    SYSTEM)
  FetchContent_MakeAvailable(tracy)
  add_library(hailstone_tracy OBJECT ${tracy_SOURCE_DIR}/public/TracyClient.cpp)
  set_target_properties(hailstone_tracy PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_include_directories(hailstone_tracy SYSTEM PUBLIC ${tracy_SOURCE_DIR}/public)
  # Nothing is recorded until a viewer connects, only this computer can connect, and nobody is told of the port. The
  # crash handler is the client's own (platform/crash_log.h). No reading of the source files.
  target_compile_definitions(hailstone_tracy PUBLIC TRACY_ENABLE TRACY_ON_DEMAND TRACY_ONLY_LOCALHOST
    TRACY_NO_BROADCAST TRACY_NO_CRASH_HANDLER TRACY_NO_CODE_TRANSFER TRACY_NO_FRAME_IMAGE)
  if(HAILSTONE_TRACY_SAMPLING)
    # 1,000 times a second in place of Tracy's 10,000; TRACY_SAMPLING_HZ in the environment sets another. The
    # processor's own counters (instructions, cache and branch misses) cost more and stay out.
    target_compile_definitions(hailstone_tracy PRIVATE TRACY_SAMPLING_HZ=1000 TRACY_NO_SAMPLE_RETIREMENT
      TRACY_NO_SAMPLE_CACHE TRACY_NO_SAMPLE_BRANCH)
  else()
    # No call stacks, no sampling and no system trace, which cost time with no viewer connected too.
    target_compile_definitions(hailstone_tracy PUBLIC TRACY_NO_CALLSTACK TRACY_NO_SAMPLING TRACY_NO_SYSTEM_TRACING)
  endif()
  # On Linux Tracy replaces dlclose for the whole process with one that does nothing, for names inside a library that
  # goes. Ours are copied or stay loaded, and a plugin's reload needs the real one: its replacement gets another name.
  target_compile_definitions(hailstone_tracy PRIVATE $<$<PLATFORM_ID:Linux>:dlclose=hailstone_tracy_dlclose>)
  target_compile_options(hailstone_tracy PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>)
  find_package(Threads REQUIRED)
  target_link_libraries(hailstone_tracy PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
  if(WIN32)
    target_link_libraries(hailstone_tracy PUBLIC ws2_32 dbghelp secur32)
  endif()
endif()

# Recast Navigation (zlib): the navigation meshes and their path queries (src/nav). Populated only: the sources are
# built here as one static library so that DT_POLYREF64 (64-bit polygon references, enough tiles for the largest
# zones) reaches every user of Detour's headers.
FetchContent_Declare(recastnavigation
  GIT_REPOSITORY https://github.com/recastnavigation/recastnavigation.git
  GIT_TAG 6dc1667f580357e8a2154c28b7867bea7e8ad3a7 # v1.6.0
  SOURCE_SUBDIR hailstone-sources-only
  SYSTEM)
FetchContent_MakeAvailable(recastnavigation)
file(GLOB hailstone_recast_sources
  ${recastnavigation_SOURCE_DIR}/Recast/Source/*.cpp
  ${recastnavigation_SOURCE_DIR}/Detour/Source/*.cpp
  ${recastnavigation_SOURCE_DIR}/DetourCrowd/Source/*.cpp)
add_library(hailstone_recast STATIC ${hailstone_recast_sources})
target_include_directories(hailstone_recast SYSTEM PUBLIC
  ${recastnavigation_SOURCE_DIR}/Recast/Include
  ${recastnavigation_SOURCE_DIR}/Detour/Include
  ${recastnavigation_SOURCE_DIR}/DetourCrowd/Include)
target_compile_definitions(hailstone_recast PUBLIC DT_POLYREF64)
# Detour lays a tile's sections out on 4-byte boundaries (dtAlign4), so with 64-bit references a tile's dtLink array
# (8-byte aligned by type) can start on a 4-byte one. x86-64 and arm64 load such data fine; the sanitizer build stops
# on the first report, so its alignment check is off for Detour's own sources only.
if(HAILSTONE_SANITIZE AND NOT MSVC)
  target_compile_options(hailstone_recast PRIVATE -fno-sanitize=alignment)
endif()

# bc7enc_rdo (MIT): BC7 (bc7enc) and BC4/BC5 (rgbcx) encoders for tools/texpack's packs; not the client's.
FetchContent_Declare(bc7enc_rdo
  GIT_REPOSITORY https://github.com/richgel999/bc7enc_rdo.git
  GIT_TAG b9438627eef73a1157e84201b6fa6eb2ffd6d9f0
  SOURCE_SUBDIR hailstone-sources-only
  SYSTEM)
FetchContent_MakeAvailable(bc7enc_rdo)
add_library(hailstone_bc7enc STATIC ${bc7enc_rdo_SOURCE_DIR}/bc7enc.cpp ${bc7enc_rdo_SOURCE_DIR}/rgbcx.cpp)
target_include_directories(hailstone_bc7enc SYSTEM PUBLIC ${bc7enc_rdo_SOURCE_DIR})

# CEF (the Chromium Embedded Framework, BSD): the in-game browser's helper (tools/hailstone-web), with HAILSTONE_BROWSER.
# Spotify's minimal binary builds, pinned with their SHA-1 (https://cef-builds.spotifycdn.com/index.json). Populated
# only: tools/hailstone-web/CMakeLists.txt uses its cmake/ and libcef_dll/.
if(HAILSTONE_BROWSER)
  set(HAILSTONE_CEF_VERSION "156.0.14+g4fa4ab5+chromium-156.0.8078.48")
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    set(hailstone_cef_platform linux64)
    set(hailstone_cef_sha1 d091c82a8655113a34616c08cb340bf92310298d)
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(hailstone_cef_platform linuxarm64)
    set(hailstone_cef_sha1 7907f1d0319a8d920be9b3ba54c0c60e2d22a7fb)
    # CEF's cmake/cef_variables.cmake takes the architecture from CMAKE_HOST_SYSTEM_PROCESSOR, which Linux reports as
    # aarch64, not arm64, and then compiles libcef_dll_wrapper with -m64 -march=x86-64.
    set(PROJECT_ARCH arm64)
  elseif(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64)$")
    set(hailstone_cef_platform windows64)
    set(hailstone_cef_sha1 72dc1dd1636acc2391609fa6f410aa09f09168d4)
  else()
    message(STATUS "No CEF build for ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}: HAILSTONE_BROWSER is off")
    set(HAILSTONE_BROWSER OFF CACHE BOOL "" FORCE)
  endif()
endif()
if(HAILSTONE_BROWSER)
  string(REPLACE "+" "%2B" hailstone_cef_url_version "${HAILSTONE_CEF_VERSION}")
  FetchContent_Declare(cef
    URL "https://cef-builds.spotifycdn.com/cef_binary_${hailstone_cef_url_version}_${hailstone_cef_platform}_minimal.tar.bz2"
    URL_HASH SHA1=${hailstone_cef_sha1}
    SOURCE_SUBDIR hailstone-not-a-subproject
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(cef)
endif()

# libzmq (MPL-2.0): the actors' mesh between the clients on one machine (platform/zmq_pubsub.h,
# net/actor_mesh.h, docs/plugins.md "Actors"). Built static from its own CMake files, with no tests, tools, docs,
# CURVE, libsodium or drafts. It is added EXCLUDE_FROM_ALL: only what the client links is built, and none of its
# install rules reach `cmake --install`. Its CMake files ask for CMake 2.8.12, which CMake 4 refuses without
# CMAKE_POLICY_VERSION_MINIMUM. HAILSTONE_ACTORS_ZMQ=OFF builds without it: scripts then reach only their own client.
option(HAILSTONE_ACTORS_ZMQ "Actors between the clients on one machine, over ZeroMQ (libzmq)" ON)
if(HAILSTONE_ACTORS_ZMQ)
  FetchContent_Declare(libzmq
    GIT_REPOSITORY https://github.com/zeromq/libzmq.git
    GIT_TAG 622fc6dde99ee172ebaa9c8628d85a7a1995a21d # v4.3.5
    SOURCE_SUBDIR hailstone-not-a-subproject)
  FetchContent_MakeAvailable(libzmq)
  foreach(hailstone_zmq_off BUILD_SHARED BUILD_TESTS ZMQ_BUILD_TESTS WITH_PERF_TOOL WITH_DOCS ENABLE_CPACK
          ENABLE_CURVE WITH_LIBSODIUM ENABLE_DRAFTS ENABLE_WS WITH_TLS WITH_NSS WITH_LIBBSD WITH_OPENPGM WITH_NORM
          WITH_VMCI ENABLE_PRECOMPILED LIBZMQ_PEDANTIC LIBZMQ_WERROR ENABLE_ANALYSIS ZMQ_BUILD_FRAMEWORK)
    set(${hailstone_zmq_off} OFF CACHE BOOL "" FORCE)
  endforeach()
  set(BUILD_STATIC ON CACHE BOOL "" FORCE)
  # libzmq derives _WIN32_WINNT from CMAKE_SYSTEM_VERSION, which a cross build (MSVC under Wine) leaves unset, and
  # then passes -D_WIN32_WINNT="" (sdkddkver.h's C1017). Windows 10 is the client's floor.
  if(WIN32)
    set(ZMQ_WIN32_WINNT 0x0A00 CACHE STRING "" FORCE)
  endif()
  set(hailstone_zmq_policy_minimum "${CMAKE_POLICY_VERSION_MINIMUM}")
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
  add_subdirectory(${libzmq_SOURCE_DIR} ${libzmq_BINARY_DIR} EXCLUDE_FROM_ALL SYSTEM)
  set(CMAKE_POLICY_VERSION_MINIMUM "${hailstone_zmq_policy_minimum}")
  if(NOT TARGET libzmq-static)
    message(FATAL_ERROR "libzmq made no libzmq-static target; configure with -DHAILSTONE_ACTORS_ZMQ=OFF to build without it")
  endif()
endif()

# MoltenVK (Apache-2.0): Vulkan on Metal. macOS has no Vulkan of its own, so a build ships this beside the client
# (platform/paths.h bundled_vulkan_library). The release's prebuilt universal dylib, pinned with its SHA-256.
# HAILSTONE_MOLTENVK=OFF leaves it out. Native Metal needs no Vulkan driver.
if(APPLE)
  option(HAILSTONE_MOLTENVK "Ship MoltenVK beside the client (macOS)" ON)
endif()
if(APPLE AND HAILSTONE_MOLTENVK)
  FetchContent_Declare(moltenvk
    URL https://github.com/KhronosGroup/MoltenVK/releases/download/v1.4.2/MoltenVK-macos.tar
    URL_HASH SHA256=f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e
    SOURCE_SUBDIR hailstone-not-a-subproject
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(moltenvk)
  set(HAILSTONE_MOLTENVK_DYLIB ${moltenvk_SOURCE_DIR}/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib)
  set(HAILSTONE_MOLTENVK_LICENSE ${moltenvk_SOURCE_DIR}/LICENSE)
endif()
