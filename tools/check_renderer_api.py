#!/usr/bin/env python3
"""Check the boundary between portable drawing code and renderer modules.

Usage: tools/check_renderer_api.py [repo root]

Like check_layers, inspect literal includes even inside conditional compilation.
Follow renderer headers from the portable paths so a shared helper cannot pull
in a driver. Display still bridges to the original Vulkan rendering path.
Also inspect direct CMake module registrations, source lists and links without evaluating CMake.
"""

import posixpath
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_core_names import strip_c  # noqa: E402
from check_layers import LEVEL, SOURCE_EXT  # noqa: E402

INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*[<"]([^">]+)[">]', re.M)
STRING = re.compile(r'R"(\w*)\(.*?\)\1"|"(?:\\.|[^"\\\n])*"', re.S)
DRIVER_HEADER = re.compile(
    r"(?:vulkan|gl|opengl|gles\d*|metal|metalKit|directx)/|"
    r"(?:.*/)?(?:volk|vk_mem_alloc|vk_\w+|d3d\w*|dxgi\w*|sdl_(?:opengl|vulkan|metal)\w*|imgui_impl_(?:vulkan|dx\d+|opengl\d+))\.h$",
    re.I,
)
DRIVER = re.compile(
    r"\b(?:Vk[A-Z]\w*|vk[A-Z]\w*|VK_\w+|Vma[A-Z]\w*|vulkan_backend|I?D3D\d+\w*|I?DXGI\w*|MTL[A-Z]\w*|"
    r"GL_\w+|GL(?:uint|int|enum|sizei|sync|float)|gl[A-Z]\w*(?=\s*\())\b"
)
STL = re.compile(r"\bstd::(?:vector|array|span|(?:unordered_)?(?:map|set)|string(?:_view)?|"
                 r"(?:shared|unique|weak)_ptr|function|optional|filesystem)\b")
CALL = re.compile(r"^\s*(hailstone_renderer|target_link_libraries|target_sources|add_library|set|list)\s*\(([^)]*)\)",
                  re.I | re.M)


def project_header(src: Path, file: str, header: str) -> str:
    header = header.replace("\\", "/")
    if header.startswith(".") or (src / file).parent.joinpath(header).is_file():
        return posixpath.normpath(posixpath.join(posixpath.dirname(file), header))
    return posixpath.normpath(header).removeprefix("src/")


def module_dependency(module: str, dep: str) -> bool:
    if dep == "render/rhi.h" or dep.startswith(("platform/", f"render/{module}/")):
        return True
    # Vulkan recompiles the low-level renderer with its texture decoder and
    # cache hash. Logging goes over the ABI instead of linking core/log.cpp.
    return module == "vulkan" and (
        dep.startswith("render/") or dep in {"assets/texture.h", "assets/texture.cpp",
                                             "assets/png_read.cpp", "core/sha256.cpp"} or
        (dep.startswith("core/") and dep.endswith((".h", ".hpp", ".inl", ".inc")))
    )


def violations(root: Path) -> list[str]:
    src = root / "src"
    render = src / "render"
    errors = []
    # Module names and implementation folders need not match (dx12 uses d3d12/).
    cmake = re.sub(r"#[^\n]*", "", (root / "CMakeLists.txt").read_text(encoding="utf-8"))
    calls = [(cmd.lower(), body.replace('"', '').split()) for cmd, body in CALL.findall(cmake)]
    modules = {p.parent.name for p in render.glob("*/backend.*")} | {"vulkan"}
    targets = {"hailstone_${name}": "", "hailstone_vulkan": "vulkan"}
    for cmd, args in calls:
        if cmd == "hailstone_renderer" and len(args) >= 2:
            folder = Path(args[1]).parent.name or args[0]
            targets["hailstone_" + args[0]] = folder
            modules.add(folder)
        elif cmd == "add_library" and "MODULE" in args and any(
                arg.startswith("src/render/") for arg in args):
            targets.setdefault(args[0], args[0].removeprefix("hailstone_"))
    lists = {}
    for cmd, args in calls:
        if not args:
            continue
        if cmd == "set":
            lists[args[0]] = args[1:]
            continue
        if cmd == "list":
            if len(args) >= 2 and args[0].upper() == "APPEND":
                lists.setdefault(args[1], []).extend(args[2:])
            continue
        target = "hailstone_" + args[0] if cmd == "hailstone_renderer" else args[0]
        if target not in targets:
            continue
        # A source list shared with hailstone_engine is part of the module too.
        dependencies = []
        for item in args[1:]:
            variable = re.fullmatch(r"\$\{(\w+)\}", item)
            dependencies.extend(lists.get(variable[1], [item]) if variable else [item])
        for arg in dependencies:
            source = re.search(r"(?:^|/)src/([\w./]+)", arg)
            if re.search(r"\bhailstone_(?:engine|game)\b", arg) or (
                    source and not module_dependency(targets[target], posixpath.normpath(source.group(1)))):
                errors.append(f"CMakeLists.txt: {cmd}({args[0]} ...) pulls client code into a renderer via {arg}")

    backend_paths = tuple(f"render/{name}/" for name in modules)
    seen = set()

    def check(file: str, module: str = "") -> None:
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
            elif dep.startswith("render/") and (src / dep).is_file():
                check(dep)
        if not module:
            tokens = STRING.sub("", INCLUDE.sub("", code))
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
        elif path.parent == render and (path.stem in {"rhi", "renderer", "renderer_choice", "renderer_module"}
                                        or path.stem.startswith("portable_")):
            check(path.relative_to(src).as_posix())
    for path in sorted((src / "ui").glob("imgui_renderer.*")):
        check(path.relative_to(src).as_posix())
    return errors


def main() -> int:
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent
    errors = violations(root)
    for error in errors:
        print(error, file=sys.stderr)
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
