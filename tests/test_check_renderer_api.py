"""Portable renderer boundaries, including new backends and common headers."""

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import check_renderer_api  # noqa: E402


class RendererApiTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.write("CMakeLists.txt", "hailstone_renderer(dx12 src/render/d3d12/backend.cpp d3d12 dxgi)\n")
        self.write("src/render/rhi.h", "#include <cstdint>\nstruct Texture { std::uint64_t id; };\n")

    def write(self, file, text):
        path = self.root / file
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def errors(self):
        return "\n".join(check_renderer_api.violations(self.root))

    def test_scene_code_can_use_game_data_but_modules_use_only_the_contract(self):
        self.write("src/render/portable_zone.cpp", '#include "game/scene_light.h"\n#include "render/renderer.h"\n')
        self.write("src/render/renderer.h", '#include "render/rhi.h"\n#include <vector>\nstd::vector<Texture> images;')
        self.write("src/render/d3d12/backend.cpp", '#include "render/rhi.h"\n#include "platform/d3d12.h"\n'
                                                  '#include <d3d12.h>\n#include "render/d3d12/heap.h"\nID3D12Device* gpu;')
        self.write("src/render/metal/backend.mm", '#include "../rhi.h"\n#include <Metal/Metal.h>\n')
        self.assertEqual(self.errors(), "")

    def test_vulkan_can_compile_shared_renderer_and_texture_code_but_not_link_client_code(self):
        good = """
            hailstone_renderer(vulkan src/render/vulkan/module.cpp)
            set(HAILSTONE_VULKAN_SOURCES src/render/vk_context.cpp src/render/gpu.cpp
                src/platform/window_vulkan.cpp src/assets/texture.cpp src/assets/png_read.cpp src/core/sha256.cpp)
            target_sources(hailstone_vulkan PRIVATE src/render/vulkan/backend.cpp ${HAILSTONE_VULKAN_SOURCES})
        """
        self.write("CMakeLists.txt", good)
        self.write("src/render/vk_context.h", '#include <volk.h>\nclass VkContext { VkDevice device; };')
        self.write("src/render/vulkan/backend.h", '#include "render/rhi.h"\n')
        self.write("src/render/vulkan/module.cpp", '#include "render/vulkan/backend.h"\n#include "core/log.h"\n')
        self.write("src/render/vulkan/backend.cpp", '#include "render/vk_context.h"\n#include "assets/texture.h"\n'
                                                   '#include "platform/window_vulkan.h"\nVkDevice device;')
        self.assertEqual(self.errors(), "")
        for dep in ("game/world.h", "ui/ui_textures.h", "assets/character.h"):
            with self.subTest(header=dep):
                self.write("src/render/vulkan/backend.cpp", f'#include "{dep}"')
                self.assertIn(dep, self.errors())
        self.write("src/render/vulkan/backend.cpp", "")
        for line in ("target_link_libraries(hailstone_vulkan PRIVATE hailstone_engine)",
                     "target_sources(hailstone_vulkan PRIVATE src/core/log.cpp)",
                     "list(APPEND HAILSTONE_VULKAN_SOURCES src/game/light_list.cpp)",
                     "target_sources(hailstone_vulkan PRIVATE src/assets/texture_overrides.cpp)"):
            with self.subTest(line=line):
                self.write("CMakeLists.txt", good.replace("target_sources(", line + "\n            target_sources("))
                self.assertIn("CMakeLists.txt", self.errors())

    def test_renderer_selection_cannot_expose_or_call_vulkan(self):
        for code in ('#include "render/vulkan/backend.h"', 'auto& api = rhi::vulkan_backend();'):
            with self.subTest(code=code):
                self.write("src/render/renderer_choice.cpp", code)
                self.assertIn("src/render/renderer_choice.cpp", self.errors())

    def test_metal_window_and_driver_stay_in_the_selected_module(self):
        cmake = 'hailstone_renderer(metal src/render/metal/backend.mm "-framework Metal")\n'
        self.write("CMakeLists.txt", cmake)
        self.write("src/render/metal/backend.mm", '#import <Metal/Metal.h>\n#include "platform/window_metal.h"\n')
        self.write("src/platform/window_metal.h", '#import <QuartzCore/CAMetalLayer.h>\n')
        self.assertEqual(self.errors(), "")
        self.write("CMakeLists.txt", cmake + "target_sources(hailstone_engine PRIVATE src/render/metal/backend.mm)")
        self.assertIn("compiles renderer implementation src/render/metal/backend.mm", self.errors())
        self.write("CMakeLists.txt", cmake)
        for code in ('#import <Metal/Metal.h>', '#include "platform/window_metal.h"', "CAMetalLayer* layer;"):
            with self.subTest(code=code):
                self.write("src/app/main.cpp", code)
                self.assertIn("portable code", self.errors())

    def test_metal_reuses_native_passes_but_cannot_reach_game_or_client(self):
        cmake = """
            set(HAILSTONE_VULKAN_SOURCES src/render/zone_renderer.cpp src/app/nameplate_vulkan.cpp)
            add_library(hailstone_vulkan SHARED src/render/vulkan/module.cpp ${HAILSTONE_VULKAN_SOURCES})
            set(metal_scene ${HAILSTONE_VULKAN_SOURCES})
            add_library(hailstone_metal MODULE src/render/vulkan/module.cpp ${metal_scene}
                        src/render/metal/device.mm)
            target_link_libraries(hailstone_metal PRIVATE hailstone_runtime Vulkan::Headers)
            add_library(hailstone_dx12 MODULE src/render/d3d12/backend.cpp)
        """
        self.write("CMakeLists.txt", cmake)
        self.write("src/render/metal/device.mm", '#include "render/vk_context.h"\n#include "core/log.h"\n')
        self.assertEqual(self.errors(), "")
        for line in ("target_sources(hailstone_engine PRIVATE src/render/metal/device.mm)",
                     "target_link_libraries(hailstone_metal PRIVATE hailstone_engine)",
                     "target_link_libraries(hailstone PRIVATE hailstone_metal)",
                     "target_sources(hailstone_dx12 PRIVATE src/render/vk_context.cpp)"):
            with self.subTest(line=line):
                self.write("CMakeLists.txt", cmake + line)
                self.assertIn("CMakeLists.txt", self.errors())
        self.write("CMakeLists.txt", cmake)
        self.write("src/render/metal/device.mm", '#include "game/world.h"\n')
        self.assertIn("game/world.h", self.errors())

    def test_browser_links_opengl_but_desktop_requires_a_module(self):
        web = """
            if(EMSCRIPTEN)
                add_library(hailstone_opengl STATIC src/render/opengl/backend.cpp)
                target_link_libraries(hailstone PRIVATE hailstone_opengl)
            else()
                add_library(hailstone_opengl MODULE src/render/opengl/backend.cpp)
            endif()
        """
        self.write("CMakeLists.txt", web)
        self.assertEqual(self.errors(), "")
        link = "target_link_libraries(hailstone PRIVATE hailstone_opengl)"
        for cmake in (web + link, web.replace("endif()", link + "\nendif()"),
                      web.replace("if(EMSCRIPTEN)", "if(NOT EMSCRIPTEN)")):
            self.write("CMakeLists.txt", cmake)
            self.assertIn("links a renderer into the client", self.errors())

    def test_native_scene_glue_is_allowed_only_as_scene_sources(self):
        cmake = """
            hailstone_renderer(vulkan src/render/vulkan/module.cpp hailstone_runtime imgui)
            hailstone_renderer(dx12 src/render/d3d12/backend.cpp)
            set(GLUE src/app/item_preview_vulkan.cpp src/app/nameplate_vulkan.cpp src/ui/imgui_vk_textures.cpp)
            target_sources(hailstone_vulkan PRIVATE ${GLUE})
        """
        self.write("CMakeLists.txt", cmake)
        self.assertEqual(self.errors(), "")
        for line in ("target_sources(hailstone_dx12 PRIVATE ${GLUE})",
                     "target_link_libraries(hailstone_dx12 PRIVATE hailstone_runtime)",
                     "target_sources(hailstone_vulkan PRIVATE src/app/client_app_vulkan.cpp)",
                     "target_sources(hailstone_vulkan PRIVATE src/ui/new_vk_textures.cpp)"):
            with self.subTest(line=line):
                self.write("CMakeLists.txt", cmake + line)
                self.assertIn("CMakeLists.txt", self.errors())
        self.write("CMakeLists.txt", cmake)
        self.write("src/render/vulkan/backend.cpp", '#include "ui/imgui_vk_textures.cpp"')
        self.assertIn("ui/imgui_vk_textures.cpp", self.errors())

    def test_client_cannot_compile_vulkan_sources_even_via_lists(self):
        cmake = """
            add_library(hailstone_runtime SHARED src/core/log.cpp)
            set(HAILSTONE_VULKAN_SOURCES src/render/gpu.cpp)
            list(APPEND HAILSTONE_VULKAN_SOURCES src/render/vma_impl.cpp ${imgui_vulkan_backend})
            set(ALIAS "${HAILSTONE_VULKAN_SOURCES}")
            add_library(hailstone_engine STATIC src/game/movement.cpp)
            add_executable(hailstone src/app/main.cpp)
            target_link_libraries(hailstone_engine PUBLIC hailstone_runtime)
        """
        self.write("CMakeLists.txt", cmake)
        self.assertEqual(self.errors(), "")
        for line in ('target_sources(hailstone_engine PRIVATE ${ALIAS})',
                     'target_sources(hailstone_runtime PRIVATE "${PROJECT_SOURCE_DIR}/src/render/../render/gpu.cpp")',
                     'target_sources(hailstone PRIVATE ${HAILSTONE_VULKAN_SOURCES})',
                     'target_sources(hailstone PRIVATE ${imgui_vulkan_backend})',
                     'target_sources(hailstone_engine PRIVATE src/render/vulkan/module.cpp)',
                     'target_sources(hailstone_engine PRIVATE ${CMAKE_BINARY_DIR}/imgui_impl_vulkan.cpp)'):
            with self.subTest(line=line):
                self.write("CMakeLists.txt", cmake + line)
                self.assertIn("compiles Vulkan implementation", self.errors())
        self.write("CMakeLists.txt", cmake.replace("src/core/log.cpp", "src/render/vma_impl.cpp"))
        self.assertIn("hailstone_runtime compiles Vulkan implementation", self.errors())

    def test_only_tests_and_gpu_tools_can_link_renderer_targets(self):
        cmake = """
            hailstone_renderer(vulkan src/render/vulkan/module.cpp hailstone_runtime imgui)
            hailstone_renderer(dx12 src/render/d3d12/backend.cpp d3d12 dxgi)
            hailstone_renderer(another src/render/other/backend.cpp)
            target_link_libraries(hailstone PRIVATE hailstone_engine)
            target_link_libraries(hailstone_engine PUBLIC hailstone_runtime Vulkan::Headers volk::volk_headers)
            add_dependencies(hailstone hailstone_vulkan hailstone_dx12)
            target_link_libraries(hailstone_gpu_lab PUBLIC hailstone_engine hailstone_vulkan)
            target_link_libraries(hailstone_tests PRIVATE hailstone_gpu_lab hailstone_vulkan)
            target_link_libraries(world_geometry_probe PRIVATE hailstone_engine hailstone_vulkan)
            target_link_options(hailstone_tests PRIVATE /DELAYLOAD:hailstone_vulkan.dll)
            set_target_properties(hailstone PROPERTIES INSTALL_RPATH "$ORIGIN")
            set(RENDERER_LIBS hailstone_vulkan)
            add_library(Provider::Test ALIAS hailstone_dx12)
        """
        self.write("CMakeLists.txt", cmake)
        self.assertEqual(self.errors(), "")
        for line in ("target_link_libraries(hailstone PRIVATE hailstone_dx12)",
                     "target_link_libraries(hailstone_engine PUBLIC ${RENDERER_LIBS})",
                     "target_link_libraries(hailstone_runtime PRIVATE ${ROOT}/renderers/hailstone_vulkan.so)",
                     "target_link_libraries(hailstone_runtime PRIVATE Vulkan::Vulkan)",
                     "target_link_libraries(hailstone PRIVATE $<LINK_ONLY:hailstone_another>)",
                     "target_link_libraries(hailstone PRIVATE Provider::Test)",
                     "target_link_libraries(hailstone_engine PRIVATE hailstone_gpu_lab)",
                     "target_link_options(hailstone PRIVATE /DELAYLOAD:HAILSTONE_VULKAN.dll)",
                     "set_property(TARGET hailstone APPEND PROPERTY LINK_OPTIONS /delayload:hailstone_dx12.dll)",
                     "set_target_properties(hailstone_engine PROPERTIES LINK_FLAGS /DELAYLOAD:hailstone_vulkan.dll)",
                     "add_link_options(-lhailstone_vulkan)",
                     "link_libraries(vulkan-1.lib)"):
            with self.subTest(line=line):
                self.write("CMakeLists.txt", cmake + line)
                self.assertIn("links a renderer into the client", self.errors())

    def test_extension_cannot_link_renderer_into_engine_through_libraries(self):
        self.write("cmake/extensions/sample.cmake", """
            hailstone_add_extension(sample SOURCES src/game/sample.cpp LIBRARIES utility TEST_LIBRARIES hailstone_dx12)
        """)
        self.assertEqual(self.errors(), "")
        self.write("cmake/extensions/sample.cmake", """
            hailstone_add_extension(sample SOURCES src/game/sample.cpp LIBRARIES hailstone_dx12)
        """)
        self.assertIn("hailstone_engine links a renderer", self.errors())

    def test_direct_calls_are_checked_by_build_target(self):
        self.write("CMakeLists.txt", """
            set(APP src/app/main.cpp)
            add_executable(hailstone ${APP})
            add_library(hailstone_engine STATIC src/ui/widget.cpp)
            add_library(hailstone_runtime SHARED)
            target_sources(hailstone_runtime PRIVATE src/render/scene.cpp)
            add_library(hailstone_gpu_lab STATIC src/platform/gpu_external_memory_export.cpp)
            add_executable(hailstone_tests src/render/visibility_probe.cpp)
            target_sources(hailstone_vulkan PRIVATE src/render/zone_renderer.cpp)
        """)
        for file in ("src/platform/gpu_external_memory_export.cpp", "src/render/visibility_probe.cpp",
                     "src/render/zone_renderer.cpp"):
            self.write(file, "vkCreateDevice();")
        self.write("src/app/main.cpp", '// vkCreateImage()\n/* VkDevice gpu; vmaMapMemory() */\n'
                                       'auto text = "vkCmdBindPipeline()"; auto raw = R"(vkDestroyDevice())";')
        self.assertEqual(self.errors(), "")
        self.write("src/app/main.cpp", "vkCmdDraw /* command */ \n (cmd);")
        self.write("src/ui/widget.cpp", "if (ok) ::vmaCreateBuffer(a);")
        self.write("src/render/scene.cpp", "#define VMA_IMPLEMENTATION\nvolkInitializeCustom(loader);")
        errors = self.errors()
        self.assertIn("src/app/main.cpp: hailstone uses vkCmdDraw", errors)
        self.assertIn("src/ui/widget.cpp: hailstone_engine uses vmaCreateBuffer", errors)
        self.assertIn("src/render/scene.cpp: hailstone_runtime uses volkInitializeCustom", errors)
        self.assertIn("VMA_IMPLEMENTATION", errors)

    def test_extension_implementations_follow_their_engine_or_runtime_target(self):
        self.write("cmake/extensions/sample.cmake", """
            target_sources(hailstone_runtime PRIVATE src/assets/sample.cpp)
            hailstone_add_extension(sample SOURCES src/game/sample.cpp TESTS src/game/sample_probe.cpp)
        """)
        for file in ("src/assets/sample.cpp", "src/game/sample.cpp", "src/game/sample_probe.cpp"):
            self.write(file, "vkDestroyBuffer();")
        errors = self.errors()
        self.assertIn("src/assets/sample.cpp: hailstone_runtime", errors)
        self.assertIn("src/game/sample.cpp: hailstone_engine", errors)
        self.assertNotIn("sample_probe.cpp", errors)

    def test_imgui_vulkan_backend_calls_belong_to_the_module(self):
        self.write("CMakeLists.txt", """
            add_library(hailstone_engine STATIC src/ui/imgui_layer.cpp)
            add_library(hailstone_runtime SHARED src/ui/texture_ids.cpp)
            target_sources(hailstone_vulkan PRIVATE src/ui/imgui_vk_textures.cpp)
        """)
        self.write("src/ui/imgui_vk_textures.cpp", "ImGui_ImplVulkan_NewFrame();")
        self.write("src/ui/imgui_layer.cpp", "ImGui_ImplSDL3_NewFrame(); // ImGui_ImplVulkan_NewFrame()")
        self.assertEqual(self.errors(), "")
        self.write("src/ui/imgui_layer.cpp", "ImGui_ImplVulkan_RenderDrawData(data, cmd);")
        self.write("src/ui/texture_ids.cpp", "ImGui_ImplVulkan_Shutdown();")
        errors = self.errors()
        self.assertIn("hailstone_engine uses ImGui_ImplVulkan_RenderDrawData", errors)
        self.assertIn("hailstone_runtime uses ImGui_ImplVulkan_Shutdown", errors)

    def test_contract_cannot_depend_on_host_headers_or_expose_stl_objects(self):
        self.write("src/render/rhi.h", '#include "platform/window.h"\nstruct Draw { std::vector<float> data; };')
        errors = self.errors()
        self.assertIn("platform/window.h", errors)
        self.assertIn("std::vector", errors)

    def test_portable_sources_cannot_access_graphics_apis(self):
        for code in ('#include <vulkan/vulkan.h>', '#include "render/vk_context.h"', '#include <GL/gl.h>',
                     '#include <d3d12.h>', 'VkContext* vk;', 'ID3D12Device* device;', 'glDrawArrays();'):
            with self.subTest(code=code):
                self.write("src/render/portable_sky.cpp", code)
                self.assertIn("src/render/portable_sky.cpp", self.errors())

    def test_portable_entry_points_and_display_contract_are_driver_free(self):
        for file in ("app/main.cpp", "app/zone_viewer.cpp", "app/model_viewer.cpp", "app/model_batch.cpp",
                     "app/model_batch_spells.h", "app/model_batch_more.cpp", "render/display.h", "render/scene_options.h"):
            with self.subTest(file=file):
                self.write(f"src/{file}", '#include "render/vk_context.h"\nVkContext* device;')
                errors = self.errors()
                self.assertIn(f"src/{file}: portable code includes graphics header", errors)
                self.assertIn(f"src/{file}: portable code uses graphics API VkContext", errors)
                self.write(f"src/{file}", "")

    def test_portable_viewer_checks_indirect_driver_includes_and_calls(self):
        self.write("src/app/zone_viewer.cpp", '#include "app/effects.h"\n')
        self.write("src/app/effects.h", '#include "../ui/shared.h"\nclass VkContext;\nvoid draw(VkContext&);\n')
        self.write("src/ui/shared.h", '#include "app/effects.h"\n#include "render/helper.h"\nVkContext* ctx;')
        self.write("src/render/helper.h", '#include "render/rhi.h"\n')
        self.assertEqual(self.errors(), "")
        self.write("src/render/helper.h", '#include <volk.h>\n')
        self.assertIn("src/render/helper.h: portable code includes graphics header volk.h", self.errors())
        self.write("src/render/helper.h", "")
        self.write("src/ui/shared.h", "void draw() { vmaMapMemory(allocator, object, &data); }")
        self.assertIn("src/ui/shared.h: portable code uses graphics API vmaMapMemory", self.errors())

    def test_client_uses_scene_objects_without_direct_driver_access(self):
        self.write("src/app/client_app.cpp", '#include "app/client_app_internal.h"\n')
        self.write("src/app/client_app_internal.h", '#include "render/actor_renderer.h"\n')
        self.write("src/render/actor_renderer.h", '#include "render/vk_context.h"\nVkContext& device;')
        self.write("src/app/client_app_vulkan.cpp", '#include "render/vk_context.h"\nauto& vk = display.vulkan();')
        self.write("src/app/client_app_scene_vulkan.cpp", 'VkContext* vk;')
        self.write("src/app/client_app_options.cpp", 'auto name = "vulkan"; // display.vulkan()\n')
        self.assertEqual(self.errors(), "")
        for file, code in (("client_app.cpp", "display.vulkan();"),
                           ("client_app_internal.h", "VkDevice device;"),
                           ("client_app_options.cpp", "display->vulkan /* native */ ();"),
                           ("client_app_extra.cpp", '#include "render/vulkan/backend.h"'),
                           ("client_app_extra.h", "#include <d3d12.h>"),
                           ("client_app_portable.cpp", "ImGui_ImplVulkan_NewFrame();"),
                           ("client_app_vulkan.h", "vkCmdDraw(cmd);")):
            with self.subTest(file=file, code=code):
                self.write(f"src/app/{file}", code)
                self.assertIn(f"src/app/{file}:", self.errors())
                self.write(f"src/app/{file}", "")

    def test_shared_header_cannot_bring_a_driver_into_ui_or_scene_code(self):
        self.write("src/ui/imgui_renderer.cpp", '#include "render/helper.h"\n')
        self.write("src/render/helper.h", '#include "helper.h"\n# include <volk.h>\n')
        self.assertIn("src/render/helper.h", self.errors())
        self.write("src/render/helper.h", '#include "helper.h"\n// VkBuffer\n/* #include <volk.h> */\n'
                                          'const char* text = "VkContext";\n')
        self.assertEqual(self.errors(), "")

    def test_new_module_cannot_include_game_or_host_renderer_even_via_a_relative_path(self):
        self.write("src/render/new/backend.cpp", '#include "render/rhi.h"\n#include "private.h"\n')
        self.write("src/render/new/private.h", '#include "../../game/world.h"\n#include "render/renderer.h"\n')
        errors = self.errors()
        self.assertIn("game/world.h", errors)
        self.assertIn("render/renderer.h", errors)
        self.write("src/render/new/private.h", '#include "render/rhi.h"\n')
        self.write("src/render/renderer_module.cpp", '#include "render/new/private.h"\n')
        self.assertIn("src/render/renderer_module.cpp", self.errors())

    def test_cmake_cannot_add_client_code_to_a_renderer(self):
        self.write("CMakeLists.txt", """
            target_link_libraries(hailstone PRIVATE hailstone_engine)
            hailstone_renderer(alt src/render/new/module.cpp graphics)
            # target_link_libraries(hailstone_alt PRIVATE hailstone_engine)
        """)
        self.assertEqual(self.errors(), "")
        for line in ('hailstone_renderer(alt src/render/new/module.cpp hailstone_engine)',
                     'target_link_libraries(hailstone_alt\n PRIVATE hailstone_engine)',
                     'target_link_libraries(hailstone_${name} PRIVATE hailstone_engine)',
                     'target_sources(hailstone_alt PRIVATE src/game/world.cpp)'):
            with self.subTest(line=line):
                self.write("CMakeLists.txt", "hailstone_renderer(alt src/render/new/module.cpp graphics)\n" + line)
                self.assertIn("CMakeLists.txt", self.errors())


if __name__ == "__main__":
    unittest.main()
