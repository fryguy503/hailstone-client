// Build-time only. The client uses the resulting metallib and the resource
// indices reported by the compiler that made it. No compiler runs in a frame.
#include <spirv_msl.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/byte_io.h"

namespace {

using namespace spirv_cross;
using Word = std::uint32_t;
using Words = std::vector<Word>;
constexpr Word kTextures = 16384, kPush = 18, kSizes = 19;
// Only the runtime texture array goes into an argument buffer. Move it
// into a private SPIR-V set during translation, so buffers in the same
// source set still use direct bindings (including their length table).
constexpr Word kArraySet = 7;

std::string read(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error(std::string("cannot open ") + path);
    return {std::istreambuf_iterator<char>(f), {}};
}

void write(const std::filesystem::path& path, const std::string& text) {
    std::ifstream old(path, std::ios::binary);
    if (old && std::string(std::istreambuf_iterator<char>(old), {}) == text) return;
    old.close();
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path, std::ios::binary);
    out << text;
    out.close();
}

Words spirv(const char* path) {
    const auto bytes = read(path);
    hailstone::ByteReader reader(bytes.data(), bytes.size());
    Words words;
    while (!reader.empty()) words.push_back(reader.le<Word>());
    return words;
}

// ImGui ships its shaders inside its Vulkan backend. Extract just the two
// arrays the backend passes to vkCreateShaderModule, including local patches.
Words imgui(const std::string& text, const std::string& stage) {
    const auto name = text.find("__glsl_shader_" + stage + "_spv[]");
    const auto start = text.find('{', name);
    const auto end = text.find("};", start);
    if (end == std::string::npos) throw std::runtime_error("missing ImGui shader array");
    Words words;
    const char* p = text.data() + start + 1;
    const char* last = text.data() + end;
    while (p < last) {
        if (*p == ',' || *p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') {
            ++p;
            continue;
        }
        if (last - p < 3 || p[0] != '0' || p[1] != 'x') throw std::runtime_error("invalid ImGui shader array");
        Word value;
        const auto result = std::from_chars(p + 2, last, value, 16);
        if (result.ec != std::errc{}) throw std::runtime_error("invalid ImGui shader word");
        words.push_back(value);
        p = result.ptr;
    }
    return words;
}

std::uint64_t fnv1a(const Words& code) {
    std::uint64_t hash = 14695981039346656037ull;
    for (Word word : code)
        for (unsigned shift = 0; shift < 32; shift += 8)
            hash = (hash ^ ((word >> shift) & 0xffu)) * 1099511628211ull;
    return hash;
}

struct Binding {
    Word id, set, binding, count;
    bool argument, buffer, sampler, combined;
};

using Metadata = std::pair<std::string, std::string>; // descriptor table and shader record

