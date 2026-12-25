#include "core/binary_header.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>

#include "core/byte_io.h"

namespace hailstone {

namespace {

template <typename T> T read(ByteReader& r, bool big) { return big ? r.be<T>() : r.le<T>(); }

bool magic(std::span<const std::byte> b, std::initializer_list<unsigned> m) {
    if (b.size() < m.size()) return false;
    std::size_t i = 0;
    for (unsigned v : m)
        if (std::to_integer<unsigned>(b[i++]) != v) return false;
    return true;
}

// ELF: e_ident, then e_type and e_machine in the file's own byte order.
BinaryHeader elf(std::span<const std::byte> b) {
    BinaryHeader h;
    ByteReader r(b);
    r.skip(5);
    const auto data = r.le<std::uint8_t>(); // EI_DATA: 1 little-endian, 2 big-endian
    if (data != 1 && data != 2) return h;
    r.seek(16);
    const bool big = data == 2;
    const auto type = read<std::uint16_t>(r, big);
    const auto machine = read<std::uint16_t>(r, big);
    h.format = BinaryFormat::Elf;
    h.library = type == 3; // ET_DYN
    h.program = type == 2 || type == 3; // ET_EXEC; a PIE is ET_DYN (its PT_INTERP is not read)
    switch (machine) {
    case 62: h.archs = {"x64"}; break;    // EM_X86_64
    case 183: h.archs = {"arm64"}; break; // EM_AARCH64
    case 3: h.archs = {"x86"}; break;     // EM_386
    case 40: h.archs = {"arm"}; break;    // EM_ARM
    default: h.archs = {"other"}; break;
    }
    return h;
}

// Whether the PE image whose COFF header starts at `coff` (just after "PE\0\0") is a .NET assembly of IL alone: the
// optional header's COM descriptor directory (entry 14) leads, through the section that holds it, to the CLI header,
// whose Flags has COMIMAGE_FLAGS_ILONLY (ECMA-335 II.25.3.3). Anything that does not read is not.
bool pe_il_only(std::span<const std::byte> b, std::size_t coff) {
    ByteReader r(b);
    r.seek(coff + 2);
    const auto sections = r.le<std::uint16_t>();
    r.skip(12);
    const auto optional_size = r.le<std::uint16_t>();
    r.skip(2); // Characteristics
    const std::size_t optional = coff + 20;
    const auto magic = r.le<std::uint16_t>();
    // NumberOfRvaAndSizes, then the directories: PE32 at 92 and 96, PE32+ at 108 and 112.
    std::size_t count_at = 0;
    if (magic == 0x10b) count_at = 92;
    else if (magic == 0x20b) count_at = 108;
    else return false;
    r.seek(optional + count_at);
    const auto directories = r.le<std::uint32_t>();
    if (directories < 15 || std::size_t{optional_size} < count_at + 4 + 15 * 8) return false;
    r.seek(optional + count_at + 4 + 14 * 8);
    const auto cli_rva = r.le<std::uint32_t>();
    const auto cli_size = r.le<std::uint32_t>();
    if (cli_rva == 0 || cli_size < 20) return false;
    // The section table follows the optional header, 40 bytes a section.
    const std::size_t table = optional + optional_size;
    for (std::uint32_t i = 0; i < std::uint32_t{sections} && i < 96; ++i) {
        r.seek(table + i * 40 + 8);
        const auto virtual_size = r.le<std::uint32_t>();
        const auto virtual_address = r.le<std::uint32_t>();
        const auto raw_size = r.le<std::uint32_t>();
        const auto raw_at = r.le<std::uint32_t>();
        const std::uint32_t extent = std::max(virtual_size, raw_size);
        if (cli_rva < virtual_address || cli_rva - virtual_address >= extent) continue;
        const std::uint64_t at = std::uint64_t{raw_at} + (cli_rva - virtual_address);
        if (cli_rva - virtual_address + 20u > raw_size || at + 20 > b.size()) return false;
        r.seek(static_cast<std::size_t>(at) + 16); // cb, the runtime version and the metadata directory before it
        return (r.le<std::uint32_t>() & 0x1u) != 0; // COMIMAGE_FLAGS_ILONLY
    }
    return false;
}

// PE: the DOS header's e_lfanew leads to "PE\0\0" and the COFF header's Machine and Characteristics.
BinaryHeader pe(std::span<const std::byte> b) {
    BinaryHeader h;
    ByteReader r(b);
    r.seek(0x3c);
    const auto at = r.le<std::uint32_t>();
    if (at > b.size() || b.size() - at < 24) return h;
    r.seek(at);
    if (r.le<std::uint32_t>() != 0x00004550u) return h; // "PE\0\0"
    const auto machine = r.le<std::uint16_t>();
    r.skip(16);
    const auto characteristics = r.le<std::uint16_t>();
    h.format = BinaryFormat::Pe;
    h.library = (characteristics & 0x2000u) != 0; // IMAGE_FILE_DLL
    h.program = !h.library && (characteristics & 0x0002u) != 0; // IMAGE_FILE_EXECUTABLE_IMAGE
    try {
        h.managed = pe_il_only(b, at + 4);
    } catch (const std::out_of_range&) {
        h.managed = false;
    }
    switch (machine) {
    case 0x8664: h.archs = {"x64"}; break;   // IMAGE_FILE_MACHINE_AMD64
    case 0xaa64: h.archs = {"arm64"}; break; // IMAGE_FILE_MACHINE_ARM64
    case 0x014c: h.archs = {"x86"}; break;   // IMAGE_FILE_MACHINE_I386
    default: h.archs = {"other"}; break;
    }
    return h;
}

std::string macho_arch(std::uint32_t cputype) {
    switch (cputype) {
    case 0x01000007u: return "x64";   // CPU_TYPE_X86_64
    case 0x0100000cu: return "arm64"; // CPU_TYPE_ARM64
    case 7u: return "x86";
    case 12u: return "arm";
    default: return "other";
    }
}

// A thin Mach-O at `at`: its magic (64- or 32-bit, either byte order), cputype and filetype.
bool macho_thin(std::span<const std::byte> b, std::size_t at, std::string& arch, bool& library, bool& program) {
    if (at > b.size() || b.size() - at < 16) return false;
    ByteReader r(b);
    r.seek(at);
    const auto m = r.le<std::uint32_t>();
    bool big = false;
    if (m == 0xfeedfacfu || m == 0xfeedfaceu) big = false;
    else if (m == 0xcffaedfeu || m == 0xcefaedfeu) big = true;
    else return false;
    arch = macho_arch(read<std::uint32_t>(r, big));
    r.skip(4); // cpusubtype
    const auto filetype = read<std::uint32_t>(r, big);
    library = filetype == 6 || filetype == 8; // MH_DYLIB, MH_BUNDLE
    program = filetype == 2;                  // MH_EXECUTE
    return true;
}

// WebAssembly: a side module (Emscripten's SIDE_MODULE) has the custom section "dylink.0" first, as the tool
// conventions' DynamicLinking.md has it. A program or any other module has not. The header does not tell 32-bit memory
// from 64-bit, which a browser refuses when it loads the module.
BinaryHeader wasm(std::span<const std::byte> b) {
    BinaryHeader h;
    ByteReader r(b);
    r.skip(4);
    if (r.le<std::uint32_t>() != 1) return h; // the version; a component's differs
    h.format = BinaryFormat::Wasm;
    h.archs = {"wasm32"};
    if (r.remaining() == 0 || r.le<std::uint8_t>() != 0) return h; // a custom section's id
    auto size = [&] { // unsigned LEB128, at most 5 bytes
        std::uint32_t v = 0;
        for (unsigned shift = 0; shift < 35; shift += 7) {
            const auto byte = r.le<std::uint8_t>();
            v |= std::uint32_t{byte & 0x7fu} << shift;
            if (!(byte & 0x80u)) break;
        }
        return v;
    };
    constexpr std::string_view kName = "dylink.0";
    const std::uint32_t section = size();
    if (section > r.remaining() || size() != kName.size()) return h;
    bool same = true;
    for (const char c : kName) same = r.le<std::uint8_t>() == static_cast<std::uint8_t>(c) && same;
    h.library = same;
    return h;
}

} // namespace

BinaryHeader read_binary_header(std::span<const std::byte> b) {
    try {
        if (magic(b, {0x7f, 'E', 'L', 'F'}) && b.size() >= 20) return elf(b);
        if (magic(b, {'M', 'Z'}) && b.size() >= 0x40) return pe(b);
        if (magic(b, {0, 'a', 's', 'm'})) return wasm(b);
        if (magic(b, {0xca, 0xfe, 0xba, 0xbe}) && b.size() >= 8) {
            // A universal file: big-endian fat_header, then nfat_arch fat_arch records of 20 bytes. (Java class files
            // share the magic; their "count" is a version far above any real number of architectures.)
            ByteReader r(b);
            r.skip(4);
            const auto n = r.be<std::uint32_t>();
            if (n == 0 || n > 16) return {};
            BinaryHeader h;
            h.format = BinaryFormat::MachO;
            h.library = true;
            h.program = true;
            for (std::uint32_t i = 0; i < n; ++i) {
                r.skip(8); // cputype, cpusubtype: the slice's own header says them again
                const auto offset = r.be<std::uint32_t>();
                r.skip(8); // size, align
                std::string arch;
                bool library = false, program = false;
                if (!macho_thin(b, offset, arch, library, program)) return {};
                h.archs.push_back(arch);
                h.library = h.library && library;
                h.program = h.program && program;
            }
            return h;
        }
        std::string arch;
        bool library = false, program = false;
        if (macho_thin(b, 0, arch, library, program)) {
            BinaryHeader h;
            h.format = BinaryFormat::MachO;
            h.archs = {arch};
            h.library = library;
            h.program = program;
            return h;
        }
    } catch (const std::out_of_range&) {
    }
    return {};
}

namespace {
bool fits_platform(const BinaryHeader& h, std::string_view platform) {
    const std::size_t dash = platform.find('-');
    if (dash == std::string_view::npos) return false;
    const std::string_view os = platform.substr(0, dash), arch = platform.substr(dash + 1);
    const BinaryFormat want = os == "linux" ? BinaryFormat::Elf
                              : os == "windows" ? BinaryFormat::Pe
                              : os == "macos" ? BinaryFormat::MachO
                              : os == "web"   ? BinaryFormat::Wasm
                                              : BinaryFormat::Unknown;
    return want != BinaryFormat::Unknown && h.format == want &&
           std::find(h.archs.begin(), h.archs.end(), arch) != h.archs.end();
}
} // namespace

bool binary_fits_platform(const BinaryHeader& h, std::string_view platform) { return h.library && fits_platform(h, platform); }

bool program_fits_platform(const BinaryHeader& h, std::string_view platform) { return h.program && fits_platform(h, platform); }

std::string_view plugin_extension(std::string_view platform) {
    if (platform.starts_with("linux-")) return ".so";
    if (platform.starts_with("windows-")) return ".dll";
    if (platform.starts_with("macos-")) return ".dylib";
    if (platform.starts_with("web-")) return ".wasm";
    return {};
}

bool is_plugin_extension(std::string_view ext) {
    return ext == ".so" || ext == ".dll" || ext == ".dylib" || ext == ".wasm";
}

} // namespace hailstone
