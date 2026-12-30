cmake_minimum_required(VERSION 3.25)
# The oldest macOS a build runs on (set before project()). 13.3 is the first whose libc++ formats floating-point
# numbers (std::format of a float, std::to_chars), which the client uses; the bundled MoltenVK needs 12.0.
set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "The oldest macOS the build runs on")
project(hailstone VERSION 0.7.8 LANGUAGES C CXX)
# The release's pre-release label (SemVer: "0.1.0-alpha"); empty for a final release. With the version it is what the
# updater compares against a release's manifest (core/version.h, docs/updater.md), so change both with each release.
set(HAILSTONE_VERSION_LABEL "beta")
set(HAILSTONE_DISPLAY_VERSION "" CACHE STRING "Optional display version using this release's numeric prefix")
set(HAILSTONE_RELEASE_VERSION_OVERRIDE "" CACHE STRING "Exact release version for downstream packages")
# A nightly build's label in place of the release's ("nightly.20261126", tools/nightly.sh). SemVer ranks it above a
# "beta" label of the same version, so the updater offers a nightly the next release, not this one. Release builds reset
# it (tools/docker/release_options.sh).
set(HAILSTONE_NIGHTLY_LABEL "" CACHE STRING "A nightly build's version label, in place of the release's")
if(NOT HAILSTONE_NIGHTLY_LABEL STREQUAL "")
  set(HAILSTONE_VERSION_LABEL "${HAILSTONE_NIGHTLY_LABEL}")
endif()
if(HAILSTONE_VERSION_LABEL STREQUAL "")
  set(HAILSTONE_RELEASE_VERSION ${PROJECT_VERSION})
else()
  set(HAILSTONE_RELEASE_VERSION ${PROJECT_VERSION}-${HAILSTONE_VERSION_LABEL})
endif()
if(NOT HAILSTONE_RELEASE_VERSION_OVERRIDE STREQUAL "")
  set(HAILSTONE_RELEASE_VERSION "${HAILSTONE_RELEASE_VERSION_OVERRIDE}")
endif()

# Portable RoF2-compatible client. Plan: docs/plan.md

# A plugin is a .dylib on macOS (plugin/native_plugins.cpp), where CMake would name a MODULE library .so. Set here, it
# holds for the example, the test plugins and the server plugins built in this tree.
if(APPLE)
  set(CMAKE_SHARED_MODULE_SUFFIX ".dylib")
endif()

# A browser runs one program: every library is linked into it, the shared ones too. Only the plugins are files of their
# own, WebAssembly side modules (docs/web.md "Plugins").
if(EMSCRIPTEN)
  set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS FALSE)
  set(CMAKE_SHARED_MODULE_SUFFIX ".wasm")
  set(CMAKE_SHARED_MODULE_CREATE_C_FLAGS "-sSIDE_MODULE=1 -pthread -fwasm-exceptions")
  set(CMAKE_SHARED_MODULE_CREATE_CXX_FLAGS "-sSIDE_MODULE=1 -pthread -fwasm-exceptions")
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  add_compile_options(-pthread -fwasm-exceptions -msimd128)
  # The shared classes name Vulkan's handles. On a 32-bit target those are integers unless asked for as pointers.
  add_compile_definitions(VK_USE_64_BIT_PTR_DEFINES=1)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# CMake assigns .mm to Objective-C++ across the whole build once enabled.