// `code` into Metal's language, recorded under the hash of `installed`: the module the renderer creates the shader
// from. The two differ where the library takes a 16-bit build. Its source goes into `library`, the hash of them all.
Metadata translate(const std::filesystem::path& dir, const std::string& name, const Words& code, const Words& installed,
                   bool flip, std::uint64_t& library) {
    CompilerMSL msl(code);
    const auto stage = msl.get_execution_model();
    const auto entry = name + (flip ? "_flip" : "");
    msl.rename_entry_point("main", entry, stage);
    // Different stages reuse GLSL names and specialization IDs. Keep the
    // Metal symbols unique in the library and the Vulkan IDs unchanged.
    Word ints = 0;
    for (const auto& spec : msl.get_specialization_constants()) {
        msl.set_name(spec.id, entry + "_constant_" + std::to_string(spec.constant_id));
        const auto type = msl.get_type(msl.get_constant(spec.id).constant_type).basetype;
        if (stage != spv::ExecutionModelFragment || spec.constant_id >= 32 ||
            (type != SPIRType::Boolean && type != SPIRType::Int))
            throw std::runtime_error("unsupported specialization constant");
        if (type == SPIRType::Int) ints |= Word{1} << spec.constant_id;
    }
    auto common = msl.get_common_options();
    common.vertex.flip_vert_y = flip;
    msl.set_common_options(common);
    auto active = msl.get_active_interface_variables();
    const auto resources = msl.get_shader_resources(active);
    msl.set_enabled_interface_variables(std::move(active));
    if (!resources.subpass_inputs.empty() || !resources.acceleration_structures.empty())
        throw std::runtime_error("unsupported Metal descriptor");

    CompilerMSL::Options options;
    options.set_msl_version(3, 1);
    options.buffer_size_buffer_index = kSizes;
    // Vulkan lets a pixel shader write two numbers into an image of four, as the scene's shaders do with their motion.
    // An Apple GPU refuses to make such a pipeline: what the shader leaves out is filled up.
    options.pad_fragment_output_components = true;
    std::vector<Binding> bindings;
    const auto add = [&](const auto& list, bool buffer, bool sampler, bool combined) {
        for (const auto& res : list) {
            const auto& type = msl.get_type(res.type_id);
            const Word set = msl.get_decoration(res.id, spv::DecorationDescriptorSet);
            const Word binding = msl.get_decoration(res.id, spv::DecorationBinding);
            if (set >= kArraySet || type.array.size() > 1 || (!type.array.empty() && !type.array_size_literal[0]))
                throw std::runtime_error("unsupported Metal descriptor layout");
            const Word count = type.array.empty() ? 1u : type.array[0];
            if (!count) {
                if (set != 0 || !combined || options.argument_buffers)
                    throw std::runtime_error("expected a single runtime sampler array in set 0");
                options.argument_buffers = true;
                options.argument_buffers_tier = CompilerMSL::Options::ArgumentBuffersTier::Tier2;
                for (Word i = 0; i < kArraySet; ++i) msl.add_discrete_descriptor_set(i);
                msl.set_argument_buffer_device_address_space(kArraySet, true);
                msl.set_decoration(res.id, spv::DecorationDescriptorSet, kArraySet);
                MSLResourceBinding array{};
                array.stage = stage;
                array.desc_set = kArraySet;
                array.binding = kArgumentBufferBinding;
                array.msl_buffer = 0;
                msl.add_msl_resource_binding(array);
                array.binding = binding;
                array.count = kTextures;
                array.msl_texture = 0;
                array.msl_sampler = kTextures;
                msl.add_msl_resource_binding(array);
            }
            bindings.push_back({res.id, set, binding, count ? count : kTextures, !count, buffer, sampler, combined});
        }
    };
    add(resources.uniform_buffers, true, false, false);
    add(resources.storage_buffers, true, false, false);
    add(resources.separate_images, false, false, false);
    add(resources.storage_images, false, false, false);
    add(resources.separate_samplers, false, true, false);
    add(resources.sampled_images, false, false, true);

    MSLResourceBinding push{};
    push.stage = stage;
    push.desc_set = kPushConstDescSet;
    push.binding = kPushConstBinding;
    push.msl_buffer = kPush;
    msl.add_msl_resource_binding(push);
    msl.set_msl_options(options);
    const std::string source = msl.compile();
    if (msl.needs_swizzle_buffer() || msl.needs_view_mask_buffer() || msl.needs_dispatch_base_buffer() ||
        msl.needs_output_buffer() || msl.needs_patch_output_buffer() || msl.needs_input_threadgroup_mem())
        throw std::runtime_error("unhandled auxiliary Metal resource");
    // The rule the padding above keeps, seen in what comes out: only an Apple GPU's own compiler would say otherwise.
    for (auto at = source.find("[[color("); at != std::string::npos; at = source.find("[[color(", at + 1)) {
        const auto from = source.find_first_not_of(' ', source.rfind('\n', at) + 1);
        if (source[source.find(' ', from) - 1] != '4')
            throw std::runtime_error("a pixel shader's output has fewer than four components");
    }
    write(dir / (entry + ".metal"), source);
    for (const char c : source) library = (library ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    std::array<Word, 3> size{1, 1, 1};
    if (stage == spv::ExecutionModelGLCompute) {
        for (Word i = 0; i < 3; ++i) {
            size[i] = msl.get_execution_mode_argument(spv::ExecutionModeLocalSize, i);
            if (!size[i]) throw std::runtime_error("missing compute threadgroup size");
        }
    }
    std::ostringstream out;
    out << "    {" << fnv1a(installed) << "ull, \"" << name << "\", " << (&code != &installed ? "true" : "false") << ", " << size[0] << ", " << size[1] << ", " << size[2]
        << ", " << (msl.is_msl_resource_binding_used(stage, kPushConstDescSet, kPushConstBinding) ? kPush : UINT32_MAX)
        << "u, " << (msl.needs_buffer_size_buffer() ? kSizes : UINT32_MAX) << "u, " << ints << "u, ";
    if (bindings.empty()) out << "{}";
    else out << name << "_bindings";
    out << "},\n";
    std::ostringstream table;
    if (!bindings.empty()) table << "inline constexpr ShaderBinding " << name << "_bindings[]{\n";
    for (const auto& b : bindings) {
        const auto index = msl.get_automatic_msl_resource_binding(b.id);
        const auto sampler = msl.get_automatic_msl_resource_binding_secondary(b.id);
        if (b.argument) {
            if (index != 0 || sampler != kTextures) throw std::runtime_error("unexpected argument buffer layout");
        } else {
            const Word limit = b.buffer ? kPush : b.sampler ? 16u : 128u;
            if (index >= limit || b.count > limit - index ||
                (b.combined && (sampler >= 16 || b.count > 16 - sampler)) ||
                (!b.combined && sampler != UINT32_MAX))
                throw std::runtime_error("Metal resource index exceeds stage limit or needs an auxiliary binding");
        }
        table << "    {" << b.set << ", " << b.binding << ", " << index << ", " << sampler << "u, " << b.count
              << ", " << (b.argument ? "true" : "false") << "},\n";
    }
    if (!bindings.empty()) table << "};\n";
    return {table.str(), out.str()};
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::cerr << "usage: hailstone_msl OUTPUT_DIR IMGUI_BACKEND HALF_DIR SHADER.spv ...\n"
                     "A shader with a file of its name in HALF_DIR is translated from that one.\n";
        return 1;
    }
    std::string name;
    try {
        const std::filesystem::path dir(argv[1]);
        std::filesystem::create_directories(dir);
        std::ostringstream header, records;
        header << R"(#pragma once
#include <cstdint>
#include <span>
namespace hailstone::render::metal {
struct ShaderBinding {
    std::uint32_t set, binding, index, sampler, count;
    bool argument;
};
struct ShaderInfo {
    std::uint64_t hash;
    const char* name;
    bool half; // translated from its 16-bit build
    std::uint32_t x, y, z, push, sizes;
    std::uint32_t ints; // its specialization constants that are ints, a bit for each constant_id; the rest are bools
    std::span<const ShaderBinding> bindings;
};
)";
        std::map<std::uint64_t, Words> seen;
        std::uint64_t library = 14695981039346656037ull;
        const auto backend = read(argv[2]);
        const std::filesystem::path halves(argv[3]);
        for (int i = 1; i < argc; ++i) {
            if (i == 3) continue;
            const bool ui = i < 3;
            const std::string stage = i == 1 ? "vert" : "frag";
            name = ui ? "imgui." + stage : argv[i];
            name.erase(0, name.find_last_of("/\\") + 1);
            if (name.ends_with(".spv")) name.resize(name.size() - 4);
            const bool vertex = name.ends_with(".vert");
            std::replace(name.begin(), name.end(), '.', '_');
            name = "hs_" + name;
            auto code = ui ? imgui(backend, stage) : spirv(argv[i]);
            if (code.size() < 5 || code[0] != 0x07230203) throw std::runtime_error("invalid SPIR-V header");
            const auto small = halves / std::filesystem::path(argv[i]).filename();
            Words half;
            if (!ui && std::filesystem::exists(small)) half = spirv(small.string().c_str());
            const Words& source = half.empty() ? code : half;
            const auto data = translate(dir, name, source, code, false, library);
            if (vertex && data != translate(dir, name, source, code, true, library))
                throw std::runtime_error("flipping the viewport changed the resource layout");
            const auto hash = fnv1a(code);
            if (auto found = seen.find(hash); found != seen.end()) {
                if (found->second != code) throw std::runtime_error("SPIR-V hash collision");
                continue;
            }
            seen.emplace(hash, std::move(code));
            header << data.first;
            records << data.second;
        }
        header << "// Changes with the Metal source of any of them, also where the SPIR-V behind it (their hashes) did not.\n"
                  "inline constexpr std::uint64_t library_hash = " << library << "ull;\n"
               << "inline constexpr ShaderInfo shaders[]{\n" << records.str() << R"(};
inline const ShaderInfo* find_shader(std::uint64_t hash) {
    for (const auto& shader : shaders)
        if (shader.hash == hash) return &shader;
    return nullptr;
}
} // namespace hailstone::render::metal
)";
        write(dir / "metal_shaders.h", header.str());
    } catch (const std::exception& error) {
        std::cerr << name << ": " << error.what() << '\n';
        return 1;
    }
    return 0;
}
