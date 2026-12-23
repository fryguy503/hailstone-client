#!/usr/bin/env python3
"""Check the boundary between portable drawing code and renderer modules.

Usage: tools/check_renderer_api.py [repo root]

Like check_layers, inspect literal includes even inside conditional compilation.
Follow project headers from portable entry points so a shared helper cannot
pull in a driver. The client still owns concrete scene objects, but direct
driver use belongs behind its native adapters and GPU calls in the module.
Inspect literal CMake targets and lists without evaluating CMake.
"""

import posixpath
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_core_names import strip_c  # noqa: E402
from check_layers import LEVEL, SOURCE_EXT  # noqa: E402

INCLUDE = re.compile(r'^[ \t]*#[ \t]*(?:include|import)[ \t]*[<"]([^">]+)[">]', re.M)
STRING = re.compile(r'R"(\w*)\(.*?\)\1"|"(?:\\.|[^"\\\n])*"', re.S)
DRIVER_HEADER = re.compile(
    r"(?:vulkan|gl|opengl|gles\d*|metal|metalkit|directx)/|QuartzCore/CAMetal|"
    r"(?:.*/)?(?:volk|vk_mem_alloc|vk_\w+|d3d\w*|dxgi\w*|sdl_(?:opengl|vulkan|metal)\w*|"
    r"imgui_impl_(?:vulkan|dx\d+|opengl\d+|metal))\.h$",
    re.I,
)
DRIVER = re.compile(
    r"\b(?:(?:Vk|vk|Vma|vma|volk)[A-Z]\w*|(?:VK|VMA|VOLK)_\w+|vulkan_backend|vulkan(?=\s*\()|"
    r"ImGui_Impl(?:Vulkan|DX\d+|OpenGL\d+|Metal)_\w+|SDL_(?:Vulkan|GL|Metal)_\w+|"
    r"I?D3D\d+\w*|I?DXGI\w*|MTL[A-Z]\w*|CAMetal\w+|"
    r"GL_\w+|GL(?:uint|int|enum|sizei|sync|float)|gl[A-Z]\w*(?=\s*\())\b"
)
# Shared UI and effect classes have native overloads taking an opaque context.
OPAQUE_CONTEXT = re.compile(r"\bclass\s+VkContext\s*;|\bVkContext(?=\s*[*&])")
STL = re.compile(r"\bstd::(?:vector|array|span|(?:unordered_)?(?:map|set)|string(?:_view)?|"
                 r"(?:shared|unique|weak)_ptr|function|optional|filesystem)\b")
CALL = re.compile(
    r"^\s*(hailstone_renderer|hailstone_add_extension|target_link_libraries|target_sources|"
    r"target_link_options|link_libraries|add_link_options|set_target_properties|set_property|"
    r"add_library|add_executable|set|list|if|elseif|else|endif)\s*\(([^)]*)\)",
    re.I | re.M,
)
CLIENT_TARGETS = {"hailstone", "hailstone_engine", "hailstone_runtime"}
SCENE_MODULES = {"vulkan", "metal"}
VULKAN_GLUE = {"app/item_preview_vulkan.cpp", "app/nameplate_vulkan.cpp", "ui/imgui_vk_textures.cpp"}
VULKAN_CALL = re.compile(
    r"\b(?:(?:vk|vma|volk)[A-Z]\w*|ImGui_ImplVulkan_\w+)(?=\s*\()|"
    r"^[ \t]*#[ \t]*define\s+(?:VMA|VOLK)_IMPLEMENTATION\b", re.M
)


def project_header(src: Path, file: str, header: str) -> str:
    header = header.replace("\\", "/")
    if header.startswith(".") or (src / file).parent.joinpath(header).is_file():
        return posixpath.normpath(posixpath.join(posixpath.dirname(file), header))
    return posixpath.normpath(header).removeprefix("src/")


def module_dependency(module: str, dep: str) -> bool:
    if dep == "render/rhi.h" or dep.startswith(("platform/", f"render/{module}/")):
        return True
    # Both native scene modules compile the common passes and use the runtime.
    return module in SCENE_MODULES and (
        dep.startswith("render/") or dep in {"assets/texture.h", "assets/texture.cpp",
                                             "assets/png_read.cpp", "core/sha256.cpp"} or
        (dep.startswith("core/") and dep.endswith((".h", ".hpp", ".inl", ".inc")))
    )


def source_path(arg: str) -> str:
    source = re.search(r"(?:^|[/:])src/([\w./+-]+)", arg.replace("\\", "/"))
    return posixpath.normpath(source[1]) if source else ""


