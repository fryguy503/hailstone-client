// Not part of the client: a pipeline of every shader in the library, in each way the renderers specialise it.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "metal_shaders.h"

using hailstone::render::metal::shaders;

static MTLVertexFormat format_of(MTLDataType type) {
    switch (type) {
    case MTLDataTypeFloat: return MTLVertexFormatFloat;
    case MTLDataTypeFloat2: return MTLVertexFormatFloat2;
    case MTLDataTypeFloat3: return MTLVertexFormatFloat3;
    case MTLDataTypeFloat4: return MTLVertexFormatFloat4;
    case MTLDataTypeUInt: return MTLVertexFormatUInt;
    case MTLDataTypeUInt2: return MTLVertexFormatUInt2;
    case MTLDataTypeUInt3: return MTLVertexFormatUInt3;
    case MTLDataTypeUInt4: return MTLVertexFormatUInt4;
    case MTLDataTypeInt: return MTLVertexFormatInt;
    case MTLDataTypeInt4: return MTLVertexFormatInt4;
    default: return MTLVertexFormatInvalid;
    }
}

// The pixel shader's targets, as its Metal source declares them: Metal wants a target's components all written.
static std::vector<MTLPixelFormat> targets_of(const std::string& dir, const std::string& name) {
    std::ifstream file(dir + "/" + name + ".metal");
    std::vector<MTLPixelFormat> out;
    bool in = false;
    for (std::string line; std::getline(file, line);) {
        if (line.starts_with("struct " + name + "_out")) in = true;
        else if (in && line.starts_with("}")) break;
        const auto at = line.find("[[color(");
        if (!in || at == std::string::npos) continue;
        const std::size_t slot = static_cast<std::size_t>(line[at + 8] - '0');
        if (out.size() <= slot) out.resize(slot + 1, MTLPixelFormatInvalid);
        const std::string type = line.substr(line.find_first_not_of(' '), line.find(' ', line.find_first_not_of(' ')) - line.find_first_not_of(' '));
        const char n = type.back();
        const bool whole = type.starts_with("uint");
        out[slot] = n == '4' || n == '3' ? (whole ? MTLPixelFormatRGBA32Uint : MTLPixelFormatRGBA16Float)
                  : n == '2' ? (whole ? MTLPixelFormatRG32Uint : MTLPixelFormatRG16Float)
                             : (whole ? MTLPixelFormatR32Uint : MTLPixelFormatR16Float);
        if (n == '3') out[slot] = MTLPixelFormatRG11B10Float;
    }
    if (name.starts_with("hs_motion_")) out = {MTLPixelFormatRGBA16Float, MTLPixelFormatRGBA16Float, MTLPixelFormatR8Unorm};
    return out;
}

