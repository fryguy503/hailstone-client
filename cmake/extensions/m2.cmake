# The M2 models extension (docs/m2-models.md, cmake/Extensions.cmake): models in the M2 format, read from a folder of
# MPQ archives the texture pack names (its m2/assets.txt), and from a local CASC install it names. The look only, like the glTF model overrides; no model is
# shipped. WMO models will be an extension of their own. -DHAILSTONE_M2=OFF builds without it.
option(HAILSTONE_M2 "Build the M2 models extension (docs/m2-models.md)" ON)
if(HAILSTONE_M2)
  include(FetchContent)
  # bzip2 (bzip2 licence, BSD-style; THIRD_PARTY.md): MPQ sectors compressed with it (src/assets/mpq/mpq.cpp).
  # Populated only: its library files are built here, with src/assets/mpq/bzip2_glue.c, the only file that includes
  # bzlib.h (which includes <windows.h> on Windows).
  FetchContent_Declare(bzip2
    URL https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
    URL_HASH SHA256=ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269
    SOURCE_SUBDIR hailstone-headers-only
    SYSTEM)
  FetchContent_MakeAvailable(bzip2)
  add_library(hailstone_bzip2 STATIC
    ${bzip2_SOURCE_DIR}/blocksort.c ${bzip2_SOURCE_DIR}/huffman.c ${bzip2_SOURCE_DIR}/crctable.c
    ${bzip2_SOURCE_DIR}/randtable.c ${bzip2_SOURCE_DIR}/compress.c ${bzip2_SOURCE_DIR}/decompress.c
    ${bzip2_SOURCE_DIR}/bzlib.c src/assets/mpq/bzip2_glue.c)
  target_include_directories(hailstone_bzip2 PRIVATE ${bzip2_SOURCE_DIR})
  # Static: without BZ_EXPORT, bzlib.h on Windows declares its functions as pointers for a DLL loaded by hand.
  target_compile_definitions(hailstone_bzip2 PRIVATE BZ_EXPORT WIN32_LEAN_AND_MEAN NOMINMAX)
  # Hidden: hailstone_runtime and the tests each link a copy. Exported from the first, its tables would be one symbol
  # defined twice, which AddressSanitizer stops on (odr-violation).
  set_target_properties(hailstone_bzip2 PROPERTIES LINKER_LANGUAGE C POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden)
  target_compile_options(hailstone_bzip2 PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/w,-w>)

  # CascLib (MIT; THIRD_PARTY.md): a local CASC install, the storage of the newer clients, searched after the archives
  # (src/platform/casc_storage.cpp, the only file that includes CascLib.h, which includes <windows.h> on Windows).
  # Populated only: built here as a static library on the client's zlib (its own build makes a shared library and may
  # bundle a second zlib). Local installs only: Hailstone never opens a storage online.
  FetchContent_Declare(casclib
    GIT_REPOSITORY https://github.com/ladislav-zezula/CascLib.git
    GIT_TAG 6b889ec8f421cbc9baccec296c582362ab917887 # 3.0 and later fixes (master, 2026-10-25)
    SOURCE_SUBDIR hailstone-sources-only
    SYSTEM)
  FetchContent_MakeAvailable(casclib)
  set(hailstone_casclib_sources
    common/Common.cpp common/Directory.cpp common/Csv.cpp common/FileStream.cpp common/FileTree.cpp
    common/ListFile.cpp common/Mime.cpp common/RootHandler.cpp common/Sockets.cpp hashes/md5.cpp hashes/sha1.cpp
    jenkins/lookup3.c overwatch/apm.cpp overwatch/cmf.cpp overwatch/aes.cpp CascDecompress.cpp CascDecrypt.cpp
    CascDumpData.cpp CascFiles.cpp CascFindFile.cpp CascIndexFiles.cpp CascOpenFile.cpp CascOpenStorage.cpp
    CascReadFile.cpp CascRootFile_Diablo3.cpp CascRootFile_Install.cpp CascRootFile_MNDX.cpp CascRootFile_Text.cpp
    CascRootFile_TVFS.cpp CascRootFile_OW.cpp CascRootFile_WoW.cpp)
  list(TRANSFORM hailstone_casclib_sources PREPEND ${casclib_SOURCE_DIR}/src/)
  add_library(hailstone_casclib STATIC ${hailstone_casclib_sources})
  target_include_directories(hailstone_casclib SYSTEM PUBLIC ${casclib_SOURCE_DIR}/src)
  # CASCLIB_NO_AUTO_LINK_LIBRARY: no #pragma comment(lib) naming CascLib's own Visual Studio builds.
  target_compile_definitions(hailstone_casclib PUBLIC CASCLIB_NO_AUTO_LINK_LIBRARY CASCLIB_NODEBUG
                             PRIVATE CASC_USE_SYSTEM_ZLIB)
  set_target_properties(hailstone_casclib PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_compile_options(hailstone_casclib PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>)
  find_package(Threads REQUIRED)
  target_link_libraries(hailstone_casclib PUBLIC ZLIB::ZLIB Threads::Threads
                        $<$<PLATFORM_ID:Windows>:ws2_32> $<$<PLATFORM_ID:Windows>:wininet>)
  install(FILES "${casclib_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME casclib.txt)

  # The CPU skinning and asset readers are used by both the scene module and the client.
  target_sources(hailstone_runtime PRIVATE
      src/assets/mpq/mpq_crypt.cpp
      src/assets/mpq/mpq.cpp
      src/assets/mpq/mpq_archive_set.cpp
      src/platform/casc_storage.cpp
      src/assets/m2/m2.cpp
      src/assets/m2/m2_models.cpp
      src/assets/m2/m2_creatures.cpp
      src/assets/m2/override_text.cpp
      src/assets/dbc/dbc.cpp
      src/assets/dbc/db2.cpp
      src/assets/dbc/db2_defs.cpp
      src/assets/m2/m2_spells.cpp)
  target_link_libraries(hailstone_runtime PRIVATE hailstone_bzip2 hailstone_casclib)

  hailstone_add_extension(m2
    SOURCES
      src/assets/mpq/mpq_writer.cpp
      src/assets/blp/blp.cpp
      src/assets/m2/race_images.cpp
      src/assets/m2/item_images.cpp
      src/assets/m2/images_page.cpp
      src/assets/m2/spell_images.cpp
      src/assets/m2/m2_cache.cpp
      src/assets/m2/m2_particles.cpp
      src/game/m2_effects.cpp
      src/game/m2_extension.cpp
    TESTS
      tests/mpq/mpq_test.cpp
      tests/mpq/mpq_archive_set_test.cpp
      tests/dbc/db2_test.cpp
      tests/dbc/db2_defs_test.cpp
      tests/m2/m2_cache_test.cpp
      tests/blp/blp_test.cpp
      tests/m2/m2_test.cpp
      tests/m2/m2_creatures_test.cpp
      tests/m2/race_images_test.cpp
      tests/m2/item_images_test.cpp
      tests/m2/spell_images_test.cpp
    LIBRARIES hailstone_bzip2 hailstone_casclib)
  # The fuzz tests of its readers (tests/fuzz_assets_test.cpp) and their seeds (tests/m2/m2_test.cpp).
  if(TARGET hailstone_tests)
    target_compile_definitions(hailstone_tests PRIVATE HAILSTONE_HAS_M2=1)
  endif()

  # WoWDBDefs' table definitions (CC BY-SA 4.0; m2/db2/dbdef/, THIRD_PARTY.md): separately licensed data read at run
  # time, shipped unchanged with their licence beside the binary, as fonts/ is.
  add_custom_command(TARGET hailstone POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/m2/db2/dbdef
            $<TARGET_FILE_DIR:hailstone>/m2/db2/dbdef)
  install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/m2/db2/dbdef/ DESTINATION m2/db2/dbdef)

  # mpqdump: lists, finds and extracts the files of an archive folder (docs/m2-models.md "Looking inside").
  add_executable(mpqdump tools/mpqdump.cpp ${HAILSTONE_WIN_MANIFEST})
  target_compile_options(mpqdump PRIVATE ${HAILSTONE_WARNINGS})
  target_link_libraries(mpqdump PRIVATE hailstone_engine)

  # m2items: writes item_visuals.txt from an archive folder's item tables (docs/m2-models.md "Item models").
  add_executable(m2items tools/m2items.cpp ${HAILSTONE_WIN_MANIFEST})
  target_compile_options(m2items PRIVATE ${HAILSTONE_WARNINGS})
  target_link_libraries(m2items PRIVATE hailstone_engine)

  # m2spells: writes spell_visuals.txt from an archive folder's spell tables, and finds spells by name
  # (docs/m2-models.md "Spell effects").
  add_executable(m2spells tools/m2spells.cpp ${HAILSTONE_WIN_MANIFEST})
  target_compile_options(m2spells PRIVATE ${HAILSTONE_WARNINGS})
  target_link_libraries(m2spells PRIVATE hailstone_engine)

  # m2cache: writes a texture pack's cache, one MPQ of only what its override files use, with the tables their rows
  # come from (docs/m2-models.md "A pack's cache").
  add_executable(m2cache tools/m2cache.cpp ${HAILSTONE_WIN_MANIFEST})
  target_compile_options(m2cache PRIVATE ${HAILSTONE_WARNINGS})
  target_link_libraries(m2cache PRIVATE hailstone_engine)

  # m2races: writes race_visuals.txt from an archive folder's creature tables, and finds creatures by model name
  # (docs/m2-models.md "Creature models").
  add_executable(m2races tools/m2races.cpp ${HAILSTONE_WIN_MANIFEST})
  target_compile_options(m2races PRIVATE ${HAILSTONE_WARNINGS})
  target_link_libraries(m2races PRIVATE hailstone_engine)

  # The pack author's tools go in the client's dev tree, hailstone/tools/ (docs/m2-guide.md "The tools"), beside the
  # client a pack is made for, whatever the configuration ($<0:> keeps a multi-config build from adding Release/).
  # They find the shipped dbdef/ in the client's m2/ above them (assets/dbc/db2_defs.h). Windows has no rpath: their
  # DLLs (SDL3, zlib) are copied beside them.
  set(HAILSTONE_M2_TOOLS mpqdump m2items m2spells m2cache m2races)
  foreach(tool ${HAILSTONE_M2_TOOLS})
    set_target_properties(${tool} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${HAILSTONE_TREE_DIR}/tools$<0:>)
    if(WIN32)
      add_custom_command(TARGET ${tool} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:${tool}> $<TARGET_FILE_DIR:${tool}>
        COMMAND_EXPAND_LISTS)
    endif()
  endforeach()
  # The scripts that run them for a pack's pictures (docs/m2-models.md "Race images", "Item images", "Spell images")
  # go beside them, so a client's tools/ folder holds them all; looked at again whenever m2races, m2items or m2spells
  # is built. One target copies them for all three: copies by each tool at once got in each other's way.
  set(HAILSTONE_M2_SCRIPTS tools/m2_images.py tools/m2_create_race_images.py tools/m2_create_item_images.py
                           tools/m2_create_spell_images.py)
  list(TRANSFORM HAILSTONE_M2_SCRIPTS PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/)
  add_custom_target(hailstone_m2_scripts
    COMMAND ${CMAKE_COMMAND} -E make_directory ${HAILSTONE_TREE_DIR}/tools
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${HAILSTONE_M2_SCRIPTS} ${HAILSTONE_TREE_DIR}/tools)
  foreach(tool m2races m2items m2spells)
    add_dependencies(${tool} hailstone_m2_scripts)
  endforeach()
endif()