def cmake_calls(root: Path):
    for path in [root / "CMakeLists.txt", *sorted((root / "cmake/extensions").glob("*.cmake"))]:
        cmake = re.sub(r"#[^\n]*", "", path.read_text(encoding="utf-8"))
        browser = []
        for cmd, body in CALL.findall(cmake):
            args = body.replace('"', '').replace(';', ' ').split()
            # The web client has no dynamic modules. Limit this exception to
            # the literal OpenGL link inside the browser-only CMake arm.
            if cmd.lower() == "if":
                browser.append(args == ["EMSCRIPTEN"])
                continue
            if cmd.lower() in {"else", "elseif", "endif"}:
                if browser:
                    browser.pop()
                if cmd.lower() != "endif":
                    browser.append(cmd.lower() == "elseif" and args == ["EMSCRIPTEN"])
                continue
            if any(browser) and cmd.lower() == "target_link_libraries" and args == [
                    "hailstone", "PRIVATE", "hailstone_opengl"]:
                continue
            if cmd.lower() == "hailstone_add_extension":
                # Only SOURCES and LIBRARIES reach the client in cmake/Extensions.cmake.
                section = ""
                for arg in args[1:]:
                    if arg in {"SOURCES", "TESTS", "LIBRARIES", "TEST_LIBRARIES"}:
                        section = arg
                    elif section in {"SOURCES", "LIBRARIES"}:
                        command = "target_sources" if section == "SOURCES" else "target_link_libraries"
                        yield command, ["hailstone_engine", arg]
            elif cmd.lower() in {"link_libraries", "add_link_options"}:
                yield "target_link_libraries", ["hailstone", *args]
            elif cmd.lower() in {"set_property", "set_target_properties"}:
                if cmd.lower() == "set_property" and args[:1] != ["TARGET"]:
                    continue
                # LINK_FLAGS includes MSVC's /DELAYLOAD, which still creates an import.
                for i, arg in enumerate(args):
                    if re.fullmatch(r"(?:INTERFACE_)?LINK_(?:OPTIONS|LIBRARIES|FLAGS(?:_\w+)?)", arg):
                        for target in args:
                            if target in {"PROPERTY", "PROPERTIES"}:
                                break
                            if target not in {"TARGET", "APPEND", "APPEND_STRING"}:
                                yield "target_link_options", [target, *args[i + 1:]]
            else:
                yield cmd.lower(), args


def check_targets(root: Path, modules: set[str], errors: list[str]) -> None:
    # Module names and implementation folders need not match (dx12 uses d3d12/).
    calls = list(cmake_calls(root))
    targets = {"hailstone_${name}": "", "hailstone_vulkan": "vulkan"}
    for cmd, args in calls:
        if cmd == "hailstone_renderer" and len(args) >= 2:
            folder = Path(args[1]).parent.name or args[0]
            targets["hailstone_" + args[0]] = folder
            modules.add(folder)
        elif cmd == "add_library" and "MODULE" in args and any(
                arg.startswith("src/render/") for arg in args):
            name = args[0].removeprefix("hailstone_")
            folder = "d3d12" if name == "dx12" else name
            targets.setdefault(args[0], folder)
            modules.add(folder)
    lists = {}
    client = {}
    vulkan = set(VULKAN_GLUE)
    links = {}

    def expand(items):
        # Resolve simple list aliases when they are defined, as CMake does.
        for item in items:
            variable = re.fullmatch(r"\$\{(\w+)\}", item)
            if variable and variable[1] in lists:
                yield from lists[variable[1]]
            else:
                yield item

    for cmd, args in calls:
        if not args:
            continue
        if cmd == "set":
            lists[args[0]] = list(expand(args[1:]))
            continue
        if cmd == "list":
            if len(args) >= 2 and args[0].upper() in {"APPEND", "PREPEND"}:
                lists.setdefault(args[1], []).extend(list(expand(args[2:])))
            continue
        target = "hailstone_" + args[0] if cmd == "hailstone_renderer" else args[0]
        if cmd in {"target_link_libraries", "target_link_options"} or (
                cmd == "add_library" and args[1:2] == ["ALIAS"]):
            links.setdefault(target, []).extend(expand(args[1:]))
        if target not in targets and target not in CLIENT_TARGETS:
            continue
        for arg in expand(args[1:]):
            file = source_path(arg)
            if target in CLIENT_TARGETS:
                if cmd in {"target_link_libraries", "target_link_options"}:
                    continue
                if file:
                    client.setdefault(file, set()).add(target)
                if re.search(r"\$\{(?:HAILSTONE_VULKAN_SOURCES|imgui_vulkan_backend)\}|\bimgui_impl_vulkan\.cpp", arg):
                    errors.append(f"CMakeLists.txt: {target} compiles Vulkan implementation {arg}")
                continue
            if targets[target] in SCENE_MODULES and file and cmd != "target_link_libraries":
                if target == "hailstone_vulkan":
                    vulkan.add(file)
                if file in VULKAN_GLUE:
                    continue
            if re.search(r"\bhailstone_(?:engine|game)\b", arg) or (
                    targets[target] not in SCENE_MODULES and re.search(r"\bhailstone_runtime\b", arg)) or (
                    file and not module_dependency(targets[target], file)):
                errors.append(f"CMakeLists.txt: {cmd}({args[0]} ...) pulls client code into a renderer via {arg}")

    # A module must be optional at process start, including on ELF with
    # eager binding. Follow local link dependencies and aliases, but not
    # add_dependencies (build ordering) or header-only Vulkan targets.
    names = "|".join(re.escape(name) for name in targets)
    forbidden = re.compile(rf"(?<!\w)(?:-l|lib)?(?:{names}|Vulkan::Vulkan|vulkan(?:-1)?)(?![\w:])", re.I)
    pending = list(CLIENT_TARGETS)
    visited = set()
    while pending:
        target = pending.pop()
        if target in visited:
            continue
        visited.add(target)
        for arg in links.get(target, ()):
            if forbidden.search(arg):
                errors.append(f"CMakeLists.txt: {target} links a renderer into the client via {arg}")
            else:
                pending.extend(token for token in re.findall(r"[\w.-]+(?:::[\w.-]+)*", arg) if token in links)

    # Inspect only the actual client translation units. The diagnostic GPU lab
    # and test probes are separate executables and may issue their own calls.
    vulkan.update(source_path(item) for item in lists.get("HAILSTONE_VULKAN_SOURCES", ()))
    for file, owners in sorted(client.items()):
        targets_text = ", ".join(sorted(owners))
        if file in vulkan or file.startswith("render/vulkan/"):
            errors.append(f"CMakeLists.txt: {targets_text} compiles Vulkan implementation src/{file}")
            continue
        if any(file.startswith(f"render/{name}/") for name in modules):
            errors.append(f"CMakeLists.txt: {targets_text} compiles renderer implementation src/{file}")
            continue
        path = root / "src" / file
        if path.suffix.lower() not in {".c", ".cc", ".cpp", ".cxx", ".m", ".mm"} or not path.is_file():
            continue
        code = path.read_text(encoding="utf-8", errors="replace")
        if not any(word in code for word in ("vk", "vma", "volk", "ImGui_ImplVulkan_", "_IMPLEMENTATION")):
            continue
        tokens = STRING.sub("", strip_c(code))
        for call in VULKAN_CALL.finditer(tokens):
            errors.append(f"src/{file}: {targets_text} uses {call.group().strip()} outside the Vulkan module")