int main(int, char** argv) {
    @autoreleasepool {
        id<MTLDevice> gpu = MTLCreateSystemDefaultDevice();
        NSError* error = nil;
        id<MTLLibrary> library = [gpu newLibraryWithURL:[NSURL fileURLWithPath:@(argv[1])] error:&error];
        if (!library) { std::printf("sweep: no library: %s\n", error.localizedDescription.UTF8String); return 1; }
        std::set<std::string> names;
        for (NSString* n in library.functionNames) names.insert(n.UTF8String);
        std::map<std::string, std::uint32_t> ints;
        for (const auto& s : shaders) ints[s.name] = s.ints;
        const std::map<std::string, std::string> pairs{
            {"actor_preview", "actor"}, {"actor_silhouette", "actor"}, {"actor_solid", "actor"}, {"object_solid", "object"},
            {"tile_object", "object"}, {"tile_zone", "zone"}, {"tile_zone_light", "zone"}, {"zone_light", "zone"},
            {"zone_depth", "zone"}, {"dynamic_mirror", "object_mirror"}, {"motion_actor_silhouette", "motion_actor"}};
        int made = 0, bad = 0, kept = 0;
        id<MTLBinaryArchive> archive = [gpu newBinaryArchiveWithDescriptor:[MTLBinaryArchiveDescriptor new] error:&error];
        const auto keep = [&](MTLRenderPipelineDescriptor* d, const std::string& what) {
            NSError* why = nil;
            if ([archive addRenderPipelineFunctionsWithDescriptor:d error:&why]) ++kept;
            else std::printf("archive refused %s: %s\n", what.c_str(), why.localizedDescription.UTF8String);
        };
        std::set<std::string> vertices_used;
        const auto fail = [&](const std::string& what, NSError* e) {
            ++bad;
            std::printf("sweep FAILED %s: %s\n", what.c_str(), e ? e.localizedDescription.UTF8String : "no reason");
        };
        for (const auto& name : names) {
            id<MTLFunction> plain = [library newFunctionWithName:@(name.c_str())];
            if (name.ends_with("_vert") || name.ends_with("_vert_flip")) continue;
            if (!name.ends_with("_frag")) {
                if (plain && [gpu newComputePipelineStateWithFunction:plain error:&error]) ++made;
                else fail(name, error);
                continue;
            }
            const std::string base = name.substr(3, name.size() - 8);
            std::string vertex = pairs.contains(base) ? pairs.at(base) : base;
            if (!names.contains("hs_" + vertex + "_vert") && vertex.starts_with("motion_")) vertex.erase(0, 7);
            if (!names.contains("hs_" + vertex + "_vert")) vertex = "post";
            std::vector<std::string> stages{"hs_" + vertex + "_vert", "hs_" + vertex + "_vert_flip"};
            if (names.contains("hs_" + vertex + "_layer_vert")) stages.push_back("hs_" + vertex + "_layer_vert");
            const auto targets = targets_of(argv[2], name);
            struct Variant { std::int32_t samples; int bools; std::int32_t rings; };
            std::vector<Variant> variants{{1, 0, 0}};
            if (plain.functionConstantsDictionary.count || !plain)
                for (std::int32_t samples : {1, 4})
                    for (std::int32_t rings : {0, 4})
                        for (int on : {0, 1, 4, 5, 8, 12, 16, 17, 32, 33}) variants.push_back({samples, on, rings});
            for (const auto& v : variants) {
                auto values = [MTLFunctionConstantValues new];
                for (NSUInteger id = 0; id < 6; ++id)
                    if (ints[name] >> id & 1u) {
                        const std::int32_t word = id == 1 ? v.samples : v.rings;
                        [values setConstantValue:&word type:MTLDataTypeInt atIndex:id];
                    } else {
                        const bool on = v.bools >> id & 1;
                        [values setConstantValue:&on type:MTLDataTypeBool atIndex:id];
                    }
                const std::string label = name + " samples " + std::to_string(v.samples) + " bools " + std::to_string(v.bools) +
                                          " rings " + std::to_string(v.rings);
                error = nil;
                id<MTLFunction> fragment = [library newFunctionWithName:@(name.c_str()) constantValues:values error:&error];
                if (!fragment) { fail(label, error); continue; }
                for (const auto& stage : stages) {
                    if (&v != &variants.front() && &stage != &stages.front()) continue;
                    vertices_used.insert(stage);
                    auto desc = [MTLRenderPipelineDescriptor new];
                    desc.vertexFunction = [library newFunctionWithName:@(stage.c_str())];
                    desc.fragmentFunction = fragment;
                    desc.rasterSampleCount = static_cast<NSUInteger>(v.samples);
                    desc.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
                    for (NSUInteger i = 0; i < targets.size(); ++i) desc.colorAttachments[i].pixelFormat = targets[i];
                    desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
                    auto layout = [MTLVertexDescriptor vertexDescriptor];
                    for (MTLVertexAttribute* a in desc.vertexFunction.vertexAttributes) {
                        if (!a.active) continue;
                        layout.attributes[a.attributeIndex].format = format_of(a.attributeType);
                        layout.attributes[a.attributeIndex].bufferIndex = 30;
                        layout.attributes[a.attributeIndex].offset = 0;
                        layout.layouts[30].stride = 64;
                    }
                    desc.vertexDescriptor = layout;
                    error = nil;
                    id<MTLRenderPipelineState> state = nil;
                    @try { state = [gpu newRenderPipelineStateWithDescriptor:desc error:&error]; }
                    @catch (NSException* e) { std::printf("sweep exception: %s\n", e.reason.UTF8String); }
                    if (state) { ++made; if (v.bools == 0 || v.samples == 4) keep(desc, label); }
                    else fail(label + " with " + stage, error);
                    if (state && &v == &variants.front()) { // the same vertices into a depth image alone
                        for (NSUInteger samples : {1, 4}) {
                            MTLRenderPipelineDescriptor* d = [desc copy];
                            for (NSUInteger i = 0; i < targets.size(); ++i) d.colorAttachments[i].pixelFormat = MTLPixelFormatInvalid;
                            d.fragmentFunction = nil; d.rasterSampleCount = samples;
                            if ([gpu newRenderPipelineStateWithDescriptor:d error:&error]) keep(d, stage + " alone");
                        }
                    }
                }
            }
        }
        for (const auto& name : names)
            if (name.ends_with("_vert") && !vertices_used.contains(name)) std::printf("sweep: %s was not used\n", name.c_str());
        error = nil;
        const bool saved = [archive serializeToURL:[NSURL fileURLWithPath:@(argv[3])] error:&error];
        std::printf("archive: %d pipelines kept, saved %d %s\n", kept, saved, error ? error.localizedDescription.UTF8String : "");
        // What the second run of the client did up to metal-perf-3: read the file, add to it, write it again.
        auto from_file = [MTLBinaryArchiveDescriptor new];
        from_file.url = [NSURL fileURLWithPath:@(argv[3])];
        for (const bool alone : {false, true}) {
            error = nil;
            id<MTLBinaryArchive> read = [gpu newBinaryArchiveWithDescriptor:from_file error:&error];
            if (!read) { std::printf("again: not read: %s\n", error.localizedDescription.UTF8String); break; }
            auto d = [MTLRenderPipelineDescriptor new];
            d.vertexFunction = [library newFunctionWithName:@"hs_post_vert"];
            if (!alone) d.fragmentFunction = nil;
            d.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
            d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
            d.rasterSampleCount = alone ? 2 : 1;
            const bool added = [read addRenderPipelineFunctionsWithDescriptor:d error:&error];
            const bool again = [read serializeToURL:[NSURL fileURLWithPath:[@(argv[3]) stringByAppendingString:@".again"]] error:&error];
            std::printf("again: added %d, saved %d %s\n", added, again, error ? error.localizedDescription.UTF8String : "");
        }
        std::printf("sweep: %d made, %d failed, of %zu functions\n", made, bad, names.size());
        std::fflush(stdout);
        return bad != 0;
    }
}