# Enable it before any subprojects so they inherit its compile rules too.
if(APPLE)
  set(metal_default OFF)
  if(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64" OR
     (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64"))
    set(metal_default ON)
  endif()
  option(HAILSTONE_RENDER_METAL "Build the native Metal scene renderer (macOS 14+)" ${metal_default})
  enable_language(OBJCXX) # AVSpeechSynthesizer also runs with the Vulkan renderer.
endif()

# The build's options and settings were NMSC_* up to 0.6. One still set (on the command line, or in an older build
# folder) is taken as its HAILSTONE_* name when that is not set, so an old build folder or script keeps its settings.
get_cmake_property(_hailstone_cache CACHE_VARIABLES)
foreach(_old IN LISTS _hailstone_cache)
  if(NOT _old MATCHES "^NMSC_(.+)$")
    continue()
  endif()
  set(_new "HAILSTONE_${CMAKE_MATCH_1}")
  if(NOT DEFINED CACHE{${_new}})
    get_property(_type CACHE ${_old} PROPERTY TYPE)
    get_property(_help CACHE ${_old} PROPERTY HELPSTRING)
    if(NOT _type OR _type STREQUAL "UNINITIALIZED")
      set(_type STRING)
    endif()
    set(${_new} "$CACHE{${_old}}" CACHE ${_type} "${_help}")
    if(NOT _type STREQUAL "INTERNAL")
      message(WARNING "${_old} is now called ${_new}; the build uses its value as ${_new}")
    endif()
  elseif(NOT "$CACHE{${_old}}" STREQUAL "$CACHE{${_new}}")
    message(WARNING "${_old} is ignored: it is now called ${_new}, which is set to \"$CACHE{${_new}}\"")
  endif()
endforeach()

option(HAILSTONE_BUILD_TESTS "Build unit tests" ON)
option(HAILSTONE_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer (GCC/Clang)" OFF)
# For a developer's own measurements (docs/dev-ui.md "A Tracy build"). Never in a release: it opens a port into the
# client.
option(HAILSTONE_TRACY "Build the Tracy profiler into the client (developers only)" OFF)
# Apart, as it samples with no viewer connected too.
option(HAILSTONE_TRACY_SAMPLING "Let a HAILSTONE_TRACY build sample which function each thread is in" OFF)
if(HAILSTONE_TRACY_SAMPLING)
  if(NOT HAILSTONE_TRACY)
    message(FATAL_ERROR "HAILSTONE_TRACY_SAMPLING needs HAILSTONE_TRACY=ON")
  endif()
  if(NOT MSVC)
    # The samples' call stacks are walked by frame pointers. For every target, as a library without them ends the walk.
    add_compile_options(-fno-omit-frame-pointer)
  endif()
endif()
option(HAILSTONE_LIBFUZZER "Build libFuzzer targets (needs Clang; turns on HAILSTONE_SANITIZE)" OFF)
if(HAILSTONE_LIBFUZZER)
  set(HAILSTONE_SANITIZE ON)
endif()

if(HAILSTONE_SANITIZE AND NOT MSVC)
  # Applies to every target, including the fetched libraries, so the runtime is consistent.
  # Not the vptr check: each virtual call would name its class's typeinfo, and the renderers' classes have theirs only
  # in the renderer module, which the client loads at run time and never links.
  add_compile_options(-fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=undefined
    -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=address,undefined)
  # Let the executable provide the sanitizer runtime to SDL and both shared libraries.
  set(SDL_SHARED ON CACHE BOOL "" FORCE)
  set(SDL_STATIC OFF CACHE BOOL "" FORCE)
  set(LINKER_SUPPORTS_WL_NO_UNDEFINED OFF CACHE INTERNAL "" FORCE)
endif()

# Run clang-tidy (config in .clang-tidy) on our own sources while compiling. Needs clang-tidy on PATH.
option(HAILSTONE_CLANG_TIDY "Run clang-tidy on the engine, app and tools while building" OFF)

# The in-game browser's helper (tools/hailstone-web, docs/browser.md) on CEF's binary builds, fetched at configure
# time (a few hundred MB). Off in sanitizer builds (CEF's binaries are not instrumented) and on macOS (its app bundles
# are not done yet); without it pages open in the system's browser.
if(HAILSTONE_SANITIZE OR APPLE)
  set(HAILSTONE_BROWSER_DEFAULT OFF)
else()
  set(HAILSTONE_BROWSER_DEFAULT ON)
endif()
option(HAILSTONE_BROWSER "Build the in-game browser's helper on CEF" ${HAILSTONE_BROWSER_DEFAULT})

# Lua is built as C, so a Lua error longjmps through the C++ functions it called. MSVC's longjmp unwinds like an
# exception, but under its default /EHsc the compiler assumes extern "C" functions never throw and keeps no exact
# unwind state at their call sites: a luaL_argerror after a function's checks then ran the destructor of an object
# not made yet (the Windows CI crash, 0xc0000409, in "eq API: bad arguments are Lua errors"). /EHs keeps that state.
# The clang-cl build did not crash there; it takes the same flag.
if(MSVC)
  string(REPLACE "/EHsc" "/EHs" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
  # Toolset 14.40 (VS 17.10) made std::mutex's constructor constexpr, and code built that way crashes in _Mtx_lock
  # (0xc0000005 in MSVCP140.dll, before any window or log) when the system's msvcp140.dll is older than 14.40, even
  # with a newer redistributable listed as installed (issue #250). Microsoft's switch keeps the old constructor. It is
  # set before the dependencies so SDL3 and the rest, which share the one msvcp140.dll, are built the same way.
  add_compile_definitions(_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR)
  # The Visual Studio generator hands cl.exe a project's files in one call; /MP compiles them in parallel. Ninja and
  # clang-cl compile one file per call, so it changes nothing there.
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    add_compile_options(/MP)
  endif()
endif()

list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
include(SeparateSymbols) # before the dependencies: its compile options apply to them too
include(Dependencies)
include(Shaders)

if(MSVC)
  set(HAILSTONE_WARNINGS /W4 /permissive- /utf-8)
else()
  set(HAILSTONE_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Wno-missing-field-initializers)
endif()

if(HAILSTONE_CLANG_TIDY)
  find_program(HAILSTONE_CLANG_TIDY_EXE NAMES clang-tidy clang-tidy-18 clang-tidy-19 clang-tidy-20 REQUIRED)
  # Applied per target below, so third_party and the fetched dependencies are never analysed.
  set(HAILSTONE_TIDY_COMMAND ${HAILSTONE_CLANG_TIDY_EXE})
endif()

# One copy of the process services and CPU scene data, shared by the host
# and its same-build scene renderer. Neither depends on a second engine.
add_library(hailstone_runtime SHARED
  src/assets/actor_model_hooks.cpp
  src/assets/animation_frames.cpp
  src/assets/animation_packs.cpp
  src/assets/animation_track.cpp
  src/assets/character.cpp
  src/assets/character_dress.cpp
  src/assets/character_parts.cpp
  src/assets/eqg.cpp
  src/assets/eqg_character.cpp
  src/assets/eqg_zone.cpp
  src/core/zip_read.cpp
  src/assets/native_zone.cpp
  src/assets/native_character.cpp
  src/assets/flora.cpp
  src/assets/client_scene.cpp
  src/assets/gltf_mesh.cpp
  src/assets/ground_refine.cpp
  src/assets/item_model_hooks.cpp
  src/assets/item_stand_in.cpp
  src/assets/mesh_tangents.cpp
  src/assets/model_overrides.cpp
  src/assets/model_points.cpp
  src/assets/models_ahead.cpp
  src/assets/object_animation.cpp
  src/assets/pfs.cpp
  src/assets/png_read.cpp
  src/assets/regions.cpp
  src/assets/sky.cpp
  src/assets/sky_weather.cpp
  src/assets/spell_effects.cpp
  src/assets/texture.cpp
  src/assets/texture_overrides.cpp
  src/assets/cloth_sheet.cpp
  src/assets/wld.cpp
  src/assets/wld_detail.cpp
  src/assets/wld_particles.cpp
  src/assets/wld_zone.cpp
  src/assets/zone_fires.cpp
  src/assets/zone_flora.cpp
  src/assets/night_swarms.cpp
  src/assets/zone_hooks.cpp
  src/core/addon_dependency.cpp
  src/core/addon_manifest.cpp
  src/core/addon_source.cpp
  src/core/asset_folder.cpp
  src/core/atomic_file.cpp
  src/core/build_info.cpp
  src/core/character_look.cpp
  src/core/config.cpp
  src/core/ed25519.cpp
  src/core/file_writer.cpp
  src/core/program_thread.cpp
  src/core/frame_sections.cpp
  src/core/game_dir.cpp
  src/core/ini_file.cpp
  src/core/log.cpp
  src/core/pack_seal.cpp
  src/core/server_profile.cpp
  src/core/sha256.cpp
  src/core/shared_file_cache.cpp
  src/core/update_manifest.cpp
  src/core/version.cpp
  src/core/worker_pool.cpp
  src/game/actor_look.cpp
  src/game/anim_layers.cpp
  src/game/appearance.cpp
  src/game/appearance_data.cpp
  src/game/boats.cpp
  src/game/cloud_patches.cpp
  src/game/collision.cpp
  src/game/directed_motion.cpp
  src/game/effect_hooks.cpp
  src/game/eq_names.cpp
  src/game/eq_strings.cpp
  src/game/fog.cpp
  src/game/inventory.cpp
  src/game/item_moves.cpp
  src/game/light_list.cpp
  src/game/login_scene_camera.cpp
  src/game/mechanics/anim_select.cpp
  src/game/mechanics/collision_movement.cpp
  src/game/mechanics/controls.cpp
  src/game/mechanics/movement.cpp
  src/game/mechanics/physics.cpp
  src/game/mechanics/regions.cpp
  src/game/mechanics/remote_spawns.cpp
  src/game/nameplate_canvas.cpp
  src/game/object_collision.cpp
  src/game/breath.cpp
  src/game/particles.cpp
  src/game/path_trail.cpp
  src/game/picking.cpp
  src/game/precipitation.cpp
  src/game/race_models.cpp
  src/game/scene_fog.cpp
  src/game/scene_light.cpp
  src/game/sine_table.cpp
  src/game/spawn_animation.cpp
  src/game/spawn_heights.cpp
  src/game/spell_effect_timers.cpp
  src/game/spell_projectiles.cpp
  src/game/spell_record.cpp
  src/game/spells.cpp
  src/game/sphere_sweep.cpp
  src/game/swept_sphere.cpp
  src/game/view_distance.cpp
  src/game/weather.cpp
  src/game/weather_state.cpp
  src/game/world_state.cpp
  src/game/zone_ladders.cpp
  src/game/zone_names.cpp
  src/net/item_packets.cpp
  src/net/opcodes.cpp
  src/platform/crash_log.cpp
  src/platform/durable_file.cpp
  src/platform/gpu_ipc.cpp
  src/platform/local_time.cpp
  src/platform/mapped_file.cpp
  src/platform/paths.cpp
  src/platform/process.cpp
  src/platform/shared_file.cpp
  src/platform/shared_library.cpp
  src/platform/thread_name.cpp
  src/render/actor_lamps.cpp
  src/render/actor_layers.cpp
  src/render/actor_packs.cpp
  src/render/actor_model.cpp
  src/render/actor_animate.cpp
  src/render/head_look.cpp
  src/render/actor_draw.cpp
  src/render/ground_shade.cpp
  src/render/actor_looks.cpp
  src/render/actor_palette.cpp
  src/render/actor_parts.cpp
  src/render/actor_surface_table.cpp
  src/render/target_ring.cpp
  src/render/atmosphere.cpp
  src/render/clouds.cpp
  src/render/cover_map.cpp
  src/render/bone_boxes.cpp
  src/render/culling.cpp
  src/render/depth_tiles.cpp
  src/render/flora_rules.cpp
  src/render/flora_selection.cpp
  src/render/night_life.cpp
  src/render/fx_geometry.cpp
  src/render/gpu_cache_protocol.cpp
  src/render/gpu_requirements.cpp
  src/render/gpu_share_link.cpp
  src/render/horizon.cpp
  src/render/horizon_scenery.cpp
  src/render/lawn_tile.cpp
  src/render/leaf_sheets.cpp
  src/render/light_grid.cpp
  src/render/object_build.cpp
  src/render/object_plan.cpp
  src/render/particle_geometry.cpp
  src/render/particle_build.cpp
  src/render/spell_fill.cpp
  src/render/particle_textures.cpp
  src/render/point_shadows.cpp
  src/render/lamp_shadow_plan.cpp
  src/render/readback.cpp
  src/render/scene_helpers.cpp
  src/render/scene_lighting.cpp
  src/render/shadows.cpp
  src/render/shadow_chunks.cpp
  src/render/spirv_file.cpp
  src/render/smaa.cpp
  src/render/temporal.cpp
  src/render/texture_prepare.cpp
  src/render/tree_impostor.cpp
  src/render/upscaler_settings.cpp
  src/render/weather_look.cpp
  src/render/zone_fog.cpp
  src/render/far_reach.cpp
  src/render/far_skip.cpp
  src/render/zone_build.cpp
  src/render/zone_draw_plan.cpp
  src/render/cloth_room.cpp
  src/render/zone_geometry.cpp
  src/render/zone_liquid.cpp
  src/ui/texture_ids.cpp
)

# Keep the native implementation together. No GPU implementation is linked
# statically into the client, including the ImGui Vulkan backend.
set(HAILSTONE_VULKAN_SOURCES
  src/app/item_preview_vulkan.cpp
  src/app/nameplate_vulkan.cpp
  src/platform/gpu_external_memory.cpp
  src/platform/window_vulkan.cpp
  src/render/actor_renderer.cpp
  src/render/bloom_compute.cpp
  src/render/cloud_renderer.cpp
  src/render/sky_lut.cpp
  src/render/debug_labels.cpp
  src/render/fire_renderer.cpp
  src/render/flora_renderer.cpp
  src/render/frame_gen.cpp
  src/render/fsr3_upscaler.cpp
  src/render/gpu.cpp
  src/render/gpu_fallbacks.cpp
  src/render/gpu_shared_cache.cpp
  src/render/gpu_timer.cpp
  src/render/ground_shade_renderer.cpp
  src/render/object_renderer.cpp
  src/render/particle_renderer.cpp
  src/render/point_shadow_pass.cpp
  src/render/ray_lighting.cpp
  src/render/ray_scene.cpp
  src/render/scene_recorder.cpp
  src/render/sky_renderer.cpp
  src/render/spawn_renderer.cpp
  src/render/spell_fx_renderer.cpp
  src/render/sun_shadow_pass.cpp
  src/render/target_ring_renderer.cpp
  src/render/upscaler_provider.cpp
  src/render/vk_context.cpp
  src/render/vk_far_depth.cpp
  src/render/vma_impl.cpp
  src/render/vulkan/frame_buffers.cpp
  src/render/vulkan/scene_device.cpp
  src/render/vulkan/scene_services.cpp
  src/render/vulkan/scene_shadows.cpp
  src/render/vulkan/ui_resources.cpp
  src/render/weather_renderer.cpp
  src/render/world_decal_renderer.cpp
  src/render/world_geometry_renderer.cpp
  src/render/zone_renderer.cpp
  src/render/zone_plain_build.cpp
  src/render/depth_tiles_pass.cpp
  src/render/lawn_cull_pass.cpp
  src/render/vulkan/frame_dump.cpp
  src/render/zone_visibility.cpp
  src/ui/imgui_vk_textures.cpp
  ${imgui_vulkan_backend}
)

add_library(hailstone_engine STATIC
  src/core/item_id_lines.cpp
  src/core/zip_write.cpp
  src/core/jpeg_write.cpp
  src/core/vp8_encode.cpp
  src/core/webm_write.cpp
  src/core/addon_index.cpp
  src/core/server_index.cpp
  src/core/changelog.cpp
  src/core/binary_header.cpp
  src/core/sha1.cpp
    src/core/binary_measurement.cpp
  src/plugin/addon_bus.cpp
  src/plugin/hooks.cpp
  src/plugin/consent.cpp
  src/plugin/policy.cpp
  src/plugin/command_policy.cpp
  src/net/addon_message_packets.cpp
  src/net/sell_items.cpp
  src/net/handshake_packets.cpp
  src/net/content_feed_packets.cpp
  src/net/content_feed.cpp
  src/net/session_packets.cpp
  src/net/resume_engine.cpp
  src/net/resume_packets.cpp
  src/net/select_message_packets.cpp
  src/net/resync_state.cpp
  src/net/resync_ask.cpp
  src/net/settings_packets.cpp
  src/net/server_management_packets.cpp
  src/net/quest_npc_packets.cpp
  src/net/zone_link_packets.cpp
  src/net/zone_guide_packets.cpp
  src/net/server_files_packets.cpp
  src/net/server_files.cpp
  src/mq/buff_search.cpp
  src/mq/calc.cpp
  src/mq/tlo.cpp
  src/mq/tlo_game.cpp
  src/mq/spawn_search.cpp
  src/mq/chat_text_filter.cpp
  src/mq/map_filter.cpp
  src/mq/parse.cpp
  src/mq/commands.cpp
  src/mq/nav_commands.cpp
  src/mq/event_pattern.cpp
  src/mq/lua_mq.cpp
  src/mq/lua_mq_web.cpp
  src/mq/lua_hailstone.cpp
  src/mq/lua_mq_actors.cpp
  src/mq/lua_mq_sqlite.cpp
  src/mq/lua_mq_lfs.cpp
  src/mq/lua_mq_links.cpp
  src/mq/actor_value.cpp
  src/plugin/native_plugins.cpp
  src/plugin/native_nameplates.cpp
  src/plugin/world_geometry.cpp
  src/plugin/plugin_cache.cpp
  src/plugin/plugin_tcp.cpp
  src/plugin/ui_bridge.cpp
  src/plugin/lua_value.cpp
  src/game/conversation_journal.cpp
  src/render/ambient_probe.cpp
  src/platform/udp_socket.cpp
  src/platform/tcp_socket.cpp
  src/platform/zmq_pubsub.cpp
  src/net/session_codec.cpp
  src/net/session.cpp
  src/net/reliable_channel.cpp
  src/net/des.cpp
  src/net/login.cpp
  src/net/game_connection.cpp
  src/net/game_connection_server_management.cpp
  src/net/game_connection_spells.cpp
  src/net/game_connection_ticks.cpp
  src/net/game_connection_spell_sets.cpp
  src/net/game_connection_ability_commands.cpp
  src/net/game_connection_mounts.cpp
  src/net/game_connection_cast.cpp
  src/net/game_connection_spell_book.cpp
  src/net/game_connection_vehicle.cpp
  src/net/game_connection_directed_motion.cpp
  src/net/game_connection_items.cpp
  src/net/game_connection_augments.cpp
  src/net/game_connection_evolving.cpp
  src/net/game_connection_item_use.cpp
  src/net/game_connection_commerce.cpp
  src/net/game_connection_bank.cpp
  src/net/game_connection_item_transactions.cpp
  src/net/item_transaction_packets.cpp
  src/net/commerce_compat_packets.cpp
  src/net/game_connection_commerce_compat.cpp
  src/net/inventory_reconcile_packets.cpp
  src/net/game_connection_inventory_reconcile.cpp
  src/net/mercenary_support_packets.cpp
  src/net/game_connection_item_sort.cpp
  src/net/merchant_packets.cpp
  src/net/trade_packets.cpp
  src/net/game_connection_movement.cpp
  src/net/game_connection_abilities.cpp
  src/net/game_connection_tracking.cpp
  src/net/game_connection_tribute.cpp
  src/net/game_connection_adventure.cpp
  src/net/game_connection_dz.cpp
  src/net/game_connection_path.cpp
  src/net/game_connection_guild_bank.cpp
  src/net/game_connection_real_estate.cpp
  src/net/game_connection_housing.cpp
  src/net/ability_packets.cpp
  src/net/game_connection_doors.cpp
  src/net/game_connection_death.cpp
  src/net/door_packets.cpp
  src/net/game_connection_group.cpp
  src/net/game_connection_fellowship.cpp
  src/net/game_connection_guild_banner.cpp
  src/net/game_connection_group_search.cpp
  src/net/game_connection_marketplace.cpp
  src/net/game_connection_social.cpp
  src/net/game_connection_options.cpp
  src/net/game_connection_client.cpp
  src/net/game_connection_content.cpp
  src/net/game_connection_resume.cpp
  src/net/game_connection_petitions.cpp
  src/net/game_connection_soulmarks.cpp
  src/net/game_connection_staff_actions.cpp
  src/net/game_connection_staff_lookup.cpp
  src/net/game_connection_zone_compatibility.cpp
  src/net/game_connection_polls.cpp
  src/net/game_connection_progress.cpp
  src/net/game_connection_shroud.cpp
  src/net/game_connection_player.cpp
  src/net/game_connection_game_commands.cpp
  src/net/game_connection_names.cpp
  src/net/game_connection_rename.cpp
  src/net/rename_packets.cpp
  src/net/game_connection_market.cpp
  src/net/game_connection_mail.cpp
  src/net/game_connection_merc.cpp
  src/net/player_packets.cpp
  src/net/petition_packets.cpp
  src/net/soulmark_packets.cpp
  src/net/staff_action_packets.cpp
  src/net/staff_lookup_packets.cpp
  src/net/market_packets.cpp
  src/net/marketplace_packets.cpp
  src/game/interact.cpp
  src/game/barter.cpp
  src/game/marketplace.cpp
  src/game/xtarget.cpp
  src/game/bazaar.cpp
  src/game/feature_restrictions.cpp
  src/game/mail.cpp
  src/game/mercenary.cpp
  src/net/aa_packets.cpp
  src/net/training_packets.cpp
  src/net/tribute_packets.cpp
  src/net/adventure_packets.cpp
  src/net/aggro_packets.cpp
  src/net/dz_packets.cpp
  src/net/guild_bank_packets.cpp
  src/net/real_estate_packets.cpp
  src/net/task_packets.cpp
  src/net/shroud_packets.cpp
  src/net/reward_packets.cpp
  src/net/achievement_packets.cpp
  src/net/game_connection_rewards.cpp
  src/net/game_connection_achievements.cpp
  src/net/social_packets.cpp
  src/net/chat_server.cpp
  src/net/actor_bus.cpp
  src/net/actor_mesh.cpp
  src/game/social.cpp
  src/game/pings.cpp
  src/game/server_ext.cpp
  src/game/server_ext_chain.cpp
  src/game/chat_text.cpp
  src/game/mq_colors.cpp
  src/game/chat_windows.cpp
  src/game/client_options.cpp
  src/game/buff_overlays.cpp
  src/game/target_indicator.cpp
  src/game/mouse_look.cpp
  src/game/follow.cpp
  src/game/missiles.cpp
  src/game/slash_commands.cpp
  src/net/group_packets.cpp
  src/net/fellowship_packets.cpp
  src/net/guild_banner_packets.cpp
  src/game/fellowship_categories.cpp
  src/net/pet_packets.cpp
  src/net/augment_packets.cpp
  src/net/evolving_packets.cpp
  src/net/spell_packets.cpp
  src/game/spell_description.cpp
  src/game/spell_effect_text.cpp
  src/game/item_compare.cpp
  src/game/item_display.cpp
  src/game/augments.cpp
  src/game/camp_warning.cpp
  src/game/spell_display.cpp
  src/game/spell_slot_colors.cpp
  src/game/targeting.cpp
  src/game/gamepad_bindings.cpp
  src/game/clicks.cpp
  src/game/zoning.cpp
  src/game/death_report.cpp
  src/game/passage_of_time.cpp
  src/game/eye_control.cpp
  src/game/spell_sets.cpp
  src/game/group_role_sets.cpp
  src/game/group_search.cpp
  src/net/forwarding.cpp
  src/net/box_stream.cpp
  src/net/box_catchup.cpp
  src/net/box_receiver.cpp
  src/net/box_link.cpp
  src/net/world_packets.cpp
  src/net/zone_packets.cpp
  src/net/directed_motion_packets.cpp
  src/net/zone_compatibility_packets.cpp
  src/net/neighborhood_poll_packets.cpp
  src/core/asset_folder_choice.cpp
  src/core/character_files.cpp
  src/core/box_sets.cpp
  src/core/mq_login_db.cpp
  src/core/box_status.cpp
  src/core/character_copy.cpp
  src/core/character_import_source.cpp
  src/core/character_import_transaction.cpp
  src/core/loop_wake.cpp
  src/core/old_ui_settings.cpp
  src/web/browser_host.cpp
  src/platform/executable_path.cpp
  src/platform/message_box.cpp
  src/platform/precise_sleep.cpp
  src/platform/private_file.cpp
  src/platform/read_only_directory.cpp
  src/ui/cursor_locator.cpp
  src/ui/font_faces.cpp
  src/ui/imgui_layer.cpp
  src/ui/imgui_renderer.cpp
  src/ui/web_textures.cpp
  src/ui/asset_picker.cpp
  src/ui/dev_screens.cpp
  src/ui/mq_import.cpp
  src/ui/screen_pictures.cpp
  src/ui/spell_windows.cpp
  src/app/spell_ui.cpp
  src/app/bug_report.cpp
  src/app/startup_error.cpp
  src/app/login_launch.cpp
  src/app/box_launcher.cpp
  src/app/box_view.cpp
  src/app/hsbox_command.cpp
  src/app/box_app.cpp
  src/app/box_streamer.cpp
  src/app/box_remote_draw.cpp
  src/app/box_remote_input.cpp
  src/app/box_ui_call.cpp
  src/app/box_options.cpp
  src/app/window_commands.cpp
  src/app/player_commands.cpp
  src/app/box_console_stats.cpp
  src/app/connection_settings.cpp
  src/app/world_click.cpp
  src/app/box_remote_ui.cpp
  src/app/box_stream_link.cpp
  src/app/box_copies.cpp
  src/app/player_step.cpp
  src/app/vehicle_hulls.cpp
  src/app/navigator_env.cpp
  src/app/client_app_box.cpp
  src/app/login_scene.cpp
  src/app/login_startup.cpp
  src/app/login_scene_reach.cpp
  src/app/login_token_session.cpp
  src/app/updater.cpp
  src/app/update_install.cpp
  src/app/addon_catalog_cache.cpp
  src/app/addon_dependency_gate.cpp
  src/app/addon_fetch.cpp
  src/app/addon_hosted.cpp
  src/app/addon_cfg.cpp
  src/app/addon_install.cpp
  src/app/addon_manager.cpp
  src/app/addon_manual_remove.cpp
  src/app/addon_suggest.cpp
  src/app/server_finder.cpp
  src/app/addon_requirements.cpp
  src/app/connection_frontend.cpp
  src/app/addon_upscaler_policy.cpp
  src/app/window_icon.cpp
  src/app/item_preview_view.cpp
  src/app/item_ui.cpp
  src/app/perf_ui.cpp
  src/app/shared_memory_options.cpp
  src/app/fast_camp_option.cpp
  src/app/camp_prompt.cpp
  src/app/qol_policy.cpp
  src/app/frame_bench.cpp
  src/app/perf_gather.cpp
  src/app/viewer_crowd.cpp
  src/app/view_tour.cpp
  src/app/stats_ui.cpp
  src/app/actions_ui.cpp
  src/app/click_casting.cpp
  src/app/character_keys.cpp
  src/app/character_look_model.cpp
  src/app/actions_ui_hotbar_bindings.cpp
  src/app/hotbutton_diagnostics.cpp
  src/app/key_diagnostics.cpp
  src/app/actions_ui_sets.cpp
  src/app/actions_ui_import.cpp
  src/app/character_import_ui.cpp
  src/app/settings_profile_fields.cpp
  src/app/settings_profile_session.cpp
  src/app/settings_profile_store.cpp
  src/app/settings_profiles_ui.cpp
  src/app/group_ui.cpp
  src/app/social_ui.cpp
  src/ui/social_windows.cpp
  src/app/player_movement.cpp
  src/app/player_ladder.cpp
  src/app/movement_test.cpp
  src/ui/item_windows.cpp
  src/ui/commerce_windows.cpp
  src/app/commerce_ui.cpp
  src/app/progress_ui.cpp
  src/app/market_ui.cpp
  src/app/soulmark_ui.cpp
  src/app/staff_petition_window.cpp
  src/ui/group_windows.cpp
  src/app/ui_demo.cpp
  src/assets/character_memory.cpp
  src/assets/jpeg_read.cpp
  src/assets/look_jobs.cpp
  src/assets/gltf_character.cpp
  src/assets/legacy_particles.cpp
  src/platform/window.cpp
  src/platform/stream_window.cpp
  src/platform/pumped_work.cpp
  src/platform/mouse_capture.cpp
  src/platform/open_folder.cpp
  src/platform/folder_dialog.cpp
  src/platform/file_dialog.cpp
  src/platform/open_folder_dialog.cpp
  src/platform/http_get.cpp
  src/platform/curl_dl.cpp
  src/platform/websocket.cpp
  src/platform/credentials.cpp
  src/platform/child_processes.cpp
  src/platform/helper_process.cpp
  src/platform/gpu_power.cpp
  src/render/renderer.cpp
  src/render/display.cpp
  src/render/renderer_choice.cpp
  src/render/portable_actors.cpp
  src/render/portable_flora.cpp
  src/render/portable_effects.cpp
  src/render/portable_fx.cpp
  src/render/portable_horizon.cpp
  src/render/portable_objects.cpp
  src/render/portable_objects_gpu.cpp
  src/render/portable_particle_frame.cpp
  src/render/portable_particles.cpp
  src/render/portable_sky.cpp
  src/render/portable_weather.cpp
  src/render/portable_zone.cpp
  src/render/portable_zone_gpu.cpp
  src/render/renderer_module.cpp
  src/render/vk_context_io.cpp
  src/app/plate_test.cpp
  src/app/nameplate_layer.cpp
  src/app/nameplate_module.cpp
  src/app/nameplate_canvas_context.cpp
  src/app/nameplate_canvas_painter.cpp
  src/app/nameplate_manager_settings.cpp
  src/app/nameplate_manager_render.cpp
  src/app/nameplate_manager_presentation.cpp
  src/app/nameplate_manager_geometry.cpp
  src/app/nameplate_manager_observation.cpp
  src/app/nameplate_manager_personal.cpp
  src/app/nameplate_manager_stacking.cpp
  src/app/nameplate_input.cpp
  src/app/spawn_pick.cpp
  src/ui/lua/lua_nameplate_canvas.cpp
  src/render/graphics_tier.cpp
  src/render/pipeline_cache.cpp
  src/game/scaled_ambient.cpp
  src/game/sky_colours.cpp
  src/game/visual_surface_patch.cpp
  src/game/revamped_zone.cpp
  src/nav/nav_mesh.cpp
  src/nav/zone_nav.cpp
  src/nav/path_follower.cpp
  src/game/zone_lines.cpp
  src/game/zone_exits.cpp
  src/game/useful_npcs.cpp
  src/game/npc_collision.cpp
  src/game/mounts.cpp
  src/game/map_data.cpp
  src/game/map_files.cpp
  src/game/player_path.cpp
  src/game/atlas.cpp
  src/game/zone_routes.cpp
  src/game/character_property_sets.cpp
  src/game/player_customization.cpp
  src/game/char_create_look.cpp
  src/game/char_select_camera.cpp
  src/game/cameras.cpp
  src/game/camera_shake.cpp
  src/game/iso_camera.cpp
  src/game/click_intent.cpp
  src/game/iso_occlusion.cpp
  src/game/hit_landing.cpp
  src/game/combat.cpp
  src/game/bag_move.cpp
  src/game/item_preview.cpp
  src/game/item_sort.cpp
  src/game/kept_items.cpp
  src/game/item_links.cpp
  src/game/keymap.cpp
  src/game/hotbuttons.cpp
  src/game/character_import.cpp
  src/game/lua_social.cpp
  src/game/doors.cpp
  src/game/animated_objects.cpp
  src/game/collision_callbacks.cpp
  src/game/merchant.cpp
  src/game/bank.cpp
  src/game/bank_snapshot.cpp
  src/game/group.cpp
  src/game/alt_adv.cpp
  src/game/ability_book.cpp
  src/game/training.cpp
  src/game/guild_notes.cpp
  src/game/recent_teammates.cpp
  src/game/guild_ranks.cpp
  src/game/real_estate.cpp
  src/game/housing_layout.cpp
  src/game/placement.cpp
  src/game/text_overlay.cpp
  src/game/tasks.cpp
  src/game/reward_selection.cpp
  src/game/achievements.cpp
  src/game/task_window.cpp
  src/game/mechanics/movement_inputs.cpp
  src/game/mechanics/abilities.cpp
  src/game/mechanics/shown_stats.cpp
  src/game/mechanics/tables.cpp
  src/game/mechanics/item_stats.cpp
  src/game/mechanics/effects.cpp
  src/game/mechanics/stats.cpp
  src/game/mechanics/regen.cpp
  src/game/mechanics/skills.cpp
  src/game/mechanics/spell_math.cpp
  src/game/mechanics/sheet_builder.cpp
  src/game/mechanics/item_sums.cpp
  src/game/mechanics/ticks.cpp
  src/game/mechanics/vehicle.cpp
  src/game/mechanics/ladder.cpp
  src/game/mechanics/attack_rules.cpp
  src/game/attack_check.cpp
  src/game/spell_book.cpp
  src/game/group_rules.cpp
  src/game/quantity_dialog.cpp
  src/game/trade_rules.cpp
  src/game/tradeskill.cpp
  src/game/leadership.cpp
  src/game/leadership_bonuses.cpp
  src/game/chat_input.cpp
  src/game/hot_button_press.cpp
  src/game/hot_button_menu.cpp
  src/game/pet_buttons.cpp
  src/game/hot_button_sets.cpp
  src/game/icon_selection.cpp
  src/game/tracking.cpp
  src/game/compass.cpp
  src/game/combat_ability_menu.cpp
  src/game/cursor_drop.cpp
  src/game/item_options.cpp
  src/game/nameplate_overlap.cpp
  src/game/nameplate_style.cpp
  src/game/qol_options.cpp
  src/game/accessibility.cpp
  src/game/chat_speech.cpp
  src/game/option_commands.cpp
  src/game/output_file.cpp
  src/ui/lua/lua_host.cpp
  src/ui/lua/managed_frame.cpp
  src/ui/lua/lua_gc_live.cpp
  src/ui/lua/lua_imgui.cpp
  src/ui/lua/paint_tracking.cpp
  src/ui/lua/window_replay.cpp
  src/ui/lua/lua_code_editor.cpp
  src/ui/code_syntax.cpp
  src/ui/clipped_rows.cpp
  src/ui/remote_frame.cpp
  src/ui/ui_textures.cpp
  src/ui/ui_packs.cpp
  src/ui/ui_ini.cpp
  src/ui/layout_profile.cpp
  src/app/lua_ui.cpp
  src/app/automation.cpp
  src/app/autoexec.cpp
  src/app/navigator.cpp
  src/app/guide_path.cpp
  src/app/lua_ui_values.cpp
  src/app/lua_ui_server_management.cpp
  src/app/lua_ui_hud.cpp
  src/app/lua_ui_hotbar.cpp
  src/app/lua_ui_caps.cpp
  src/app/lua_ui_api.cpp
  src/app/lua_ui_hooks.cpp
  src/app/lua_ui_extensions.cpp
  src/app/lua_ui_plugins.cpp
  src/app/lua_ui_scripts.cpp
  src/app/lua_ui_items.cpp
  src/app/lua_ui_itemdisplay.cpp
  src/app/lua_ui_adventure.cpp
  src/app/lua_ui_tint.cpp
  src/app/lua_ui_customization.cpp
  src/app/lua_ui_dialogs.cpp
  src/app/class_colors.cpp
  src/app/lua_ui_menu.cpp
  src/app/spawn_interaction.cpp
  src/app/lua_ui_social.cpp
  src/app/recent_teammates_ui.cpp
  src/app/lua_ui_realestate.cpp
  src/app/lua_ui_progress.cpp
  src/app/lua_ui_rewards.cpp
  src/app/lua_ui_achievements.cpp
  src/app/lua_ui_group_search.cpp
  src/app/lua_ui_marketplace.cpp
  src/app/lua_ui_map.cpp
  src/app/map_pick.cpp
  src/app/lua_ui_map_overlay.cpp
  src/app/lua_ui_player.cpp
  src/app/window_notify_run.cpp
  src/app/lua_ui_market.cpp
  src/app/lua_ui_mail.cpp
  src/app/lua_ui_merc.cpp
  src/app/lua_ui_chat.cpp
  src/app/lua_ui_nameplate_manager.cpp
  src/app/lua_ui_chat_bubbles.cpp
  src/app/chat_tab_bar.cpp
  src/app/chat_bubble_feed.cpp
  src/app/chat_speech_routing.cpp
  src/app/chat_bubble_renderer.cpp
  src/app/group_indicator_options.cpp
  src/app/group_indicators.cpp
  src/app/chat_tabs_command.cpp
  src/app/lua_ui_spellbook.cpp
  src/app/lua_ui_abilities.cpp
  src/app/lua_ui_abilitybook.cpp
  src/app/lua_ui_key_diagnostics.cpp
  src/app/lua_ui_inventory_manager.cpp
  src/app/lua_ui_button_state.cpp
  src/app/lua_ui_socialedit.cpp
  src/app/lua_ui_luasocial.cpp
  src/app/lua_ui_names.cpp
  src/app/lua_ui_help.cpp
  src/app/lua_ui_layout.cpp
  src/app/lua_ui_video.cpp
  src/app/lua_ui_zoneguide.cpp
  src/app/lua_ui_compare.cpp
  src/app/lua_ui_find.cpp
  src/app/lua_ui_fellowship.cpp
  src/app/lua_ui_polls.cpp
  src/app/lua_ui_story.cpp
  src/app/lua_ui_journal.cpp
  src/app/lua_ui_login.cpp
  src/app/lua_ui_pregame.cpp
  src/app/lua_ui_stats.cpp
  src/app/lua_ui_web.cpp
  src/app/web_service.cpp
  src/app/server_links.cpp
  src/app/lua_ui_misc.cpp
  src/app/lua_ui_notes.cpp
  src/app/lua_ui_gamepad.cpp
  src/app/lua_ui_exchange.cpp
  src/app/gamepad.cpp
  src/game/mechanics/hit_by_spell.cpp
  src/game/mechanics/cast_spell.cpp
  src/game/mechanics/switches.cpp
  src/game/mechanics/touching_switch.cpp
  src/game/position_tracker.cpp
  src/game/mechanics/floor_height.cpp
  src/game/mechanics/can_i_fit_here.cpp
  src/game/mechanics/melee.cpp
  src/game/mechanics/use_skill.cpp
  src/game/mechanics/combat_ability.cpp
  src/net/movement_packets.cpp
  src/net/notice_packets.cpp
  src/app/debug_hide.cpp
  src/app/debug_m2_creature.cpp
  src/app/debug_m2_item.cpp
  src/app/debug_m2_spell.cpp
  src/app/object_index.cpp
  src/app/world_objects.cpp
  src/app/world_objects_ladder.cpp
  src/assets/sound_files.cpp
  src/assets/xmi.cpp
  src/game/sound_rules.cpp
  src/game/spell_gem.cpp
  src/game/hot_button_state.cpp
  src/game/mechanics/spell_gems.cpp
  src/game/mechanics/find_affect_slot.cpp
  src/audio/pcm.cpp
  src/audio/sound_control.cpp
  src/audio/mixer.cpp
  src/audio/xmi_player.cpp
  src/audio/sound_library.cpp
  src/audio/zone_emitters.cpp
  src/audio/music_manager.cpp
  src/audio/listener.cpp
  src/audio/environment_presets.cpp
  src/audio/audio_system.cpp
  src/audio/individual_sounds.cpp
  src/app/sound_events.cpp
  src/app/actor_emitters.cpp
  src/app/actor_glows.cpp
  src/app/drawn_actors.cpp
  src/app/camera_obstruction.cpp
  src/render/camera_fade.cpp
  src/app/spell_particles.cpp
  src/app/spell_bolts.cpp
  src/app/zone_particles.cpp
  src/app/zone_ahead.cpp
  src/app/zone_prepare.cpp
  src/app/switch_particles.cpp
  src/app/night_life.cpp
  src/audio/codec_impl.cpp
  src/platform/audio_device.cpp
  src/platform/chat_speech.cpp
)
# Third-party single-header implementations: their own warnings are not ours.
if(MSVC)
  set_source_files_properties(src/audio/codec_impl.cpp PROPERTIES COMPILE_OPTIONS "/W0")
else()
  set_source_files_properties(src/audio/codec_impl.cpp PROPERTIES COMPILE_OPTIONS "-w")
endif()
# The MQ TLO members outgrow MSVC's default object file (C1128, too many sections).
if(MSVC)
  set_source_files_properties(src/mq/tlo_game.cpp PROPERTIES COMPILE_OPTIONS "/bigobj")
endif()
# The character rules reproduce the original's x87 rounding step by step (src/game/mechanics/fpu.h): no fused
# multiply-adds there.
if(NOT MSVC)
  set_source_files_properties(
    src/game/mechanics/effects.cpp src/game/mechanics/stats.cpp src/game/mechanics/regen.cpp
    src/game/mechanics/skills.cpp src/game/mechanics/spell_math.cpp src/game/mechanics/item_stats.cpp
    src/game/mechanics/movement.cpp src/game/mechanics/movement_inputs.cpp src/game/mechanics/physics.cpp
    src/game/mechanics/abilities.cpp src/game/mechanics/item_sums.cpp src/game/mechanics/ticks.cpp
    src/game/mechanics/remote_spawns.cpp src/game/mechanics/controls.cpp src/game/mechanics/regions.cpp
    src/game/mechanics/anim_select.cpp src/game/mechanics/hit_by_spell.cpp src/game/mechanics/cast_spell.cpp
    src/game/mechanics/collision_movement.cpp src/game/sphere_sweep.cpp src/game/follow.cpp
    src/game/mechanics/switches.cpp src/game/mechanics/floor_height.cpp src/game/mechanics/can_i_fit_here.cpp
    src/audio/listener.cpp src/game/spell_gem.cpp
    src/game/mechanics/melee.cpp src/game/mechanics/use_skill.cpp src/game/fog.cpp src/game/spawn_heights.cpp
    src/game/sky_colours.cpp src/game/char_select_camera.cpp src/game/weather_state.cpp src/game/scaled_ambient.cpp src/game/missiles.cpp
    PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
set_source_files_properties(src/game/mechanics/vehicle.cpp src/game/mechanics/ladder.cpp
    PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()
target_include_directories(hailstone_engine PUBLIC src)
# The plugin SDK (sdk/hailstone_plugin.h): the host side of the C interface.
target_include_directories(hailstone_engine PRIVATE sdk)
# The build's version line (core/build_info.h), remade at each build from git.
add_custom_target(hailstone_build_info
  COMMAND ${CMAKE_COMMAND} -DSRC=${PROJECT_SOURCE_DIR} -DVERSION=${HAILSTONE_RELEASE_VERSION}
          "-DDISPLAY_VERSION=${HAILSTONE_DISPLAY_VERSION}"
          -DOUT=${PROJECT_BINARY_DIR}/generated/build_info.inc -P ${PROJECT_SOURCE_DIR}/cmake/BuildInfo.cmake
  BYPRODUCTS ${PROJECT_BINARY_DIR}/generated/build_info.inc
  VERBATIM
  COMMENT "Build version")
add_dependencies(hailstone_runtime hailstone_build_info)
set_source_files_properties(src/core/build_info.cpp PROPERTIES OBJECT_DEPENDS ${PROJECT_BINARY_DIR}/generated/build_info.inc)
target_include_directories(hailstone_engine PRIVATE ${PROJECT_BINARY_DIR}/generated)
# Lua 5.5.1 (third_party/lua, MIT), for the Lua UI (src/ui/lua): compiled as C.
file(GLOB HAILSTONE_LUA_SOURCES CONFIGURE_DEPENDS third_party/lua/*.c)
add_library(hailstone_lua STATIC ${HAILSTONE_LUA_SOURCES})
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  get_filename_component(hailstone_lua_linker "${CMAKE_LINKER}" NAME_WE)
  get_filename_component(hailstone_lua_librarian "${CMAKE_AR}" NAME_WE)
  string(TOLOWER "${hailstone_lua_linker}" hailstone_lua_linker)
  string(TOLOWER "${hailstone_lua_librarian}" hailstone_lua_librarian)
  if(hailstone_lua_linker STREQUAL "link" AND hailstone_lua_librarian MATCHES "^(lib|msvc_lib)$")
    # Optimize the interpreter and instruction-count checks together in production builds.
    set_property(SOURCE third_party/lua/lvm.c third_party/lua/ldebug.c APPEND PROPERTY
      COMPILE_OPTIONS "$<$<CONFIG:Release>:/GL>")
    set_property(TARGET hailstone_lua APPEND PROPERTY
      STATIC_LIBRARY_OPTIONS "$<$<CONFIG:Release>:/LTCG>")
    target_link_options(hailstone_lua INTERFACE "$<$<CONFIG:Release>:/LTCG>")
  endif()
endif()
target_include_directories(hailstone_lua PUBLIC third_party/lua)
set_target_properties(hailstone_lua PROPERTIES LINKER_LANGUAGE C)
if(NOT MSVC)
  target_compile_options(hailstone_lua PRIVATE -w)
  target_compile_definitions(hailstone_lua PRIVATE $<$<PLATFORM_ID:Linux>:LUA_USE_LINUX> $<$<PLATFORM_ID:Darwin>:LUA_USE_MACOSX>)
endif()
target_link_libraries(hailstone_engine PUBLIC hailstone_lua hailstone_web_protocol)
# lsqlite3 0.9.6 (third_party/lsqlite3, MIT; changed for the scripts' sandbox, see the top of lsqlite3.c), the
# MQ-style scripts' require('lsqlite3') (src/mq/lua_mq_sqlite.cpp) over SQLite (cmake/Dependencies.cmake): compiled
# as C, like Lua.
add_library(hailstone_lsqlite3 STATIC third_party/lsqlite3/lsqlite3.c)
target_include_directories(hailstone_lsqlite3 PUBLIC third_party/lsqlite3)
target_compile_definitions(hailstone_lsqlite3 PRIVATE LSQLITE_VERSION="0.9.6")
target_link_libraries(hailstone_lsqlite3 PUBLIC hailstone_lua hailstone_sqlite)
set_target_properties(hailstone_lsqlite3 PROPERTIES LINKER_LANGUAGE C)
target_compile_options(hailstone_lsqlite3 PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/w,-w>)
target_link_libraries(hailstone_engine PUBLIC hailstone_lsqlite3)
# netImgui's draw frame command (cmake/Dependencies.cmake), for ui/remote_frame.cpp alone (AGENTS.md's exception).
target_link_libraries(hailstone_engine PRIVATE hailstone_netimgui)
# The actors' mesh (platform/zmq_pubsub.h): libzmq when HAILSTONE_ACTORS_ZMQ is on (cmake/Dependencies.cmake).
if(HAILSTONE_ACTORS_ZMQ)
  target_link_libraries(hailstone_engine PRIVATE libzmq-static)
  target_compile_definitions(hailstone_engine PRIVATE HAILSTONE_HAVE_ZMQ=1 ZMQ_STATIC)
endif()
target_compile_options(hailstone_engine PRIVATE ${HAILSTONE_WARNINGS})
if(HAILSTONE_CLANG_TIDY)
  set_target_properties(hailstone_engine PROPERTIES CXX_CLANG_TIDY "${HAILSTONE_TIDY_COMMAND}")
endif()
target_compile_definitions(hailstone_engine PUBLIC VK_NO_PROTOTYPES GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
target_link_libraries(hailstone_engine PRIVATE meshoptimizer)
target_link_libraries(hailstone_engine PUBLIC imgui hailstone_audio_headers hailstone_bcdec hailstone_stb hailstone_vorbis hailstone_cgltf hailstone_recast hailstone_monocypher)
# The updater (app/updater.h, docs/updater.md): the address of the release feed's manifest, and the release key's
# public half (64 hex digits) its signature is checked with: update-key.pub at the top of the tree, or this option.
# Without a key the build has no updates.
set(HAILSTONE_UPDATE_FEED "https://github.com/projecthailstone/hailstone-client/releases/latest/download/hailstone-update.txt"
    CACHE STRING "The update manifest's address")
# The add-on index (core/addon_index.h, docs/addons.md "Suggested add-ons"), signed with the same release key.
set(HAILSTONE_ADDON_INDEX "https://raw.githubusercontent.com/projecthailstone/hailstone-addon-index/HEAD/hailstone-addon-index.txt"
    CACHE STRING "The add-on index's address; empty: no suggested add-ons")
# The server index (core/server_index.h, docs/server-index.md), signed with the add-on index key.
set(HAILSTONE_SERVER_INDEX "https://raw.githubusercontent.com/projecthailstone/hailstone-server-index/HEAD/hailstone-server-index.txt"
    CACHE STRING "The server index's address; empty: no Find servers list")
# Hailstone's page, which the login screen's GitHub button opens (docs/updater.md "What the player sees").
set(HAILSTONE_PROJECT_PAGE "https://github.com/projecthailstone/hailstone-client" CACHE STRING "Hailstone's web page")
# A server whose patcher installs Hailstone inside the EverQuest folder (<EverQuest>/hailstone/) builds with this on:
# Hailstone's folder may then be a subfolder of the asset folder (core/asset_folder_choice.h data_folder_conflict).
# Off, any folder inside the EverQuest folder is refused, as before. The EverQuest folder itself is always refused.
option(HAILSTONE_ALLOW_IN_EQ_FOLDER "Allow Hailstone's folder to be a subfolder of the EverQuest folder" OFF)
set_property(SOURCE src/core/asset_folder_choice.cpp APPEND PROPERTY COMPILE_DEFINITIONS
             HAILSTONE_ALLOW_IN_EQ_FOLDER=$<BOOL:${HAILSTONE_ALLOW_IN_EQ_FOLDER}>)
set(HAILSTONE_LEGACY_POPUP_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 of the Windows x64 preview plugin with popup slots before nameplate services")
set(HAILSTONE_LEGACY_POPUP_UI_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 of the Windows x64 preview plugin with popup slots after UI contribution services")
set(HAILSTONE_LEGACY_POPUP_BULK_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 digests of Windows x64 preview plugins with popup slots after bulk buffer services")
set(HAILSTONE_LEGACY_POPUP_SPELL_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 digests of Windows x64 preview plugins with popup slots after spell ID services")
set(HAILSTONE_LEGACY_POPUP_REFRESH_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 digests of released Windows x64 Bastion plugins with popup slots after UI refresh")
set(HAILSTONE_LEGACY_POPUP_HOSTED_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 digests of Windows x64 Bastion plugins with popup slots after hosted add-on services")
set(HAILSTONE_LEGACY_POPUP_OPTIONS_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 digests of released Windows x64 Bastion plugins with popup slots after Options sections")
set(HAILSTONE_LEGACY_POPUP_SPAWN_PAGE_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 digests of Windows x64 Bastion plugins with popup slots after paged spawn reads")
set(HAILSTONE_LEGACY_POPUP_UCS_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 digests of Windows x64 Bastion plugins with popup slots after UCS channel selection")
set(HAILSTONE_LEGACY_POPUP_UCS_RATE_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 digests of Windows x64 Bastion plugins with popup slots after the UCS rate request")
set(HAILSTONE_LEGACY_PLACEMENT_PLUGIN_SHA256 "" CACHE STRING
    "SHA-256 digests of Windows x64 preview plugins with the earlier world placement API")
foreach(legacy_sdk_option IN ITEMS HAILSTONE_LEGACY_POPUP_PLUGIN_SHA256 HAILSTONE_LEGACY_POPUP_UI_PLUGIN_SHA256
                                 HAILSTONE_LEGACY_POPUP_BULK_PLUGIN_SHA256 HAILSTONE_LEGACY_POPUP_SPELL_PLUGIN_SHA256
                                 HAILSTONE_LEGACY_POPUP_REFRESH_PLUGIN_SHA256 HAILSTONE_LEGACY_POPUP_HOSTED_PLUGIN_SHA256
                                 HAILSTONE_LEGACY_POPUP_OPTIONS_PLUGIN_SHA256 HAILSTONE_LEGACY_POPUP_SPAWN_PAGE_PLUGIN_SHA256
                                 HAILSTONE_LEGACY_POPUP_UCS_PLUGIN_SHA256 HAILSTONE_LEGACY_POPUP_UCS_RATE_PLUGIN_SHA256
                                 HAILSTONE_LEGACY_PLACEMENT_PLUGIN_SHA256)
  if("${${legacy_sdk_option}}" STREQUAL "")
    continue()
  endif()
  foreach(legacy_sdk_hash IN LISTS ${legacy_sdk_option})
    string(LENGTH "${legacy_sdk_hash}" legacy_sdk_hash_length)
    if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT legacy_sdk_hash_length EQUAL 64 OR
       NOT "${legacy_sdk_hash}" MATCHES "^[0-9a-fA-F]+$")
      message(FATAL_ERROR "${legacy_sdk_option} requires 64-digit digests on 64-bit Windows")
    endif()
  endforeach()
  string(REPLACE ";" "," legacy_sdk_digests "${${legacy_sdk_option}}")
  set_property(SOURCE src/plugin/native_plugins.cpp APPEND PROPERTY COMPILE_DEFINITIONS
               ${legacy_sdk_option}="${legacy_sdk_digests}")
endforeach()
# The plugins' WebSocket connections on Windows (platform/websocket.cpp's WinHTTP back end). Built with MSVC and
# clang-cl, tested on Windows and under Wine (docs/unknowns.md). Off, ws_open returns 0
# on Windows: a way out if it misbehaves there. Compiled either way.
option(HAILSTONE_WINHTTP_WEBSOCKET "Plugins' WebSocket connections on Windows (WinHTTP back end)" ON)
set_property(SOURCE src/platform/websocket.cpp APPEND PROPERTY COMPILE_DEFINITIONS
             HAILSTONE_WINHTTP_WEBSOCKET=$<BOOL:${HAILSTONE_WINHTTP_WEBSOCKET}>)
# AMD's ADLX interfaces (third_party/adlx, MIT), for the graphics card's power on Windows; the library is the driver's.
set_property(SOURCE src/platform/gpu_power.cpp APPEND PROPERTY INCLUDE_DIRECTORIES
             ${CMAKE_CURRENT_SOURCE_DIR}/third_party/adlx/include)
set(HAILSTONE_UPDATE_KEY_DEFAULT "")
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/update-key.pub)
  file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/update-key.pub HAILSTONE_UPDATE_KEY_DEFAULT REGEX "^[0-9a-fA-F]+$" LIMIT_COUNT 1)
endif()
set(HAILSTONE_UPDATE_KEY "${HAILSTONE_UPDATE_KEY_DEFAULT}" CACHE STRING "The release key's public half (hex); empty: no updates")
option(HAILSTONE_MANAGED_UPDATES "Let an external launcher manage Hailstone core updates" OFF)
if(HAILSTONE_MANAGED_UPDATES)
  set(HAILSTONE_ADDON_INDEX_KEY_DEFAULT "${HAILSTONE_UPDATE_KEY_DEFAULT}")
else()
  set(HAILSTONE_ADDON_INDEX_KEY_DEFAULT "${HAILSTONE_UPDATE_KEY}")
endif()
set(HAILSTONE_ADDON_INDEX_KEY "default" CACHE STRING "The shared add-on and server index key (hex or default)")
if(HAILSTONE_ADDON_INDEX_KEY STREQUAL "default")
  set(HAILSTONE_ADDON_INDEX_KEY "${HAILSTONE_ADDON_INDEX_KEY_DEFAULT}")
endif()
# The cache keeps the key of the build folder's first configure (or a -D given since): said at every configure, so a
# folder that holds another key than update-key.pub's is noticed. Release builds name it each time
# (tools/docker/release_options.sh), and tools/make_update.py refuses a binary without update-key.pub's.
if(NOT HAILSTONE_MANAGED_UPDATES AND NOT HAILSTONE_UPDATE_KEY STREQUAL HAILSTONE_UPDATE_KEY_DEFAULT)
  message(WARNING "HAILSTONE_UPDATE_KEY is not update-key.pub's key: this build takes no update signed with the "
                  "release key (configure with -DHAILSTONE_UPDATE_KEY=<update-key.pub's line> to change it)")
endif()
set_property(SOURCE src/app/updater.cpp APPEND PROPERTY COMPILE_DEFINITIONS
             HAILSTONE_UPDATE_FEED="${HAILSTONE_UPDATE_FEED}" HAILSTONE_UPDATE_KEY="${HAILSTONE_UPDATE_KEY}"
             HAILSTONE_MANAGED_UPDATES=$<BOOL:${HAILSTONE_MANAGED_UPDATES}>
             HAILSTONE_ADDON_INDEX_KEY="${HAILSTONE_ADDON_INDEX_KEY}"
             HAILSTONE_ADDON_INDEX="${HAILSTONE_ADDON_INDEX}" HAILSTONE_SERVER_INDEX="${HAILSTONE_SERVER_INDEX}"
             HAILSTONE_PROJECT_PAGE="${HAILSTONE_PROJECT_PAGE}")
target_link_libraries(hailstone_engine PUBLIC SDL3::SDL3 Vulkan::Headers volk::volk_headers GPUOpen::VulkanMemoryAllocator glm::glm ZLIB::ZLIB)
if(WIN32)
  target_link_libraries(hailstone_engine PUBLIC ws2_32 advapi32 dbghelp winhttp ole32 sapi shell32)
elseif(APPLE)
  set_source_files_properties(src/platform/chat_speech.cpp PROPERTIES LANGUAGE OBJCXX COMPILE_OPTIONS "-fobjc-arc")
  set_target_properties(hailstone_engine PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
  target_link_libraries(hailstone_engine PUBLIC "-framework Security" "-framework CoreFoundation"
                                               "-framework AVFoundation" "-framework Foundation")
else()
  target_link_libraries(hailstone_engine PUBLIC ${CMAKE_DL_LIBS}) # libsecret, opened when first used (platform/credentials.h)
endif()
if(MSVC)
  # getenv, sscanf and _wfopen are fine as used: no "use the _s form" warnings.
  target_compile_definitions(hailstone_engine PUBLIC _CRT_SECURE_NO_WARNINGS)
endif()
# Windows: the programs run with UTF-8 as their ANSI code page (Windows 10 1903 and later), so narrow file names,
# getenv and path::string() hold any name instead of '?' or an exception (cmake/utf8.manifest). MSVC-style linkers
# take a .manifest source; MinGW would need a resource file.
set(HAILSTONE_WIN_MANIFEST "")
set(HAILSTONE_WIN_CLIENT_RESOURCES "")
if(MSVC)
  set(HAILSTONE_WIN_MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/cmake/utf8.manifest)
  # The client's icon in the .exe (cmake/windows/hailstone.rc).
  set(HAILSTONE_WIN_CLIENT_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/cmake/windows/hailstone.rc)
endif()

hailstone_add_shaders(hailstone_shaders
  shaders/zone.vert
  shaders/actor_mirror.vert
  shaders/actor_mirror.frag
  shaders/object_mirror.vert
  shaders/dynamic_mirror.frag
  shaders/zone_mirror.vert
  shaders/zone_mirror.frag
  shaders/zone.frag
  shaders/zone_fog.frag
  shaders/zone_fog_up.frag
  shaders/zone_depth.frag
  shaders/spawn.vert
  shaders/spawn.frag
  shaders/actor.vert
  shaders/actor.frag
  shaders/actor_silhouette.frag
  shaders/object.vert
  shaders/object.frag
  shaders/sky.vert
  shaders/sky.frag
  shaders/atmosphere.vert
  shaders/atmosphere.frag
  shaders/sky_lut.comp
  shaders/precipitation.vert
  shaders/precipitation.frag
  shaders/particle.vert
  shaders/particle.frag
  shaders/fire.vert
  shaders/flora.vert
  shaders/flora.frag
  shaders/lawn.vert
  shaders/lawn.frag
  shaders/fire.frag
  shaders/spell_fx.vert
  shaders/spell_fx.frag
  shaders/target_ring.vert
  shaders/target_ring.frag
  shaders/world_decal.vert
  shaders/world_decal.frag
  shaders/world_geometry.vert
  shaders/world_geometry.frag
  shaders/underwater.vert
  shaders/underwater.frag
  shaders/zone_shadow.vert
  shaders/zone_shadow.frag
  shaders/zone_point_shadow.vert
  shaders/zone_point_shadow.frag
  shaders/actor_point_shadow.vert
  shaders/actor_point_shadow.frag
  shaders/actor_shadow.vert
  shaders/actor_shadow.frag
  shaders/object_shadow.vert
  shaders/object_shadow.frag
  shaders/object_point_shadow.vert
  shaders/object_point_shadow.frag
  shaders/post.vert
  shaders/post.frag
  shaders/far_history.frag
  shaders/sky_cover.frag
  shaders/sun_shafts.frag
  shaders/item_preview.frag
  shaders/ao.frag
  shaders/ao_depth_mips.frag
  shaders/ground_shade.vert
  shaders/ground_shade.frag
  shaders/plate_depth.vert
  shaders/plate_depth.frag
  shaders/bloom_down.frag
  shaders/bloom_up.frag
  shaders/fsr_easu.frag
  shaders/fsr_rcas.frag
  shaders/upscale_bilinear.frag
  shaders/temporal_prep.frag
  shaders/taa_resolve.frag
  shaders/fg_scatter.comp
  shaders/fg_fill.comp
  shaders/zone_visibility.comp
  shaders/depth_tiles.comp
  shaders/lawn_cull.comp
  shaders/zone_lamps.comp
  shaders/ray_lighting.comp
  shaders/cloud_noise.comp
  shaders/clouds.comp
  shaders/cloud_mask.comp
  shaders/fg_synth.frag
  shaders/fg_composite.frag
  shaders/hud_cache.frag
)
add_dependencies(hailstone_engine hailstone_shaders)
hailstone_add_shader_variant(hailstone_actor_preview_shader actor_preview.frag shaders/actor.frag -DHAILSTONE_PREVIEW=1)
add_dependencies(hailstone_engine hailstone_actor_preview_shader)
# The zone's light pass (render/zone_light_pass.h): zone.frag without its sample mask write.
hailstone_add_shader_variant(hailstone_zone_light_shader zone_light.frag shaders/zone.frag -DHAILSTONE_ZONE_LIGHT=1)
add_dependencies(hailstone_engine hailstone_zone_light_shader)
# The calm distance beside SMAA (shaders/far_steady.glsl): builds of their own, so the ordinary ones hold none of it.
foreach(stage zone.vert zone.frag post.frag)
  string(REPLACE "." "_" stage_target ${stage})
  hailstone_add_shader_variant(hailstone_steady_${stage_target}_shader steady_${stage} shaders/${stage} -DHAILSTONE_FAR_STEADY=1)
  add_dependencies(hailstone_engine hailstone_steady_${stage_target}_shader)
endforeach()
# The zone's plain surfaces (render/zone_plain_build.h): the opaque and light-pass builds with them fixed on.
hailstone_add_shader_variant(hailstone_plain_zone_shader plain_zone.frag shaders/zone.frag -DHAILSTONE_ZONE_PLAIN=1)
hailstone_add_shader_variant(hailstone_steady_plain_zone_shader steady_plain_zone.frag shaders/zone.frag
                             -DHAILSTONE_FAR_STEADY=1 -DHAILSTONE_ZONE_PLAIN=1)
hailstone_add_shader_variant(hailstone_plain_zone_light_shader plain_zone_light.frag shaders/zone.frag
                             -DHAILSTONE_ZONE_LIGHT=1 -DHAILSTONE_ZONE_PLAIN=1)
hailstone_add_shader_variant(hailstone_classic_zone_shader classic_zone.frag shaders/zone.frag
                             -DHAILSTONE_ZONE_CLASSIC=1)
add_dependencies(hailstone_engine hailstone_plain_zone_shader hailstone_steady_plain_zone_shader
                 hailstone_plain_zone_light_shader hailstone_classic_zone_shader)
# The solid characters and objects of a tile-based GPU (DeviceCaps::tile_memory): no discard and no sample mask.
hailstone_add_shader_variant(hailstone_actor_solid_shader actor_solid.frag shaders/actor.frag -DHAILSTONE_SOLID=1)
hailstone_add_shader_variant(hailstone_object_solid_shader object_solid.frag shaders/object.frag -DHAILSTONE_SOLID=1
                             -DHAILSTONE_TILE=1)
hailstone_add_shader_variant(hailstone_tile_zone_light_shader tile_zone_light.frag shaders/zone.frag
                             -DHAILSTONE_ZONE_LIGHT=1 -DHAILSTONE_TILE=1)
# The passes at a frame's end for a GPU with tile memory: the zone's fog in the final pass, and bloom in compute.
hailstone_add_shader_variant(hailstone_post_fused_shader post_fused.frag shaders/post.frag -DHAILSTONE_FUSED_FOG=1)
hailstone_add_shader_variant(hailstone_bloom_down_shader bloom_down.comp shaders/bloom.comp)
hailstone_add_shader_variant(hailstone_bloom_up_shader bloom_up.comp shaders/bloom.comp -DHAILSTONE_BLOOM_UP=1)
add_dependencies(hailstone_engine hailstone_actor_solid_shader hailstone_object_solid_shader hailstone_post_fused_shader
                 hailstone_bloom_down_shader hailstone_bloom_up_shader hailstone_tile_zone_light_shader)
hailstone_add_point_shadow_layer_shaders(hailstone_point_shadow_layer_shaders)
add_dependencies(hailstone_engine hailstone_point_shadow_layer_shaders)
hailstone_add_fsr3_shaders(hailstone_fsr3_shaders)
add_dependencies(hailstone_engine hailstone_fsr3_shaders)
hailstone_add_smaa_shaders(hailstone_smaa_shaders)
add_dependencies(hailstone_engine hailstone_smaa_shaders)

# The client's folder (docs/layout.md): the build makes it in build/hailstone/, as an install does. The binary,
# shaders/, ui/ and the runtime DLLs; the data Hailstone writes (hailstone.ini, servers/, logs/ ...) lands beside them,
# since a dev build's folder is writable. $<0:> keeps multi-config generators from adding a Debug/Release level.
set(HAILSTONE_TREE_DIR ${PROJECT_BINARY_DIR}/hailstone)
# Builds before the folder put the binary itself at build/hailstone: that file has to make way for the folder.
if(EXISTS ${HAILSTONE_TREE_DIR} AND NOT IS_DIRECTORY ${HAILSTONE_TREE_DIR})
  file(REMOVE ${HAILSTONE_TREE_DIR})
endif()

# The example compiled plugin (plugins/example): plain C against sdk/hailstone_plugin.h, in build/hailstone/plugins.
if(EMSCRIPTEN)
  set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS TRUE) # for the plugins below alone
endif()
add_library(MQ2Example MODULE plugins/example/MQ2Example.c)
target_include_directories(MQ2Example PRIVATE sdk)
set_target_properties(MQ2Example PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/plugins$<0:>
                                            RUNTIME_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/plugins$<0:>)

# HSMono (the MQ2Mono port), a repository of its own: built with the client when cloned into plugins/hsmono (ignored
# here, as the server plugins below are).
set(HSMONO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/plugins/hsmono")
if(EXISTS "${HSMONO_DIR}/CMakeLists.txt")
    message(STATUS "Found optional subproject: HSMono")
    add_subdirectory("${HSMONO_DIR}")
endif()

# The example upscaler provider (plugins/example/upscaler): plain C against sdk/hailstone_upscaler.h, in
# build/hailstone/upscalers/example/example.<so|dll|dylib> (render/upscaler_provider.h finds it by its folder's name).
add_library(ExampleUpscaler MODULE plugins/example/upscaler/example.c)
target_include_directories(ExampleUpscaler PRIVATE sdk)
target_link_libraries(ExampleUpscaler PRIVATE Vulkan::Headers)
# (MSVC's import library and .exp go to a folder of the target's own: the test fixture below has the same name.)
set_target_properties(ExampleUpscaler PROPERTIES PREFIX "" OUTPUT_NAME example
                      LIBRARY_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/upscalers/example$<0:>
                      RUNTIME_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/upscalers/example$<0:>
                      ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/upscaler-libs/ExampleUpscaler)

# The server plugins are kept in repositories of their own and reach players as add-ons (docs/addons.md): the NMS
# server's (projecthailstone/hailstone-nms) and the Project Triune server's (projecthailstone/hailstone-projecttriune,
# private). Cloned into plugins/nms or plugins/projecttriune (both ignored here), each is built from its own
# CMakeLists.txt (the nms and projecttriune targets, in build/hailstone/plugins/<name>/), and its logic
# (HAILSTONE_NMS_LOGIC, HAILSTONE_TRIUNE_LOGIC) and tests (HAILSTONE_NMS_TESTS, HAILSTONE_TRIUNE_TESTS) join the tests. Without the
# folder nothing of it is built.
set(HAILSTONE_HAS_NMS OFF)
set(HAILSTONE_NMS_LOGIC)
set(HAILSTONE_NMS_TESTS)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/plugins/nms/CMakeLists.txt)
  add_subdirectory(plugins/nms)
  set(HAILSTONE_HAS_NMS ON)
endif()
set(HAILSTONE_HAS_TRIUNE OFF)
set(HAILSTONE_TRIUNE_LOGIC)
set(HAILSTONE_TRIUNE_TESTS)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/plugins/projecttriune/CMakeLists.txt)
  add_subdirectory(plugins/projecttriune)
  set(HAILSTONE_HAS_TRIUNE ON)
endif()
if(EMSCRIPTEN)
  set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS FALSE)
endif()

add_executable(hailstone src/app/main.cpp src/app/client_app.cpp src/app/client_app_ui.cpp src/app/client_app_draw.cpp src/app/target_ring.cpp src/app/client_app_input.cpp src/app/client_app_testdrive.cpp src/app/client_app_pick.cpp src/app/client_app_iso.cpp src/app/client_app_items.cpp src/app/client_app_player.cpp src/app/client_app_zone.cpp src/app/client_app_device.cpp src/app/client_app_pregame.cpp src/app/client_app_options.cpp src/app/client_app_commands.cpp src/app/client_app_info.cpp src/app/client_app_web.cpp src/app/client_app_login.cpp src/app/client_app_login_scene.cpp src/app/client_app_gamepad.cpp src/app/client_app_bugreport.cpp src/app/client_app_update.cpp src/app/client_app_addons.cpp src/app/client_app_server_index.cpp src/app/client_app_addon_upscaler.cpp src/app/client_app_perf_gather.cpp src/app/input_script.cpp src/app/model_viewer.cpp src/app/model_viewer_vulkan.cpp src/app/portable_model.cpp src/app/model_batch.cpp src/app/model_batch_spells.cpp ${HAILSTONE_WIN_MANIFEST} ${HAILSTONE_WIN_CLIENT_RESOURCES})
target_sources(hailstone PRIVATE src/app/client_app_chat_bubbles.cpp
  src/app/client_app_stream.cpp
  src/app/client_app_pings.cpp src/app/ping_art.cpp
  src/app/client_app_vulkan.cpp src/app/client_app_portable.cpp
  src/app/zone_viewer.cpp src/app/zone_viewer_vulkan.cpp)
target_sources(hailstone PRIVATE src/app/client_app_import.cpp)
target_sources(hailstone PRIVATE src/app/client_app_profiles.cpp)
target_compile_options(hailstone PRIVATE ${HAILSTONE_WARNINGS})
# Windows: a Release (or MinSizeRel) client is a GUI program, so no console window opens beside it; main() stays the
# entry point. Other builds keep the console for the log. Errors that stop a start are shown in a dialog either way
# (app/startup_error.h), and the log is in logs/hailstone.log.
if(MSVC)
  target_link_options(hailstone PRIVATE $<$<CONFIG:Release,MinSizeRel>:/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup>)
endif()
if(HAILSTONE_CLANG_TIDY)
  set_target_properties(hailstone PROPERTIES CXX_CLANG_TIDY "${HAILSTONE_TIDY_COMMAND}")
endif()
target_link_libraries(hailstone PRIVATE hailstone_engine)
# The window's own sources (ClientApp's members and their inline code in client_app_internal.h) outgrow MSVC's default
# object file in a Debug build (C1128, too many sections).
if(MSVC)
  target_compile_options(hailstone PRIVATE /bigobj)
endif()
set_target_properties(hailstone PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}$<0:>)
hailstone_separate_symbols(hailstone)
if(EMSCRIPTEN)
  include(WebClient)
endif()
if(NOT EMSCRIPTEN)
  # A box: one character played without a window or GPU (docs/research/headless-boxes.md), beside the client.
  add_executable(hailstone_box src/app/box_main.cpp ${HAILSTONE_WIN_MANIFEST})
  target_compile_options(hailstone_box PRIVATE ${HAILSTONE_WARNINGS})
  if(MSVC)
    target_link_options(hailstone_box PRIVATE $<$<CONFIG:Release,MinSizeRel>:/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup>)
  endif()
  if(HAILSTONE_CLANG_TIDY)
    set_target_properties(hailstone_box PROPERTIES CXX_CLANG_TIDY "${HAILSTONE_TIDY_COMMAND}")
  endif()
  target_link_libraries(hailstone_box PRIVATE hailstone_engine)
  set_target_properties(hailstone_box PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}$<0:>)
endif()

set_target_properties(meshoptimizer PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(hailstone_runtime PRIVATE src sdk ${PROJECT_BINARY_DIR}/generated)
target_compile_options(hailstone_runtime PRIVATE ${HAILSTONE_WARNINGS})
target_compile_definitions(hailstone_runtime PRIVATE VK_NO_PROTOTYPES GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
target_link_libraries(hailstone_runtime PRIVATE imgui hailstone_bcdec hailstone_stb hailstone_cgltf
  hailstone_monocypher meshoptimizer SDL3::SDL3 Vulkan::Headers volk::volk_headers
  GPUOpen::VulkanMemoryAllocator glm::glm ZLIB::ZLIB)
if(MSVC)
  target_compile_definitions(hailstone_runtime PRIVATE _CRT_SECURE_NO_WARNINGS)
  # A DLL can export 65535 symbols, and WINDOWS_EXPORT_ALL_SYMBOLS below exports every function in the objects. Leave
  # out the inline and template functions their own file never uses (LNK1189 without this).
  target_compile_options(hailstone_runtime PRIVATE /Zc:inline)
endif()
if(WIN32)
  target_link_libraries(hailstone_runtime PRIVATE ws2_32 advapi32 dbghelp winhttp ole32 shell32)
elseif(APPLE)
  target_link_libraries(hailstone_runtime PRIVATE "-framework Security" "-framework CoreFoundation")
else()
  target_link_libraries(hailstone_runtime PRIVATE ${CMAKE_DL_LIBS})
endif()
set_target_properties(hailstone_runtime imgui PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)

if(HAILSTONE_TRACY)
  # Public, so that every module agrees on what core/profile.h is. Tracy itself stays inside the runtime.
  target_compile_definitions(hailstone_runtime PUBLIC HAILSTONE_TRACY=1)
  target_sources(hailstone_runtime PRIVATE src/core/profile.cpp src/core/gpu_memory.cpp)
  target_link_libraries(hailstone_runtime PRIVATE hailstone_tracy)
endif()

hailstone_separate_symbols(imgui)
hailstone_separate_symbols(hailstone_runtime)

# SDL and ImGui each own process-wide state. Modules share both with the host.
get_target_property(HAILSTONE_SDL_TYPE SDL3::SDL3 TYPE)
if(HAILSTONE_SDL_TYPE STREQUAL "STATIC_LIBRARY" AND NOT EMSCRIPTEN) # the browser build is one program
  message(FATAL_ERROR "Renderer modules need shared SDL3. Configure SDL_SHARED=ON.")
endif()
# The renderer module, private to the installation and separate from gameplay plugins. The client loads it from
# renderers/ at start (render/renderer_module.h). SHARED, not MODULE: the tests and the GPU lab link it.
add_library(hailstone_vulkan SHARED src/render/vulkan/module.cpp ${HAILSTONE_VULKAN_SOURCES})
target_compile_options(hailstone_vulkan PRIVATE ${HAILSTONE_WARNINGS})
target_include_directories(hailstone_vulkan PRIVATE src sdk ${PROJECT_BINARY_DIR}/generated)
target_link_libraries(hailstone_vulkan PRIVATE SDL3::SDL3 hailstone_runtime imgui Vulkan::Headers
  volk::volk_headers GPUOpen::VulkanMemoryAllocator glm::glm ZLIB::ZLIB hailstone_bcdec hailstone_stb)
target_compile_definitions(hailstone_vulkan PRIVATE VK_NO_PROTOTYPES GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
set_target_properties(hailstone_vulkan PROPERTIES PREFIX "" WINDOWS_EXPORT_ALL_SYMBOLS ON
  LIBRARY_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/renderers$<0:>
  RUNTIME_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/renderers$<0:>)
if(APPLE)
  set_target_properties(hailstone_vulkan PROPERTIES SUFFIX ".dylib" INSTALL_RPATH "@loader_path/..")
elseif(UNIX)
  set_target_properties(hailstone_vulkan PROPERTIES INSTALL_RPATH "$ORIGIN/..")
endif()
if(HAILSTONE_TRACY)
  target_sources(hailstone_vulkan PRIVATE src/render/pass_counters.cpp)
endif()
hailstone_separate_symbols(hailstone_vulkan)
if(NOT EMSCRIPTEN)
  add_dependencies(hailstone hailstone_vulkan)
endif()
install(TARGETS hailstone_vulkan LIBRARY DESTINATION renderers RUNTIME DESTINATION renderers)
# The client and the module each carry the build they were compiled in, and must agree (render/renderer_module.cpp).
add_dependencies(hailstone_engine hailstone_build_info)
add_dependencies(hailstone_vulkan hailstone_build_info)
set_source_files_properties(src/render/renderer_module.cpp src/render/vulkan/module.cpp
  PROPERTIES OBJECT_DEPENDS ${PROJECT_BINARY_DIR}/generated/build_info.inc)
add_dependencies(hailstone_vulkan hailstone_shaders hailstone_fsr3_shaders hailstone_smaa_shaders)
if(MSVC)
  target_compile_definitions(hailstone_vulkan PRIVATE _CRT_SECURE_NO_WARNINGS)
elseif(UNIX AND NOT APPLE AND NOT HAILSTONE_SANITIZE)
  target_link_options(hailstone_runtime PRIVATE "LINKER:--no-undefined")
  target_link_options(hailstone_vulkan PRIVATE "LINKER:--no-undefined")
endif()
target_link_libraries(hailstone_engine PUBLIC hailstone_runtime)

# Both modules compile the very same pass implementations. In Metal the
# module-private command table and resource handles refer to Metal objects.
if(APPLE)
  if(HAILSTONE_RENDER_METAL)
    set(metal_scene ${HAILSTONE_VULKAN_SOURCES})
    list(REMOVE_ITEM metal_scene src/render/vma_impl.cpp)
    add_library(hailstone_metal MODULE src/render/vulkan/module.cpp ${metal_scene}
      src/render/metal/device.mm src/render/metal/resources.mm
      src/render/metal/pipelines.mm src/render/metal/pipeline_store.mm src/render/metal/bindings.mm src/render/metal/commands.mm
      src/render/metal/metalfx.mm)
    if(HAILSTONE_TRACY)
      target_sources(hailstone_metal PRIVATE src/render/pass_counters.cpp)
    endif()
    target_compile_options(hailstone_metal PRIVATE ${HAILSTONE_WARNINGS}
      "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
    target_include_directories(hailstone_metal PRIVATE src sdk ${PROJECT_BINARY_DIR}/generated)
    target_compile_definitions(hailstone_metal PRIVATE HAILSTONE_METAL_MODULE VOLK_NAMESPACE
      VK_NO_PROTOTYPES GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
    target_link_libraries(hailstone_metal PRIVATE SDL3::SDL3 hailstone_runtime imgui Vulkan::Headers
      volk::volk_headers GPUOpen::VulkanMemoryAllocator glm::glm ZLIB::ZLIB hailstone_bcdec hailstone_stb
      "-framework Foundation" "-framework Metal" "-framework MetalFX" "-framework QuartzCore")
    set_target_properties(hailstone_metal PROPERTIES PREFIX "" SUFFIX ".dylib"
      CXX_VISIBILITY_PRESET hidden OBJCXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
      OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF
      LIBRARY_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/renderers$<0:> INSTALL_RPATH "@loader_path/..")
    add_dependencies(hailstone_metal hailstone_build_info)
    include(cmake/MetalShaders.cmake)
    hailstone_metal_shaders(hailstone_metal)
    add_dependencies(hailstone hailstone_metal)
    install(TARGETS hailstone_metal LIBRARY DESTINATION renderers)
  endif()
endif()

set(volk_probes
    tests/stream_readback_test.cpp
    tests/vulkan_render_test.cpp tests/far_depth_test.cpp tests/renderer_lifecycle_test.cpp tests/visibility_probe_test.cpp
    tests/vulkan_failure_test.cpp tests/vulkan_swapchain_test.cpp src/render/tsnc_probe.cpp src/render/visibility_probe.cpp
    src/platform/gpu_external_memory_export.cpp tools/gpu_share_probe.cpp tools/gpu_asset_probe.cpp
    tools/world_geometry_probe.cpp tools/gpu_lab/gpu_asset_view_probe.cpp tools/gpu_lab/gpu_cache_broker.cpp
    tools/gpu_lab/gpu_share_capabilities.cpp)

if(WIN32)
  # Updating a DLL implementation alone need not relink the importing executable.
  # Keep the development tree and the tests on the same build in that case too.
  foreach(library imgui hailstone_runtime)
    add_custom_command(TARGET ${library} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory ${HAILSTONE_TREE_DIR}
      COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:${library}> ${HAILSTONE_TREE_DIR}
      VERBATIM)
  endforeach()
  # The test and probe executables live in the build root. The client and
  # installed trees get the module only under renderers/.
  add_custom_command(TARGET hailstone_vulkan POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:hailstone_vulkan> $<TARGET_FILE_DIR:hailstone_runtime>
    VERBATIM)

  # Only lab programs and test probes call Volk directly. On Windows its dispatch
  # pointers are DLL data, so the module must export its table and these must import it.
  # WINDOWS_EXPORT_ALL_SYMBOLS alone is not enough: CMake on Linux (MSVC under Wine,
  # docs/ci.md) lists the exports with llvm-nm and leaves out uninitialised data.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${volk_SOURCE_DIR}/volk.h")
  file(READ "${volk_SOURCE_DIR}/volk.h" volk_header)
  foreach(way export import)
    string(REPLACE "extern PFN_vk" "extern __declspec(dll${way}) PFN_vk" volk_${way} "${volk_header}")
    file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/generated/volk_${way}/volk.h" CONTENT "${volk_${way}}" @ONLY)
  endforeach()
  set_property(SOURCE src/render/vk_context.cpp APPEND PROPERTY # it holds Volk's implementation
    INCLUDE_DIRECTORIES "${PROJECT_BINARY_DIR}/generated/volk_export")
  set_property(SOURCE ${volk_probes} APPEND PROPERTY
    INCLUDE_DIRECTORIES "${PROJECT_BINARY_DIR}/generated/volk_import")
else()
  # Export a single dispatch table for the GPU tests and lab tools. Use Volk's
  # C++ namespace so its data cannot interpose the Vulkan loader's C functions.
  target_compile_definitions(hailstone_vulkan PRIVATE VOLK_DEFAULT_VISIBILITY VOLK_NAMESPACE)
  set_property(SOURCE ${volk_probes} APPEND PROPERTY COMPILE_DEFINITIONS VOLK_NAMESPACE)
endif()

# The OpenGL renderer: a module that draws the scene from a list (render/rhi.h). It finds OpenGL through SDL's window, so
# it links no OpenGL library.
if(NOT APPLE)
  option(HAILSTONE_RENDER_OPENGL "Build the OpenGL renderer module" ON)
  if(HAILSTONE_RENDER_OPENGL)
    include(cmake/OpenGLShaders.cmake)
    if(EMSCRIPTEN)
      add_library(hailstone_opengl STATIC src/render/opengl/backend.cpp) # no modules in a browser: linked in
      target_link_libraries(hailstone PRIVATE hailstone_opengl)
      # It takes the addresses of functions written in JavaScript (GL's), which a program that loads plugins has no
      # fixed place for.
      set_target_properties(hailstone_opengl PROPERTIES POSITION_INDEPENDENT_CODE ON)
    else()
      add_library(hailstone_opengl MODULE src/render/opengl/backend.cpp)
    endif()
    target_compile_options(hailstone_opengl PRIVATE ${HAILSTONE_WARNINGS})
    target_include_directories(hailstone_opengl PRIVATE src ${PROJECT_BINARY_DIR}/generated)
    target_include_directories(hailstone_opengl SYSTEM PRIVATE third_party/smaa)
    target_link_libraries(hailstone_opengl PRIVATE SDL3::SDL3)
    set_target_properties(hailstone_opengl PROPERTIES PREFIX "" INSTALL_RPATH "$ORIGIN/.."
      LIBRARY_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/renderers$<0:>)
    hailstone_separate_symbols(hailstone_opengl)
    add_dependencies(hailstone hailstone_opengl)
    add_dependencies(hailstone_opengl hailstone_build_info)
    set_source_files_properties(src/render/opengl/backend.cpp
      PROPERTIES OBJECT_DEPENDS ${PROJECT_BINARY_DIR}/generated/build_info.inc)
    install(TARGETS hailstone_opengl LIBRARY DESTINATION renderers)
  endif()
endif()

# The Direct3D 12 renderer: the same kind of module. Windows only.
if(WIN32)
  # Its shaders need the Windows SDK's compiler, which a cross-build with xwin does not have.
  find_program(HAILSTONE_FXC NAMES fxc fxc.exe
    HINTS "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkVerBinPath}/arm64"
          "$ENV{WindowsSdkDir}/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")
  # The zone's shaders through DXC where it is found (cmake/D3D12Shaders.cmake); a machine that builds for Windows
  # from Linux can name its own (HAILSTONE_DXC, a native build signs its DXIL). Without it they stay FXC's.
  find_program(HAILSTONE_DXC NAMES dxc dxc.exe
    HINTS "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkVerBinPath}/arm64"
          "$ENV{WindowsSdkDir}/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")
  set(dx12_default ON)
  if(NOT HAILSTONE_FXC)
    set(dx12_default OFF)
  endif()
  option(HAILSTONE_RENDER_DX12 "Build the Direct3D 12 renderer module (needs the Windows SDK's fxc)" ${dx12_default})
  if(HAILSTONE_RENDER_DX12 AND NOT HAILSTONE_FXC)
    message(FATAL_ERROR "HAILSTONE_RENDER_DX12 needs the Windows SDK's fxc: set HAILSTONE_FXC, or turn it off")
  endif()
  if(NOT HAILSTONE_RENDER_DX12)
    message(STATUS "The Direct3D 12 renderer is not built")
  else()
    include(cmake/D3D12Shaders.cmake)
    add_library(hailstone_dx12 MODULE src/render/d3d12/backend.cpp)
    target_compile_options(hailstone_dx12 PRIVATE ${HAILSTONE_WARNINGS})
    target_include_directories(hailstone_dx12 PRIVATE src ${PROJECT_BINARY_DIR}/generated)
    target_link_libraries(hailstone_dx12 PRIVATE SDL3::SDL3 d3d12 dxgi)
    set_target_properties(hailstone_dx12 PROPERTIES PREFIX ""
      LIBRARY_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/renderers$<0:>)
    hailstone_dx12_shaders(hailstone_dx12)
    hailstone_separate_symbols(hailstone_dx12)
    add_dependencies(hailstone hailstone_dx12)
    add_dependencies(hailstone_dx12 hailstone_build_info)
    set_source_files_properties(src/render/d3d12/backend.cpp
      PROPERTIES OBJECT_DEPENDS ${PROJECT_BINARY_DIR}/generated/build_info.inc)
    install(TARGETS hailstone_dx12 LIBRARY DESTINATION renderers)
  endif()
endif()

# Shaders are looked up next to the executable.
add_custom_command(TARGET hailstone POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${HAILSTONE_SHADER_OUT} $<TARGET_FILE_DIR:hailstone>/shaders)
if(WIN32)
  add_custom_command(TARGET hailstone POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:hailstone> $<TARGET_FILE_DIR:hailstone>
    COMMAND_EXPAND_LISTS)
endif()
# The Lua UI packs (ui/<name>) next to the executable, kept in step with the source (cmake/SyncUiPacks.cmake): a
# changed script is copied, a removed one deleted, the others left as they are (so the running client reloads only
# what changed); other packs there are left alone. A target of its own with no output, so it runs on every build, not
# only when the executable relinks (a Lua-only change used to reach the folder only with a manual copy); hailstone
# depends on it, so building just that target (Visual Studio's F5) syncs too.
add_custom_target(hailstone_ui_sync ALL
  COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/ui -DDST=$<TARGET_FILE_DIR:hailstone>/ui
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/SyncUiPacks.cmake
  COMMENT "Syncing the Lua UI packs"
  VERBATIM)
add_dependencies(hailstone hailstone_ui_sync)
add_custom_command(TARGET hailstone POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/icons $<TARGET_FILE_DIR:hailstone>/icons
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/pictures $<TARGET_FILE_DIR:hailstone>/pictures
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/flora $<TARGET_FILE_DIR:hailstone>/flora
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/scenes $<TARGET_FILE_DIR:hailstone>/scenes
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/fonts $<TARGET_FILE_DIR:hailstone>/fonts
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.md $<TARGET_FILE_DIR:hailstone>)
if(HAILSTONE_MOLTENVK_DYLIB)
  add_custom_command(TARGET hailstone POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${HAILSTONE_MOLTENVK_DYLIB} $<TARGET_FILE_DIR:hailstone>)
endif()

# cmake --install build --prefix <dir> gives the same folder: <dir>/hailstone(.exe), shaders/, ui/, icons/, pictures/, scenes/, CHANGELOG.md and the shared
# libraries the build made (SDL3 when it was fetched), found through an rpath of the binary's own folder. Only these
# shipped parts are installed; an update replaces them and leaves the player's data beside them alone. The example
# plugin is its own component (cmake --install build --component examples), and so are the server plugins when
# checked out (--component nms, --component projecttriune). A release ships neither: they are add-ons.
if(APPLE)
  set_target_properties(hailstone PROPERTIES INSTALL_RPATH "@executable_path")
  set_target_properties(imgui hailstone_runtime PROPERTIES INSTALL_RPATH "@loader_path")
elseif(UNIX)
  set_target_properties(hailstone PROPERTIES INSTALL_RPATH "$ORIGIN")
  set_target_properties(imgui hailstone_runtime PROPERTIES INSTALL_RPATH "$ORIGIN")
endif()
install(TARGETS hailstone RUNTIME DESTINATION .)
if(NOT WIN32)
  install(TARGETS hailstone_runtime imgui LIBRARY DESTINATION .)
endif()
install(DIRECTORY ${HAILSTONE_SHADER_OUT}/ DESTINATION shaders FILES_MATCHING PATTERN "*.spv"
        PATTERN "tsnc_probe.comp.spv" EXCLUDE PATTERN "visibility_probe.comp.spv" EXCLUDE)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/ui/ DESTINATION ui)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/icons/ DESTINATION icons)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/pictures/ DESTINATION pictures)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/flora/ DESTINATION flora)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/scenes/ DESTINATION scenes)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/fonts/ DESTINATION fonts) # with their OFL licences (THIRD_PARTY.md)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.md DESTINATION .) # the login screen's What's new
# The licence (GPL-2.0-only, NOTICE.md) and the third-party notices travel with the binary.
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE DESTINATION . RENAME LICENSE.txt)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/NOTICE.md ${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY.md DESTINATION .)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/licenses/nameplate-manager.txt
              ${CMAKE_CURRENT_SOURCE_DIR}/licenses/meshoptimizer.txt DESTINATION licenses)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smaa/LICENSE.txt DESTINATION licenses RENAME smaa.txt)
install(FILES "${dr_libs_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME dr_libs.txt)
install(FILES "${ogg_SOURCE_DIR}/COPYING" DESTINATION licenses RENAME libogg.txt)
install(FILES "${vorbis_SOURCE_DIR}/COPYING" DESTINATION licenses RENAME libvorbis.txt)
if(HAILSTONE_TRACY)
  install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/licenses/tracy.txt DESTINATION licenses)
endif()
if(HAILSTONE_MOLTENVK_DYLIB)
  # macOS: Vulkan itself, beside the binary (platform/paths.h bundled_vulkan_library), with its licence.
  install(FILES ${HAILSTONE_MOLTENVK_DYLIB} DESTINATION .)
  install(FILES ${HAILSTONE_MOLTENVK_LICENSE} RENAME MoltenVK-LICENSE.txt DESTINATION .)
endif()
if(WIN32)
  install(FILES $<TARGET_RUNTIME_DLLS:hailstone> DESTINATION .)
elseif(TARGET SDL3-shared)
  get_target_property(hailstone_sdl_imported SDL3-shared IMPORTED)
  if(NOT hailstone_sdl_imported)
    install(TARGETS SDL3-shared LIBRARY DESTINATION . NAMELINK_SKIP)
  endif()
endif()

if(TARGET SDL3-shared)
  get_target_property(hailstone_sdl_imported SDL3-shared IMPORTED)
  if(NOT hailstone_sdl_imported)
    hailstone_separate_symbols_at_install(SDL3-shared .) # fetched, built with the client's flags: debug information too
  endif()
endif()
install(TARGETS MQ2Example LIBRARY DESTINATION plugins COMPONENT examples EXCLUDE_FROM_ALL) # a MODULE is a LIBRARY
install(TARGETS ExampleUpscaler LIBRARY DESTINATION upscalers/example COMPONENT examples EXCLUDE_FROM_ALL)

# The browser helper's messages and the address rules, built with the client's flags (exceptions on): the helper
# (tools/hailstone-web, CEF's flags: no exceptions, no RTTI) links them from here.
add_library(hailstone_web_protocol STATIC src/web/browser_protocol.cpp src/web/page_rules.cpp src/core/web_url.cpp src/platform/binary_stdio.cpp)
target_include_directories(hailstone_web_protocol PUBLIC src sdk)
target_compile_options(hailstone_web_protocol PRIVATE ${HAILSTONE_WARNINGS})
if(HAILSTONE_BROWSER)
  add_subdirectory(tools/hailstone-web)
endif()

# Command-line tools.
set(HAILSTONE_TOOLS pfsdump texdump texpack wlddump florascan chrdump netprobe playprobe eqgdump audiodump hailstone_check hailstone_sign hailstone_update world_geometry_probe)
foreach(tool ${HAILSTONE_TOOLS})
  add_executable(${tool} tools/${tool}.cpp ${HAILSTONE_WIN_MANIFEST})
  target_compile_options(${tool} PRIVATE ${HAILSTONE_WARNINGS})
  if(HAILSTONE_CLANG_TIDY)
    set_target_properties(${tool} PROPERTIES CXX_CLANG_TIDY "${HAILSTONE_TIDY_COMMAND}")
  endif()
  target_link_libraries(${tool} PRIVATE hailstone_engine)
endforeach()
target_link_libraries(world_geometry_probe PRIVATE hailstone_vulkan)
# Local package preparation uses the same validation and transaction installer as Add-ons.
add_executable(hailstone_addon_install_local EXCLUDE_FROM_ALL tools/addon_install_local.cpp ${HAILSTONE_WIN_MANIFEST})
target_compile_options(hailstone_addon_install_local PRIVATE ${HAILSTONE_WARNINGS})
target_link_libraries(hailstone_addon_install_local PRIVATE hailstone_engine)
if(WIN32)
  add_custom_command(TARGET hailstone_addon_install_local POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:hailstone_addon_install_local> $<TARGET_FILE_DIR:hailstone_addon_install_local>
    COMMAND_EXPAND_LISTS)
endif()

# The shared GPU texture experiment's broker, its server transport and its probes (docs/graphics.md "Shared GPU
# textures"): linked by the tools below and the tests, never by the client, which has only the importing side.
add_library(hailstone_gpu_lab STATIC
  tools/gpu_lab/gpu_cache_broker_core.cpp
  tools/gpu_lab/gpu_cache_broker.cpp
  tools/gpu_lab/gpu_share_capabilities.cpp
  tools/gpu_lab/gpu_asset_view_probe.cpp
  tools/gpu_lab/gpu_probe_scene.cpp
  src/platform/gpu_ipc_server.cpp
  src/platform/gpu_external_memory_export.cpp)
target_include_directories(hailstone_gpu_lab PUBLIC tools)
target_compile_options(hailstone_gpu_lab PRIVATE ${HAILSTONE_WARNINGS})
target_link_libraries(hailstone_gpu_lab PUBLIC hailstone_engine hailstone_vulkan)
if(WIN32)
  target_link_libraries(hailstone_gpu_lab PUBLIC bcrypt)
endif()
if(HAILSTONE_CLANG_TIDY)
  set_target_properties(hailstone_gpu_lab PROPERTIES CXX_CLANG_TIDY "${HAILSTONE_TIDY_COMMAND}")
endif()
# Headless capability queries and same-device GPU alias/readback checks; no game assets required.
add_executable(hailstone_gpu_share_probe tools/gpu_share_probe.cpp ${HAILSTONE_WIN_MANIFEST})
target_compile_options(hailstone_gpu_share_probe PRIVATE ${HAILSTONE_WARNINGS})
if(HAILSTONE_CLANG_TIDY)
  set_target_properties(hailstone_gpu_share_probe PROPERTIES CXX_CLANG_TIDY "${HAILSTONE_TIDY_COMMAND}")
endif()
target_link_libraries(hailstone_gpu_share_probe PRIVATE hailstone_gpu_lab)
list(APPEND HAILSTONE_TOOLS hailstone_gpu_share_probe)
# Offscreen real-zone sharing experiment; the playable client keeps its own renderer.
hailstone_add_shaders(hailstone_gpu_asset_probe_shaders shaders/gpu_asset_probe.vert shaders/gpu_asset_probe.frag)
add_executable(hailstone_gpu_asset_probe tools/gpu_asset_probe.cpp ${HAILSTONE_WIN_MANIFEST})
target_compile_options(hailstone_gpu_asset_probe PRIVATE ${HAILSTONE_WARNINGS})
target_compile_definitions(hailstone_gpu_asset_probe PRIVATE HAILSTONE_GPU_ASSET_SHADER_DIR="${HAILSTONE_SHADER_OUT}")
if(HAILSTONE_CLANG_TIDY)
  set_target_properties(hailstone_gpu_asset_probe PROPERTIES CXX_CLANG_TIDY "${HAILSTONE_TIDY_COMMAND}")
endif()
target_link_libraries(hailstone_gpu_asset_probe PRIVATE hailstone_gpu_lab)
add_dependencies(hailstone_gpu_asset_probe hailstone_gpu_asset_probe_shaders)
list(APPEND HAILSTONE_TOOLS hailstone_gpu_asset_probe)
# The broker clients share textures through.
add_executable(hailstone_gpu_cache_broker tools/gpu_cache_broker.cpp ${HAILSTONE_WIN_MANIFEST})
target_compile_options(hailstone_gpu_cache_broker PRIVATE ${HAILSTONE_WARNINGS})
target_link_libraries(hailstone_gpu_cache_broker PRIVATE hailstone_gpu_lab)
if(HAILSTONE_CLANG_TIDY)
  set_target_properties(hailstone_gpu_cache_broker PROPERTIES CXX_CLANG_TIDY "${HAILSTONE_TIDY_COMMAND}")
endif()
list(APPEND HAILSTONE_TOOLS hailstone_gpu_cache_broker)
# Texture packs built from the player's archives (src/texpack, docs/graphics.md "Built packs"): shared by texpack, the
# tests and Hailstone Texture Studio (projecthailstone/hailstone-texstudio, which builds against this tree). The models
# run behind texpack::Model; the studio's ncnn backend is in its own repository.
add_library(hailstone_texpack STATIC
  src/texpack/texpack.cpp
  src/texpack/upscale.cpp
  src/texpack/pack_job.cpp
  src/texpack/model_catalog.cpp
  src/texpack/materials.cpp
  src/texpack/trees.cpp)
target_compile_options(hailstone_texpack PRIVATE ${HAILSTONE_WARNINGS})
target_link_libraries(hailstone_texpack PUBLIC hailstone_engine PRIVATE hailstone_bc7enc)
target_link_libraries(texpack PRIVATE hailstone_texpack)

if(HAILSTONE_BUILD_TESTS)
  enable_testing()
  add_executable(hailstone_shared_cache_probe tools/shared_cache_probe.cpp ${HAILSTONE_WIN_MANIFEST})
  target_compile_options(hailstone_shared_cache_probe PRIVATE ${HAILSTONE_WARNINGS})
  target_link_libraries(hailstone_shared_cache_probe PRIVATE hailstone_engine)
  list(APPEND HAILSTONE_TOOLS hailstone_shared_cache_probe)
  # Keep experimental compute pipelines out of runtime targets.
  set_property(SOURCE tests/visibility_probe_test.cpp APPEND PROPERTY INCLUDE_DIRECTORIES
               "$<TARGET_PROPERTY:meshoptimizer,INTERFACE_INCLUDE_DIRECTORIES>")
  hailstone_add_shaders(hailstone_probe_shaders shaders/tsnc_probe.comp shaders/visibility_probe.comp)
  set_property(SOURCE src/render/vk_context.cpp APPEND PROPERTY COMPILE_DEFINITIONS HAILSTONE_RENDER_PROBES)
  add_executable(hailstone_tests ${HAILSTONE_WIN_MANIFEST}
    tests/gpu_share_capabilities_test.cpp
    tests/gpu_probe_scene_test.cpp
    tests/gpu_asset_view_probe_test.cpp
    tests/shared_file_test.cpp
    tests/shared_cache_test.cpp
    tests/shared_memory_options_test.cpp
    tests/shared_cache_store_test.cpp
    tests/shared_character_models_test.cpp
    tests/test_main.cpp
    tests/follow_profile_test.cpp
    tests/follow_connection_test.cpp
    tests/server_addon_services_test.cpp
    tests/item_metadata_display_test.cpp
    tests/item_metadata_loot_test.cpp
    tests/world_geometry_host_test.cpp
    tests/world_geometry_render_test.cpp
    src/assets/tsnc_probe.cpp
    src/render/tsnc_probe.cpp
    tests/tsnc_probe_test.cpp
    src/render/visibility_probe.cpp
    tests/visibility_probe_test.cpp
    tests/renderer_module_test.cpp
    tests/renderer_test.cpp
    tests/renderer_gpu_test.cpp
    tests/portable_actors_test.cpp
    tests/portable_actor_looks_test.cpp
    tests/portable_flora_test.cpp
    tests/portable_fx_test.cpp
    tests/portable_horizon_test.cpp
    tests/portable_objects_test.cpp
    tests/portable_particles_test.cpp
    tests/portable_sky_test.cpp
    tests/portable_weather_test.cpp
    tests/vulkan_render_test.cpp
    tests/stream_readback_test.cpp
    tests/stream_session_test.cpp
    tests/stream_window_test.cpp
    tests/stream_options_test.cpp
    tests/far_depth_test.cpp
    tests/vulkan_swapchain_test.cpp
    tests/vulkan_failure_test.cpp
    tests/renderer_lifecycle_test.cpp
    tests/world_geometry_queries_test.cpp
    tests/visual_surface_patch_test.cpp
    tests/bag_move_test.cpp
    tests/bard_song_animation_test.cpp
    tests/build_settings_test.cpp
    tests/byte_io_test.cpp
    tests/env_test.cpp
    tests/sdk_old_names_test.cpp
    tests/private_file_test.cpp
    tests/durable_file_test.cpp
    tests/server_script_test.cpp
    tests/server_tools_test.cpp
    tests/float_chars_test.cpp
    tests/file_time_test.cpp
    tests/screen_pictures_test.cpp
    tests/window_icon_test.cpp
    tests/window_mode_test.cpp
    tests/pumped_work_test.cpp
    tests/jpeg_write_test.cpp
    tests/vp8_encode_test.cpp
    tests/webm_write_test.cpp
    tests/look_jobs_test.cpp
    tests/model_batch_test.cpp
    tests/sha256_test.cpp
    tests/binary_measurement_test.cpp
    tests/zip_read_test.cpp
    tests/http_get_test.cpp
    tests/updater_test.cpp
    tests/addon_catalog_cache_test.cpp
    tests/addon_dependency_test.cpp
    tests/addon_manifest_test.cpp
    tests/addon_index_test.cpp
    tests/server_index_test.cpp
    tests/changelog_test.cpp
    tests/addon_dependency_gate_test.cpp
    tests/addon_install_test.cpp
    tests/addon_requirements_test.cpp
    tests/connection_frontend_test.cpp
    tests/addon_upscaler_policy_test.cpp
    tests/addon_manager_test.cpp
    tests/bug_report_test.cpp
    tests/bug_report_window_test.cpp
    tests/overlay_warning_test.cpp
    tests/startup_error_test.cpp
    tests/login_launch_test.cpp
    tests/box_app_test.cpp
    tests/login_scene_test.cpp
    tests/login_cover_test.cpp
    tests/input_swallow_test.cpp
    tests/login_scene_reach_test.cpp
    tests/login_token_session_test.cpp
    tests/gpu_fallbacks_test.cpp
    tests/heap_ranges_test.cpp
    tests/overlay_sight_test.cpp
    tests/zone_light_pass_test.cpp
    tests/zone_plain_build_test.cpp
    tests/debug_labels_test.cpp
    tests/gpu_requirements_test.cpp
    tests/graphics_tier_test.cpp
    tests/gpu_ipc_test.cpp
    tests/gpu_cache_protocol_test.cpp
    tests/gpu_shared_texture_owner_test.cpp
    tests/gpu_share_link_test.cpp
    tests/gpu_cache_broker_core_test.cpp
    tests/frame_sync_test.cpp
    tests/look_eviction_test.cpp
    tests/appearance_systems_test.cpp
    tests/plugin_hooks_test.cpp
    tests/plugin_policy_test.cpp
    tests/server_files_test.cpp
    tests/content_feed_test.cpp
    tests/quest_probe_checks_test.cpp
    tests/resume_packets_test.cpp
    tests/select_message_test.cpp
    tests/resync_merge_test.cpp
    tests/resync_ask_test.cpp
    tests/resume_engine_test.cpp
    tests/resume_probe_checks_test.cpp
    tests/market_probe_checks_test.cpp
    tests/mq_tlo_test.cpp
    tests/mq_calc_test.cpp
    tests/mq_combat_test.cpp
    tests/automation_test.cpp
    tests/autoexec_test.cpp
    tests/box_launcher_test.cpp
    tests/box_view_test.cpp
    tests/actor_packs_test.cpp
    tests/hsbox_command_test.cpp
    tests/box_sets_test.cpp
    tests/mq_import_test.cpp
    tests/loop_wake_test.cpp
    tests/forwarding_test.cpp
    tests/box_chat_layout_test.cpp
    tests/box_console_stats_test.cpp
    tests/box_remote_input_test.cpp
    tests/box_ui_call_test.cpp
    tests/box_windows_test.cpp
    tests/box_options_test.cpp
    tests/box_stream_test.cpp
    tests/box_link_test.cpp
    tests/box_catchup_test.cpp
    tests/mq_lua_test.cpp
    tests/actors_test.cpp
    tests/mq_script_path_test.cpp
    tests/mq_event_pattern_test.cpp
    tests/lua_social_test.cpp
    tests/code_syntax_test.cpp
    tests/native_plugins_test.cpp
    tests/plugin_cache_test.cpp
    tests/plugin_consent_test.cpp
    tests/plugin_ui_sandbox_test.cpp
    tests/lighting_test.cpp
    tests/ao_pack_test.cpp
    tests/ao_half_test.cpp
    tests/opengl_shadow_stubs_test.cpp
    tests/ao_share_test.cpp
    tests/ao_kernel_test.cpp
    tests/contact_sun_test.cpp
    tests/shadows_test.cpp
    tests/sun_shadow_need_test.cpp
    tests/actor_animate_test.cpp
    tests/head_look_test.cpp
    tests/camera_obstruction_test.cpp
    tests/actor_parts_test.cpp
    tests/actor_surface_table_test.cpp
    tests/bone_history_test.cpp
    tests/culling_test.cpp
    tests/depth_tiles_test.cpp
    tests/ground_layers_test.cpp
    tests/ground_levels_test.cpp
    tests/depth_snapshot_test.cpp
    tests/ground_shade_test.cpp
    tests/shadow_chunks_test.cpp
    tests/wrap_math_test.cpp
    tests/wipe_test.cpp
    tests/log_escape_test.cpp
    tests/test_shard_test.cpp
    tests/step_clock_test.cpp
    tests/frame_rate_test.cpp
    tests/particle_view_test.cpp
    tests/zone_fires_test.cpp
    tests/texture_frame_test.cpp
    tests/texture_names_test.cpp
    tests/remote_frame_test.cpp
    tests/point_shadows_test.cpp
    tests/caster_bounds_test.cpp
    tests/descriptor_limits_test.cpp
    tests/swapchain_size_test.cpp
    tests/descriptor_pool_book_test.cpp
    tests/input_script_test.cpp
    tests/texture_claims_test.cpp
    tests/zone_settle_test.cpp
    tests/work_budget_test.cpp
    tests/latest_jobs_test.cpp
    tests/worker_pool_test.cpp
    tests/thread_name_test.cpp
    tests/profile_test.cpp
    tests/gpu_memory_test.cpp
    tests/pass_counts_test.cpp
    tests/vulkan_frame_dump_test.cpp
    tests/precise_sleep_test.cpp
    tests/scene_lanes_test.cpp
    tests/animation_track_test.cpp
    tests/character_memory_test.cpp
    tests/character_share_test.cpp
    tests/models_ahead_test.cpp
    tests/light_grid_test.cpp
    tests/actor_lamps_test.cpp
    tests/retire_queue_test.cpp
    tests/weather_test.cpp
    tests/texture_overrides_test.cpp
    tests/layout_test.cpp
    tests/layout_extras_test.cpp
    tests/settings_files_test.cpp
    tests/character_files_test.cpp
    tests/character_copy_test.cpp
    tests/character_import_source_test.cpp
    tests/character_import_transaction_test.cpp
    tests/character_import_test.cpp
    tests/character_import_ui_test.cpp
    tests/settings_profile_fields_test.cpp
    tests/settings_profile_session_test.cpp
    tests/settings_profile_store_test.cpp
    tests/settings_profiles_ui_test.cpp
    tests/character_look_test.cpp
    tests/clipped_rows_test.cpp
    tests/actions_ui_import_test.cpp
    tests/client_options_test.cpp
    tests/buff_overlays_test.cpp
    tests/target_indicator_test.cpp
    tests/item_options_test.cpp
    tests/option_commands_test.cpp
    tests/file_writer_test.cpp
    tests/client_flags_test.cpp
    tests/close_camp_test.cpp
    tests/camp_warning_test.cpp
    tests/camp_prompt_test.cpp
    tests/font_faces_test.cpp
    tests/imgui_ini_test.cpp
    tests/process_test.cpp
    tests/flora_test.cpp
    tests/flora_growth_test.cpp
    tests/ground_refine_test.cpp
    tests/mesh_tangents_test.cpp
    tests/zone_flora_test.cpp
    tests/night_life_test.cpp
    tests/lawn_tile_test.cpp
    tests/zone_ahead_test.cpp
    tests/zone_prepare_test.cpp
    tests/client_info_commands_test.cpp
    tests/gameplay_commands_test.cpp
    tests/gameplay_candidates_test.cpp
    tests/mouse_look_test.cpp
    tests/mouse_capture_test.cpp
    tests/asset_picker_test.cpp
    ${HAILSTONE_NMS_TESTS}
    ${HAILSTONE_NMS_LOGIC}
    ${HAILSTONE_TRIUNE_TESTS}
    ${HAILSTONE_TRIUNE_LOGIC}
    tests/tcp_socket_test.cpp
    tests/plugin_tcp_test.cpp
    tests/websocket_test.cpp
    tests/action_confirmation_test.cpp
    tests/merchant_buy_test.cpp
    tests/npc_interaction_distance_test.cpp
    tests/player_trade_distance_test.cpp
    tests/world_container_distance_test.cpp
    tests/merchant_usable_test.cpp
    tests/ascii_case_test.cpp
    tests/ui_pack_windows_test.cpp
    tests/ui_pack_windows2_test.cpp
    tests/ui_pack_windows3_test.cpp
    tests/ui_pack_windows4_test.cpp
    tests/gamepad_buffs_test.cpp
    tests/gamepad_books_test.cpp
    tests/gamepad_quests_test.cpp
    tests/gamepad_xt_hotbar_test.cpp
    tests/gamepad_guild_misc_test.cpp
    tests/gamepad_boxset_atlas_test.cpp
    tests/gamepad_markets_test.cpp
    tests/aa_columns_ui_test.cpp
    tests/ui_pack_stale_state_test.cpp
    tests/net_session_test.cpp
    tests/ucs_session_test.cpp
    tests/reliable_channel_vectors_test.cpp
    tests/vehicle_ladder_vectors_test.cpp
    tests/boats_test.cpp
    tests/npc_collision_test.cpp
    tests/mounts_test.cpp
    tests/spawn_is_named_test.cpp
    tests/world_state_smooth_test.cpp
    tests/floor_grounding_test.cpp
    tests/attack_check_test.cpp
    tests/attack_rules_vectors_test.cpp
    tests/ui_rules_vectors_test.cpp
    tests/net_login_test.cpp
    tests/net_packets_test.cpp
    tests/server_management_packets_test.cpp
    tests/session_packets_test.cpp
    tests/shroud_packets_test.cpp
    tests/pfs_test.cpp
    tests/pfs_mapped_test.cpp
    tests/wld_deferred_test.cpp
    tests/wld_test.cpp
    tests/wld_shared_frames_test.cpp
    tests/wld_storage_test.cpp
    tests/animation_frames_test.cpp
    tests/eqg_test.cpp
    tests/regions_test.cpp
    tests/view_distance_test.cpp
    tests/fog_vectors_test.cpp
    tests/weather_vectors_test.cpp
    tests/precipitation_test.cpp
    tests/sky_colours_test.cpp
    tests/scene_light_test.cpp
    tests/horizon_test.cpp
    tests/zone_fog_test.cpp
    tests/horizon_terrain_test.cpp
    tests/tree_impostor_test.cpp
    tests/collision_test.cpp
    tests/nav_test.cpp
    tests/map_data_test.cpp
    tests/chat_text_filter_test.cpp
    tests/map_filter_test.cpp
    tests/map_files_test.cpp
    tests/player_path_test.cpp
    tests/atlas_test.cpp
    tests/zone_routes_test.cpp
    tests/zone_atlas_api_test.cpp
    tests/zone_exits_test.cpp
    tests/map_windows_test.cpp
    tests/map_spawns_test.cpp
    tests/map_policy_ui_test.cpp
    tests/map_extensions_ui_test.cpp
    tests/lua_find_identity_test.cpp
    tests/server_path_requests_test.cpp
    tests/tracking_admission_test.cpp
    tests/ui_windows_test.cpp
    tests/ui_labels_test.cpp
    tests/ui_more_windows_test.cpp
    tests/conversation_journal_test.cpp
    tests/mail_windows_test.cpp
    tests/marketplace_test.cpp
    tests/chat_windows_test.cpp
    tests/child_processes_test.cpp
    tests/chat_filter_routes_test.cpp
    tests/chat_filter_menu_test.cpp
    tests/chat_stock_colors_test.cpp
    tests/chat_bubble_feed_test.cpp
    tests/chat_bubble_manager_test.cpp
    tests/chat_bubble_renderer_test.cpp
    tests/chat_bubbles_settings_test.cpp
    tests/group_indicators_test.cpp
    tests/hot_button_drag_test.cpp
    tests/ui_keyboard_capture_test.cpp
    tests/hotbutton_diagnostics_test.cpp
    tests/key_diagnostics_test.cpp
    tests/inventory_hot_button_test.cpp
    tests/item_inspect_click_test.cpp
    tests/bag_windows_test.cpp
    tests/pet_hot_buttons_test.cpp
    tests/lua_slot_info_test.cpp
    tests/social_editor_test.cpp
    tests/pings_test.cpp
    tests/ping_control_test.cpp
    tests/app_frame_work_test.cpp
    tests/frame_bench_test.cpp
    tests/perf_gather_test.cpp
    tests/viewer_crowd_test.cpp
    tests/view_tour_test.cpp
    tests/frame_pace_test.cpp
    tests/config_save_debounce_test.cpp
    tests/device_loss_test.cpp
    tests/zone_entry_test.cpp
    tests/alt_currency_reclaim_test.cpp
    tests/alt_currency_ui_test.cpp
    tests/useful_npcs_test.cpp
    tests/guide_path_test.cpp
    tests/guild_tribute_page_test.cpp
    tests/guild_window_test.cpp
    tests/auto_inventory_ui_test.cpp
    tests/cursor_origin_test.cpp
    tests/inventory_bags_key_test.cpp
    tests/parcel_money_ui_test.cpp
    tests/parcel_retrieve_ui_test.cpp
    tests/point_merchant_inspect_ui_test.cpp
    tests/trader_shop_test.cpp
    tests/blocked_buffs_ui_test.cpp
    tests/own_hp_test.cpp
    tests/stats_ui_test.cpp
    tests/spell_sets_test.cpp
    tests/hot_button_sets_test.cpp
    tests/group_commands_test.cpp
    tests/shroud_flow_test.cpp
    tests/leadership_bonuses_test.cpp
    tests/leadership_spell_awareness_test.cpp
    tests/raid_invites_test.cpp
    tests/group_search_test.cpp
    tests/chat_ui_test.cpp
    tests/chat_tabs_command_test.cpp
    tests/inventory_bandolier_ui_test.cpp
    tests/inventory_doll_art_test.cpp
    tests/inventory_server_labels_ui_test.cpp
    tests/trade_ui_test.cpp
    tests/lua_scripts_test.cpp
    tests/adventure_packets_test.cpp
    tests/adventure_request_test.cpp
    tests/adventure_windows_test.cpp
    tests/dz_packets_test.cpp
    tests/guild_bank_packets_test.cpp
    tests/notice_packets_test.cpp
    tests/web_url_test.cpp
    tests/browser_host_test.cpp
    tests/server_links_test.cpp
    tests/swept_sphere_test.cpp
    tests/eq_strings_test.cpp
    tests/distance_test.cpp
    tests/texture_test.cpp
    tests/dev_ui_test.cpp
    tests/character_test.cpp
    tests/rider_seat_test.cpp
    tests/appearance_test.cpp
    tests/equipment_illusions_test.cpp
    tests/appearance_vectors_test.cpp
    tests/combat_test.cpp
    tests/pet_combat_chat_test.cpp
    tests/plate_test_test.cpp
    tests/nameplate_overlap_test.cpp
    tests/nameplate_style_test.cpp
    tests/nameplate_manager_render_test.cpp
    tests/nameplate_manager_settings_test.cpp
    tests/nameplate_manager_ui_test.cpp
    tests/qol_options_test.cpp
    tests/qol_policy_test.cpp
    tests/map_pick_test.cpp
    tests/accessibility_test.cpp
    tests/chat_speech_test.cpp
    tests/chat_speech_platform_test.cpp
    tests/chat_speech_routing_test.cpp
    tests/nameplate_canvas_api_test.cpp
    tests/lua_nameplate_lifetime_test.cpp
    tests/nameplate_canvas_painter_test.cpp
    tests/nameplate_canvas_context_test.cpp
    tests/nameplate_input_test.cpp
    tests/spawn_pick_test.cpp
    tests/spells_test.cpp
    tests/spell_effect_text_test.cpp
    tests/spell_hit_modes_test.cpp
    tests/proc_cast_stage_test.cpp
    tests/passage_of_time_test.cpp
    tests/eye_control_test.cpp
    tests/item_packets_test.cpp
    tests/commerce_compat_test.cpp
    tests/inventory_reconcile_test.cpp
    tests/item_transaction_test.cpp
    tests/mercenary_trophy_test.cpp
    tests/augments_test.cpp
    tests/evolving_transfer_test.cpp
    tests/item_preview_test.cpp
    tests/debug_hide_test.cpp
    tests/debug_m2_creature_test.cpp
    tests/debug_m2_item_test.cpp
    tests/debug_m2_spell_test.cpp
    tests/doors_test.cpp
    tests/touching_switch_test.cpp
    tests/position_tracker_test.cpp
    tests/perf_ui_test.cpp
    tests/spell_ui_test.cpp
    tests/lua_gc_test.cpp
    tests/lua_ui_api_test.cpp
    tests/lua_color_widgets_test.cpp
    tests/lua_ui_contract_test.cpp
    tests/lua_ui_hooks_test.cpp
    tests/lua_ui_extension_drawing_test.cpp
    tests/lua_ui_extensions_test.cpp
    tests/lua_ui_map_overlay_test.cpp
    tests/lua_ui_inheritance_test.cpp
    tests/ui_api_starter_test.cpp
    tests/lua_ui_modern_windows_test.cpp
    tests/tradeskill_batch_test.cpp
    tests/tradeskill_combine_test.cpp
    tests/missiles_test.cpp
    tests/combat_particles_test.cpp
    tests/model_viewer_test.cpp
    tests/class_names_test.cpp
    tests/multiclass_test.cpp
    tests/server_ext_chain_test.cpp
    tests/native_extension_test.cpp
    tests/lua_folders_test.cpp
    tests/lua_keep_test.cpp
    tests/lua_character_settings_test.cpp
    tests/layout_profile_test.cpp
    tests/lua_plugin_test.cpp
    tests/spell_projectiles_test.cpp
    tests/commerce_test.cpp
    tests/bandolier_swap_test.cpp
    tests/exchange_test.cpp
    tests/player_commands_test.cpp
    tests/item_notify_test.cpp
    tests/remove_buff_test.cpp
    tests/use_item_test.cpp
    tests/cast_line_test.cpp
    tests/window_notify_test.cpp
    tests/window_child_test.cpp
    tests/imgui_frame_test.cpp
    tests/hud_refresh_test.cpp
    tests/hud_window_replay_test.cpp
    tests/hud_game_updates_test.cpp
    tests/popup_test.cpp
    tests/typed_escapes_test.cpp
    tests/notify_state_test.cpp
    tests/notify_quantity_test.cpp
    tests/notify_confirm_guard_test.cpp
    tests/bank_test.cpp
    tests/bank_snapshot_test.cpp
    tests/real_estate_test.cpp
    tests/login_scene_ui_test.cpp
    tests/lua_ui_pregame_test.cpp
    tests/lua_ui_realestate_test.cpp
    tests/mock_real_estate_test.cpp
    tests/placement_test.cpp
    tests/mock_placement_test.cpp
    tests/sky_test.cpp
    tests/clouds_test.cpp
    tests/sky_lut_test.cpp
    tests/breath_test.cpp
    tests/particles_test.cpp
    tests/spell_effect_timers_test.cpp
    tests/wld_particles_test.cpp
    tests/legacy_particles_test.cpp
    tests/switch_particles_test.cpp
    tests/wld_detail_test.cpp
    tests/movement_test.cpp
    tests/movement_vectors_test.cpp
    tests/mechanics_test.cpp
    tests/mechanics_vectors_test.cpp
    tests/abilities_test.cpp
    tests/ability_book_test.cpp
    tests/combat_ability_test.cpp
    tests/ability_commands_test.cpp
    tests/hot_button_state_test.cpp
    tests/group_packets_test.cpp
    tests/fellowship_packets_test.cpp
    tests/guild_banner_packets_test.cpp
    tests/fellowship_connection_test.cpp
    tests/fellowship_ui_test.cpp
    tests/fellowship_categories_test.cpp
    tests/fellowship_vitality_test.cpp
    tests/progress_test.cpp
    tests/task_window_test.cpp
    tests/reward_packets_test.cpp
    tests/reward_selection_test.cpp
    tests/reward_connection_test.cpp
    tests/lua_ui_rewards_test.cpp
    tests/lua_ui_evolving_test.cpp
    tests/reward_selection_ui_test.cpp
    tests/achievement_packets_test.cpp
    tests/achievements_test.cpp
    tests/achievement_connection_test.cpp
    tests/achievement_chat_test.cpp
    tests/mq_colors_test.cpp
    tests/stml_link_injection_test.cpp
    tests/achievement_chat_input_test.cpp
    tests/lua_ui_achievements_test.cpp
    tests/achievements_ui_test.cpp
    tests/addons_screen_test.cpp
    tests/social_test.cpp
    tests/friends_who_test.cpp
    tests/recent_teammates_test.cpp
    tests/recent_teammates_ui_test.cpp
    tests/modern_recent_teammates_test.cpp
    tests/gamepad_recent_teammates_test.cpp
    tests/options_social_test.cpp
    tests/player_market_test.cpp
    tests/spawn_rename_test.cpp
    tests/barter_test.cpp
    tests/xtarget_test.cpp
    tests/player_customization_test.cpp
    tests/char_select_scene_test.cpp
    tests/lua_ui_args_test.cpp
    tests/lua_ui_bindings_test.cpp
    tests/lua_ui_tasks_test.cpp
    tests/lua_task_journal_test.cpp
    tests/quest_journal_ui_test.cpp
    tests/ui_ini_test.cpp
    tests/ui_packs_test.cpp
    tests/item_compare_test.cpp
    tests/item_display_test.cpp
    tests/evolving_item_test.cpp
    tests/game_vectors_test.cpp
    tests/key_commands_test.cpp
    tests/mouse_buttons_test.cpp
    tests/cameras_test.cpp
    tests/camera_shake_test.cpp
    tests/iso_camera_test.cpp
    tests/temporal_test.cpp
    tests/smaa_test.cpp
    tests/far_steady_test.cpp
    tests/far_skip_test.cpp
    tests/anti_aliasing_option_test.cpp
    tests/graphics_apply_test.cpp
    tests/upscaler_provider_test.cpp
    tests/frame_gen_test.cpp
    tests/click_intent_test.cpp
    tests/iso_occlusion_test.cpp
    tests/gamepad_advinv_test.cpp
    tests/gamepad_bindings_test.cpp
    tests/gamepad_chat_test.cpp
    tests/gamepad_options_test.cpp
    tests/gamepad_alpha_test.cpp
    tests/anim_vectors_test.cpp
    tests/anim_layers_test.cpp
    tests/hit_by_spell_vectors_test.cpp
    tests/cure_counters_test.cpp
    tests/spell_gems_vectors_test.cpp
    tests/usable_gems_test.cpp
    tests/zone_change_request_test.cpp
    tests/spawn_hook_events_test.cpp
    tests/cast_spell_vectors_test.cpp
    tests/sound_files_test.cpp
    tests/spirv_file_test.cpp
    tests/environment_presets_test.cpp
    tests/particle_build_test.cpp
    tests/spell_fill_test.cpp
    tests/particle_textures_test.cpp
    tests/xmi_test.cpp
    tests/zone_emitters_test.cpp
    tests/sound_rules_test.cpp
    tests/rof2_sound_gaps_test.cpp
    tests/mixer_test.cpp
    tests/rows2_vectors_test.cpp
    tests/rows3_vectors_test.cpp
    tests/item_moves_vectors_test.cpp
    tests/item_sort_test.cpp
    tests/kept_items_test.cpp
    tests/sell_items_test.cpp
    tests/inventory_manager_ui_test.cpp
    tests/commerce_edges_test.cpp
    tests/tribute_donation_test.cpp
    tests/tribute_bonus_test.cpp
    tests/audio_vectors_test.cpp
    tests/melee_vectors_test.cpp
    tests/spawn_heights_vectors_test.cpp
    tests/use_skill_vectors_test.cpp
    tests/picking_vectors_test.cpp
    tests/zoning_vectors_test.cpp
    tests/client_restart_test.cpp
    tests/object_plan_test.cpp
    tests/zone_draw_plan_test.cpp
    tests/tile_memory_test.cpp
    tests/zone_liquid_test.cpp
    tests/depth_prepass_test.cpp
    tests/far_reach_test.cpp
    tests/scene_clip_test.cpp
    tests/detail_reach_test.cpp
    tests/cull_choice_test.cpp
    tests/actor_constants_test.cpp
    tests/armor_light_test.cpp
    tests/gpu_limits_test.cpp
    tests/player_placement_test.cpp
    tests/step_landing_test.cpp
    tests/jump_hang_test.cpp
    tests/stop_moving_test.cpp
    tests/fly_mode_test.cpp
    tests/zone_ladders_test.cpp
    tests/object_animation_test.cpp
    tests/chat_trade_vectors_test.cpp
    tests/hotbutton_tracking_vectors_test.cpp
    tests/compass_test.cpp
    tests/context_tip_events_test.cpp
    tests/merc_vectors_test.cpp
    tests/fuzz_alloc_guard.cpp
    tests/fuzz_net_test.cpp
    tests/fuzz_assets_test.cpp
    tests/fuzz_server_cfg_test.cpp
    tests/movement_inputs_test.cpp
    tests/mock_server/profile_builder.cpp
    tests/mock_server/soe_endpoint.cpp
    tests/mock_server/mock_eqemu.cpp
    tests/mock_session_test.cpp
    tests/mock_login_test.cpp
    tests/mock_game_test.cpp
    tests/soulmark_test.cpp
    tests/staff_action_test.cpp
    tests/staff_lookup_test.cpp
    tests/staff_petition_test.cpp
    tests/hover_respawn_test.cpp
    tests/tracking_death_test.cpp
    tests/mock_eqemu_compat_test.cpp
    tests/server_keyed_caps_test.cpp
    tests/item_use_test.cpp
    tests/game_connection_cast_test.cpp
    tests/game_connection_buff_test.cpp
    tests/spell_book_swap_test.cpp
    tests/feign_death_spell_test.cpp
    tests/loot_test.cpp
    tests/player_menu_test.cpp
    tests/connection_state_test.cpp
    tests/zone_compatibility_test.cpp
    tests/neighborhood_polls_test.cpp
    tests/texpack_test.cpp
    tests/texpack_materials_test.cpp
    tests/gltf_character_test.cpp
    tests/animation_packs_test.cpp
    tests/pack_seal_test.cpp
    tests/animation_pack_install_test.cpp
    tests/gltf_mesh_test.cpp
    tests/native_zone_test.cpp
    tests/native_character_test.cpp
    tests/client_scene_test.cpp
    tests/actor_glows_test.cpp
    tests/drawn_actors_test.cpp
    tests/extension_hooks_test.cpp
    tests/texpack_trees_test.cpp
    tests/lod_bands_test.cpp
    tests/zone_models_test.cpp
    tests/leaf_sheets_test.cpp
    tests/addon_tool_test.cpp
    tests/addon_upscaler_test.cpp
    tests/addon_cfg_test.cpp
    tests/addon_hosted_test.cpp
    tests/addon_switch_test.cpp
    tests/addon_manual_remove_test.cpp
  )
  target_include_directories(hailstone_tests PRIVATE tests sdk)
  add_library(hailstone_fixture SHARED tests/renderer_module_fixture.cpp)
  target_include_directories(hailstone_fixture PRIVATE src)
  set_target_properties(hailstone_fixture PROPERTIES PREFIX "")
  add_dependencies(hailstone_tests hailstone_fixture)
  add_dependencies(hailstone_tests hailstone_vulkan)
  if(TARGET hailstone_opengl)
    set_property(SOURCE tests/renderer_module_test.cpp APPEND PROPERTY COMPILE_DEFINITIONS HAILSTONE_OPENGL_MODULE)
  endif()
  if(TARGET hailstone_metal)
    target_sources(hailstone_tests PRIVATE tests/metal_shaders_test.cpp)
    target_include_directories(hailstone_tests PRIVATE "${PROJECT_BINARY_DIR}/generated/metal")
    add_dependencies(hailstone_tests hailstone_metal_shaders)
    set_property(SOURCE tests/renderer_module_test.cpp APPEND PROPERTY COMPILE_DEFINITIONS HAILSTONE_METAL_MODULE)
  endif()
  foreach(renderer hailstone_dx12 hailstone_opengl hailstone_metal)
    if(TARGET ${renderer})
      add_dependencies(hailstone_tests ${renderer})
    endif()
  endforeach()
  set_property(SOURCE tests/renderer_module_test.cpp tests/renderer_gpu_test.cpp APPEND PROPERTY COMPILE_DEFINITIONS HAILSTONE_RENDERER_TREE="${HAILSTONE_TREE_DIR}")
  set_property(SOURCE tests/profile_test.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    HAILSTONE_RUNTIME_FILE="$<TARGET_FILE:hailstone_runtime>" HAILSTONE_VULKAN_FILE="$<TARGET_FILE:hailstone_vulkan>")
  target_compile_definitions(hailstone_tests PRIVATE HAILSTONE_RENDERER_FIXTURE="$<TARGET_FILE:hailstone_fixture>")
  if(WIN32)
    # Run the real install and rollback from a disposable copy with its own loaded runtime libraries.
    add_executable(hailstone_update_probe tests/update_probe.cpp ${HAILSTONE_WIN_MANIFEST})
    target_compile_options(hailstone_update_probe PRIVATE ${HAILSTONE_WARNINGS})
    target_link_libraries(hailstone_update_probe PRIVATE hailstone_engine)
    add_dependencies(hailstone_tests hailstone_update_probe)
  endif()
  add_dependencies(hailstone_tests hailstone_shared_cache_probe)
  target_compile_definitions(hailstone_tests PRIVATE HAILSTONE_SHARED_CACHE_PROBE="$<TARGET_FILE:hailstone_shared_cache_probe>")
  target_compile_options(hailstone_tests PRIVATE ${HAILSTONE_WARNINGS})
  add_dependencies(hailstone_tests hailstone_probe_shaders)
  target_link_libraries(hailstone_tests PRIVATE hailstone_engine hailstone_gpu_lab hailstone_vulkan
    hailstone_texpack doctest::doctest)
  # Full and short tables, ABI 1, and a library with only retired entry points.
  add_library(ExtendRetired MODULE tests/plugins/ExtendTest.c)
  target_compile_definitions(ExtendRetired PRIVATE HAILSTONE_TEST_RETIRED)
  set_property(SOURCE tests/native_extension_test.cpp APPEND PROPERTY COMPILE_DEFINITIONS
               HAILSTONE_RETIRED_PLUGIN="$<TARGET_FILE:ExtendRetired>")
  add_library(ExtendTest MODULE tests/plugins/ExtendTest.c)
  add_library(ExtendTestV1 MODULE tests/plugins/ExtendTest.c)
  target_compile_definitions(ExtendTestV1 PRIVATE HAILSTONE_TEST_ABI1)
  add_library(ExtendTestNew MODULE tests/plugins/ExtendTest.c)
  target_compile_definitions(ExtendTestNew PRIVATE HAILSTONE_TEST_NEW_HOOKS)
  # A C++ test plugin calling the host table from where it should not (tests/plugins/HostProbe.cpp).
  add_library(HostProbe MODULE tests/plugins/HostProbe.cpp)
  add_library(HostProbeThrow MODULE tests/plugins/HostProbe.cpp)
  target_compile_definitions(HostProbeThrow PRIVATE HAILSTONE_PROBE_THROW_INIT)
  add_library(HostProbeChat MODULE tests/plugins/HostProbe.cpp)
  target_compile_definitions(HostProbeChat PRIVATE HAILSTONE_PROBE_CHAT)
  # A C++ test plugin built with the SDK's C++ wrapper (tests/plugins/CppWrapper.cpp, sdk/hailstone_plugin.hpp), with
  # the client's warnings: the header must compile cleanly in a plugin.
  add_library(CppWrapper MODULE tests/plugins/CppWrapper.cpp)
  target_compile_options(CppWrapper PRIVATE ${HAILSTONE_WARNINGS})
  # A plugin built against the 0.7.1-beta SDK header (a frozen copy): released plugins must keep loading.
  add_library(Sdk071Plugin MODULE tests/plugins/Sdk071Plugin.c)
  target_include_directories(Sdk071Plugin PRIVATE tests/plugins/sdk071)
  target_compile_options(Sdk071Plugin PRIVATE ${HAILSTONE_WARNINGS})
  set_target_properties(Sdk071Plugin PROPERTIES PREFIX "")
  add_dependencies(hailstone_tests Sdk071Plugin)
  # Freeze the first ABI 4 host table independently of later append-only additions.
  add_library(Sdk4Plugin MODULE tests/plugins/Sdk4Plugin.c)
  target_include_directories(Sdk4Plugin PRIVATE tests/plugins/sdk4)
  target_compile_features(Sdk4Plugin PRIVATE c_std_11)
  target_compile_options(Sdk4Plugin PRIVATE ${HAILSTONE_WARNINGS})
  set_target_properties(Sdk4Plugin PROPERTIES PREFIX "")
  add_dependencies(hailstone_tests Sdk4Plugin)
  foreach(p ExtendTest ExtendTestV1 ExtendTestNew ExtendRetired HostProbe HostProbeThrow HostProbeChat CppWrapper)
    target_include_directories(${p} PRIVATE sdk)
    set_target_properties(${p} PROPERTIES PREFIX "")
  endforeach()
  # The stand-in browser helper (tests/browser_host_test.cpp), beside hailstone_tests (and its SDL3.dll on Windows).
  add_executable(hailstone_mock_web_helper tests/mock_web_helper.cpp)
  target_include_directories(hailstone_mock_web_helper PRIVATE src sdk)
  target_compile_options(hailstone_mock_web_helper PRIVATE ${HAILSTONE_WARNINGS})
  target_link_libraries(hailstone_mock_web_helper PRIVATE hailstone_web_protocol)
  set_target_properties(hailstone_mock_web_helper PROPERTIES RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:hailstone_tests>)
  # The tests' mock EQEmu as a program of its own (tests/mock_server/README.md, "The program"): a box set and the
  # display checked by hand without a real server. Beside hailstone_tests (and its SDL3.dll on Windows); never released.
  add_executable(hailstone_mock_server ${HAILSTONE_WIN_MANIFEST}
    tests/mock_server/mock_server_main.cpp
    tests/mock_server/mock_eqemu.cpp
    tests/mock_server/soe_endpoint.cpp
    tests/mock_server/profile_builder.cpp)
  target_include_directories(hailstone_mock_server PRIVATE tests)
  target_compile_options(hailstone_mock_server PRIVATE ${HAILSTONE_WARNINGS})
  target_link_libraries(hailstone_mock_server PRIVATE hailstone_engine)
  set_target_properties(hailstone_mock_server PROPERTIES RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:hailstone_tests>)
  add_dependencies(hailstone_tests hailstone_mock_server)
  # The example upscaler provider built as the tests' fixtures (tests/upscaler_provider_test.cpp), each in a folder of
  # its name under test_upscalers/ beside the tests: as it is, one that says no, one for a newer ABI, one that refuses
  # every GPU, one that fails a frame for the renderer fallback test.
  set(HAILSTONE_TEST_UPSCALERS_DIR $<TARGET_FILE_DIR:hailstone_tests>/test_upscalers)
  foreach(u example refuse newer nodevice failing)
    add_library(TestUpscaler_${u} MODULE plugins/example/upscaler/example.c)
    target_include_directories(TestUpscaler_${u} PRIVATE sdk)
    target_link_libraries(TestUpscaler_${u} PRIVATE Vulkan::Headers)
    set_target_properties(TestUpscaler_${u} PROPERTIES PREFIX "" OUTPUT_NAME ${u}
                          LIBRARY_OUTPUT_DIRECTORY ${HAILSTONE_TEST_UPSCALERS_DIR}/${u}
                          RUNTIME_OUTPUT_DIRECTORY ${HAILSTONE_TEST_UPSCALERS_DIR}/${u}
                          ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/upscaler-libs/TestUpscaler_${u})
    add_dependencies(hailstone_tests TestUpscaler_${u})
  endforeach()
  target_compile_definitions(TestUpscaler_refuse PRIVATE EXAMPLE_REFUSE)
  target_compile_definitions(TestUpscaler_newer PRIVATE EXAMPLE_ABI=99)
  target_compile_definitions(TestUpscaler_nodevice PRIVATE EXAMPLE_REFUSE_DEVICE)
  target_compile_definitions(TestUpscaler_failing PRIVATE EXAMPLE_FAIL_EVALUATE)
  add_dependencies(hailstone_tests MQ2Example ExtendTest ExtendTestV1 ExtendTestNew ExtendRetired HostProbe HostProbeThrow HostProbeChat CppWrapper
                   hailstone_mock_web_helper)

  target_compile_definitions(hailstone_tests PRIVATE
    HAILSTONE_EXAMPLE_PLUGIN="$<TARGET_FILE:MQ2Example>"
    HAILSTONE_PROBE_PLUGIN="$<TARGET_FILE:HostProbe>"
    HAILSTONE_PROBE_THROW_PLUGIN="$<TARGET_FILE:HostProbeThrow>"
    HAILSTONE_PROBE_CHAT_PLUGIN="$<TARGET_FILE:HostProbeChat>"
    HAILSTONE_CPP_PLUGIN="$<TARGET_FILE:CppWrapper>"
    HAILSTONE_SDK071_PLUGIN="$<TARGET_FILE:Sdk071Plugin>"
    HAILSTONE_SDK4_PLUGIN="$<TARGET_FILE:Sdk4Plugin>"
    HAILSTONE_EXTEND_PLUGIN="$<TARGET_FILE:ExtendTest>" HAILSTONE_EXTEND_PLUGIN_V1="$<TARGET_FILE:ExtendTestV1>"
    HAILSTONE_EXTEND_PLUGIN_NEW="$<TARGET_FILE:ExtendTestNew>"
    HAILSTONE_TEST_UPSCALERS_DIR="${HAILSTONE_TEST_UPSCALERS_DIR}"
    HAILSTONE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data" HAILSTONE_CLIENT_UI_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ui"
    HAILSTONE_CLIENT_FONTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fonts"
    # The recorded vectors are looked for beside the source tree (tests/vector_files.h), whatever the run's directory.
    HAILSTONE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    HAILSTONE_MOCK_WEB_HELPER="$<TARGET_FILE:hailstone_mock_web_helper>"
    # doctest otherwise forward-declares std::ostream, which MSVC's STL rejects when a CHECK prints a string.
    DOCTEST_CONFIG_USE_STD_HEADERS)
  if(HAILSTONE_HAS_NMS)
    target_include_directories(hailstone_tests PRIVATE ${HAILSTONE_NMS_DIR} ${HAILSTONE_NMS_DIR}/tests)
    add_dependencies(hailstone_tests nms)
    target_compile_definitions(hailstone_tests PRIVATE HAILSTONE_HAS_NMS=1 HAILSTONE_NMS_PLUGIN="$<TARGET_FILE:nms>"
      HAILSTONE_NMS_UI_DIR="${HAILSTONE_NMS_DIR}/ui")
  endif()
  if(HAILSTONE_HAS_TRIUNE)
    target_include_directories(hailstone_tests PRIVATE ${HAILSTONE_TRIUNE_DIR} ${HAILSTONE_TRIUNE_DIR}/tests)
    add_dependencies(hailstone_tests projecttriune)
    target_compile_definitions(hailstone_tests PRIVATE HAILSTONE_HAS_TRIUNE=1 HAILSTONE_TRIUNE_PLUGIN="$<TARGET_FILE:projecttriune>"
      HAILSTONE_TRIUNE_UI_DIR="${HAILSTONE_TRIUNE_DIR}/ui")
  endif()
  if(HAILSTONE_BROWSER)
    add_dependencies(hailstone_tests hailstone-web)
    target_compile_definitions(hailstone_tests PRIVATE HAILSTONE_WEB_HELPER="$<TARGET_FILE:hailstone-web>")
  endif()
  # One ctest entry per part (tests/test_shard.h), so `ctest -j` runs them at once; build/hailstone_tests alone still
  # runs everything in one process. 1 registers the single entry it was before.
  set(HAILSTONE_TEST_SHARDS 8 CACHE STRING "Parts ctest splits hailstone_tests into")
  if(HAILSTONE_TEST_SHARDS GREATER 1)
    foreach(shard RANGE 1 ${HAILSTONE_TEST_SHARDS})
      add_test(NAME hailstone_tests_${shard} COMMAND hailstone_tests)
      set_tests_properties(hailstone_tests_${shard} PROPERTIES
        ENVIRONMENT "HAILSTONE_TEST_SHARD=${shard}/${HAILSTONE_TEST_SHARDS}")
    endforeach()
  else()
    add_test(NAME hailstone_tests COMMAND hailstone_tests)
  endif()
  # Windows has no rpath: SDL3.dll has to sit next to the executable.
  if(WIN32)
    add_custom_command(TARGET hailstone_tests POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:hailstone_tests> $<TARGET_FILE_DIR:hailstone_tests>
      COMMAND_EXPAND_LISTS)
  endif()
endif()

# Extensions (docs/extensions.md): each cmake/extensions/<name>.cmake adds its sources to the engine and its tests to
# hailstone_tests; generated/extensions.cpp lists them for core/extensions.h.
include(Extensions)

# libFuzzer targets for the parsers: cmake -DHAILSTONE_LIBFUZZER=ON -DCMAKE_CXX_COMPILER=clang++ (implies HAILSTONE_SANITIZE).
if(HAILSTONE_LIBFUZZER)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "HAILSTONE_LIBFUZZER needs Clang")
  endif()
  set(HAILSTONE_FUZZ_TARGETS pfs wld texture sound soe packets decoders zip gpucache models server_cfg)
  if(HAILSTONE_M2)
    list(APPEND HAILSTONE_FUZZ_TARGETS m2) # the M2 models extension's readers (cmake/extensions/m2.cmake)
  endif()
  foreach(target ${HAILSTONE_FUZZ_TARGETS})
    string(TOUPPER ${target} upper)
    add_executable(fuzz_${target} tests/fuzz_libfuzzer.cpp)
    target_compile_definitions(fuzz_${target} PRIVATE HAILSTONE_FUZZ_${upper})
    target_compile_options(fuzz_${target} PRIVATE ${HAILSTONE_WARNINGS} -fsanitize=fuzzer-no-link)
    target_link_options(fuzz_${target} PRIVATE -fsanitize=fuzzer)
    target_link_libraries(fuzz_${target} PRIVATE hailstone_engine)
  endforeach()
  # The checked-out server plugins' decoders (tests/fuzz_decoders.inc HAILSTONE_FUZZ_PLUGIN_DECODER).
  target_include_directories(fuzz_decoders PRIVATE sdk)
  if(HAILSTONE_HAS_NMS)
    target_sources(fuzz_decoders PRIVATE ${HAILSTONE_NMS_DIR}/nms_packets.cpp ${HAILSTONE_NMS_DIR}/nms_rules.cpp)
    target_include_directories(fuzz_decoders PRIVATE ${HAILSTONE_NMS_DIR} ${HAILSTONE_NMS_DIR}/tests)
    target_compile_definitions(fuzz_decoders PRIVATE HAILSTONE_HAS_NMS=1)
  endif()
  if(HAILSTONE_HAS_TRIUNE)
    target_sources(fuzz_decoders PRIVATE ${HAILSTONE_TRIUNE_DIR}/triune_packets.cpp ${HAILSTONE_TRIUNE_DIR}/triune_rules.cpp
                   ${HAILSTONE_TRIUNE_DIR}/triune_windows.cpp)
    target_include_directories(fuzz_decoders PRIVATE ${HAILSTONE_TRIUNE_DIR} ${HAILSTONE_TRIUNE_DIR}/tests)
    target_compile_definitions(fuzz_decoders PRIVATE HAILSTONE_HAS_TRIUNE=1)
  endif()
endif()

# Windows has no rpath: the shared dependencies' DLLs (SDL3) next to each tool too (hailstone and hailstone_tests have
# their own copy steps above).
if(WIN32)
  foreach(exe ${HAILSTONE_TOOLS})
    add_custom_command(TARGET ${exe} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:${exe}> $<TARGET_FILE_DIR:${exe}>
      COMMAND_EXPAND_LISTS)
  endforeach()
endif()

# MSVC under Wine (docs/ci.md): the engine library's archive command is longer than the 32,767 characters a Windows
# command line holds, and CMake writes response files on its own only when the host is Windows. Set last, so it holds
# for this directory's targets only: the dependencies' subdirectories (SDL's precompiled header) keep plain commands.
if(WIN32 AND NOT CMAKE_HOST_WIN32)
  set(CMAKE_NINJA_FORCE_RESPONSE_FILE ON)
endif()