def violations(root: Path) -> list[str]:
    src = root / "src"
    render = src / "render"
    errors = []
    modules = {p.parent.name for p in render.glob("*/backend.*")} | {"vulkan"}
    check_targets(root, modules, errors)

    backend_paths = tuple(f"render/{name}/" for name in modules)
    seen = set()

    def check(file: str, module: str = "", *, direct_only: bool = False) -> None:
        if file in seen:
            return
        seen.add(file)
        code = strip_c((src / file).read_text(encoding="utf-8", errors="replace"))
        for header in INCLUDE.findall(code):
            dep = project_header(src, file, header)
            local = dep.split("/")[0] in LEVEL
            if module:
                if local and not module_dependency(module, dep):
                    errors.append(f"src/{file}: independent renderer includes client header {header}")
            elif file == "render/rhi.h" and (local or dep.startswith("SDL3/")):
                errors.append(f"src/{file}: renderer ABI depends on {header}")
            elif DRIVER_HEADER.match(dep) or dep.startswith(backend_paths):
                errors.append(f"src/{file}: portable code includes graphics header {header}")
            elif not direct_only and local and (src / dep).is_file():
                check(dep)
        if not module:
            tokens = STRING.sub("", INCLUDE.sub("", code))
            if (file.startswith(("ui/", "app/")) and file.endswith(".h")
                    and not file.startswith(("app/client_app", "app/model_batch", "ui/imgui_renderer."))):
                tokens = OPAQUE_CONTEXT.sub("", tokens)
            match = DRIVER.search(tokens)
            if match:
                errors.append(f"src/{file}: portable code uses graphics API {match.group()}")
            if file == "render/rhi.h" and (match := STL.search(tokens)):
                errors.append(f"src/{file}: renderer ABI exposes {match.group()}")

    for path in sorted(render.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in SOURCE_EXT:
            continue
        folder = path.relative_to(render).parts[0]
        if folder in modules:
            check(path.relative_to(src).as_posix(), folder)
        elif path.parent == render and (path.name in {"display.h", "scene_options.h"}
                                        or path.stem in {"rhi", "renderer", "renderer_choice", "renderer_module"}
                                        or path.stem.startswith("portable_")):
            check(path.relative_to(src).as_posix())
    for path in sorted((src / "ui").glob("imgui_renderer.*")):
        check(path.relative_to(src).as_posix())
    for path in sorted((src / "app").glob("*")):
        if path.suffix.lower() not in SOURCE_EXT or not path.is_file():
            continue
        if path.name in {"main.cpp", "zone_viewer.cpp", "model_viewer.cpp"} or path.stem.startswith("model_batch"):
            check(path.relative_to(src).as_posix())
    # Run direct-only checks last so they never short-circuit a portable include walk.
    # client_app_internal.h still includes the concrete scene renderers.
    for path in sorted((src / "app").glob("client_app*")):
        if path.suffix.lower() in SOURCE_EXT and path.is_file() and not path.name.endswith("_vulkan.cpp"):
            check(path.relative_to(src).as_posix(), direct_only=True)
    return errors


def main() -> int:
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent
    errors = violations(root)
    for error in errors:
        print(error, file=sys.stderr)
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
