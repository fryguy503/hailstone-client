// Standalone cost probe for tile based frame structures. No game data.
#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
#include <mach/mach_time.h>

static NSString* const kSource = @R"(
#include <metal_stdlib>
using namespace metal;
struct V { packed_float3 p; packed_float4 pad[2]; packed_float2 uv; float extra; };
struct U { float4x4 vp; float time; float shade; };
struct IO { float4 pos [[position]]; float2 uv; float4 a; float3 w; float2 uv2; float4 c; float4 c2; float3 n; float f; float3 pt; float3 rest; float4 tan; };
static IO make(uint id, device const V* v, constant U& u) {
  IO o; float3 p = v[id].p; p.z += 0.002 * sin(u.time + p.x * 40.0);
  o.pos = u.vp * float4(p, 1); o.uv = v[id].uv; o.a = v[id].pad[0]; o.w = p; o.uv2 = o.uv * 3; o.c = v[id].pad[1]; o.c2 = o.c.wzyx;
  o.n = normalize(float3(cos(p.x * 40.0), sin(p.y * 40.0), 1)); o.f = exp(-length(p)); o.pt = p.zxy; o.rest = v[id].p; o.tan = float4(o.n.yzx, 1);
  return o; }
vertex IO vs(uint id [[vertex_id]], device const V* v [[buffer(0)]], constant U& u [[buffer(1)]]) { return make(id, v, u); }
vertex IO vs_tex(uint id [[vertex_id]], device const V* v [[buffer(0)]], constant U& u [[buffer(1)]], depth2d<float> s [[texture(1)]]) {
  IO o = make(id, v, u); constexpr sampler sm(filter::linear); o.f += s.sample(sm, o.uv, level(0)); return o; }
static float4 at(uint id, device const V* v, constant U& u) { float3 p = v[id].p; p.z += 0.002 * sin(u.time + p.x * 40.0); return u.vp * float4(p, 1); }
vertex float4 vs_depth(uint id [[vertex_id]], device const V* v [[buffer(0)]], constant U& u [[buffer(1)]]) { return at(id, v, u); }
static float4 shade(IO i, texture2d<float> t, depth2d<float> s) {
  constexpr sampler r(filter::linear, mip_filter::linear, address::repeat, max_anisotropy(4)); constexpr sampler c(filter::linear, compare_func::less);
  float4 a = t.sample(r, i.uv * 20), b = t.sample(r, i.uv2 * 7), d = t.sample(r, i.uv * 3.1);
  float sh = 0; for (int k = 0; k < 8; ++k) sh += s.sample_compare(c, i.uv + float2(k & 3, k >> 2) * 0.0004, 0.4 + i.f * 0.01);
  float3 n = normalize(i.n * 0.6 + a.xyz * 0.2 + i.tan.xyz * 0.2); float3 l = 0;
  for (int k = 0; k < 6; ++k) { float3 to = float3(sin(k * 1.3), cos(k * 2.1), 0.6) - i.w; float q = dot(to, to); l += max(0.0f, dot(n, to * rsqrt(q))) / (1 + q) * pow(max(0.0f, n.z), 8.0f + k); }
  return float4((a.rgb + b.rgb * i.c.rgb + d.rgb * i.c2.rgb) * (l + sh * 0.12) + i.pt * 0.01 + i.rest * 0.01 + i.a.rgb * 0.01, 1); }
fragment float4 fs(IO i [[stage_in]], texture2d<float> t [[texture(0)]], depth2d<float> s [[texture(1)]]) { return shade(i, t, s); }
struct M { float4 c [[color(0)]]; uint mask [[sample_mask]]; };
fragment M fs_mask(IO i [[stage_in]], texture2d<float> t [[texture(0)]], depth2d<float> s [[texture(1)]]) {
  if (i.uv.x < -5) discard_fragment(); return {shade(i, t, s), i.uv.y < -5 ? 1u : 0xffffffffu}; }
struct IN { float4 pos [[position]]; float2 uv; float3 w; half4 n; };
vertex IN vs_thin(uint id [[vertex_id]], device const V* v [[buffer(0)]], constant U& u [[buffer(1)]]) {
  IO a = make(id, v, u); return {a.pos, a.uv, a.w, half4(half3(a.n), half(a.f))}; }
fragment float4 fs_thin(IN i [[stage_in]], texture2d<float> t [[texture(0)]], depth2d<float> s [[texture(1)]]) {
  IO o; o.pos = i.pos; o.uv = i.uv; o.w = i.w; o.n = float3(i.n.xyz); o.f = i.n.w; o.a = float4(i.uv, i.uv); o.uv2 = i.uv * 3; o.c = o.a; o.c2 = o.a.wzyx; o.pt = i.w.zxy; o.rest = i.w; o.tan = float4(o.n.yzx, 1);
  return shade(o, t, s); }
struct DO { float4 pos [[position]]; float2 uv; };
vertex DO vs_cut(uint id [[vertex_id]], device const V* v [[buffer(0)]], constant U& u [[buffer(1)]]) { return {at(id, v, u), v[id].uv}; }
fragment void fs_cut(DO i [[stage_in]], texture2d<float> t [[texture(0)]]) { constexpr sampler r(filter::linear); if (i.uv.x < -5 && t.sample(r, i.uv).a < 0.5) discard_fragment(); }
struct LO { float4 pos [[position]]; uint layer [[render_target_array_index]]; };
vertex LO vs_layer(uint id [[vertex_id]], device const V* v [[buffer(0)]], constant U& u [[buffer(1)]], constant uint& layer [[buffer(2)]]) {
  float3 p = v[id].p; p.z += 0.002 * sin(u.time + p.x * 40.0); return {u.vp * float4(p, 1), layer}; }
struct Q { float4 pos [[position]]; float2 uv; };
vertex Q full(uint id [[vertex_id]]) { float2 p = float2((id << 1) & 2, id & 2); return {float4(p * 2 - 1, 0.5, 1), float2(p.x, 1 - p.y)}; }
vertex Q part(uint id [[vertex_id]], uint inst [[instance_id]]) { float2 p = float2(id & 1, id >> 1); float2 at = fract(float2(inst * 0.618, inst * 0.387)) * 1.6 - 0.8; return {float4(at + (p - 0.5) * 0.2, 0.3, 1), p}; }
fragment float4 soft(Q i [[stage_in]], depth2d<float> d [[texture(0)]]) { float z = d.read(uint2(i.pos.xy)); return float4(0.4, 0.3, 0.1, 0.1) * saturate(z * 4) ; }
fragment float4 post(Q i [[stage_in]], texture2d<float> t [[texture(0)]]) { return t.read(uint2(i.pos.xy)); }
kernel void touch(device float* b [[buffer(0)]], uint id [[thread_position_in_grid]]) { b[id] = id; }
)";

struct U { float vp[16]; float time, shade; float pad[2]; };
struct Cfg { const char* name; int samples; bool prepass; int split; int vertex_hazard; int frames; bool blend; int msaa_store; int frag; int cubes; int suncut; };

static double now() { static mach_timebase_info_data_t i; if (!i.denom) mach_timebase_info(&i); return double(mach_absolute_time()) * i.numer / i.denom * 1e-6; }

int main() { @autoreleasepool {
  id<MTLDevice> gpu = MTLCreateSystemDefaultDevice();
  if (!gpu) { puts("no device"); return 0; }
  printf("device %s tier %d rw %d budget %llu MiB unified %d\n", gpu.name.UTF8String, int(gpu.argumentBuffersSupport), int(gpu.readWriteTextureSupport), gpu.recommendedMaxWorkingSetSize >> 20, gpu.hasUnifiedMemory);
  for (int f = 1; f <= 10; ++f) printf("apple%d=%d ", f, [gpu supportsFamily:MTLGPUFamily(MTLGPUFamilyApple1 + f - 1)]);
  printf("mac2=%d common3=%d metal3=%d\n", [gpu supportsFamily:MTLGPUFamilyMac2], [gpu supportsFamily:MTLGPUFamilyCommon3], [gpu supportsFamily:MTLGPUFamilyMetal3]);
  printf("counter sampling: stage %d draw %d blit %d dispatch %d tile %d\n", [gpu supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary], [gpu supportsCounterSampling:MTLCounterSamplingPointAtDrawBoundary], [gpu supportsCounterSampling:MTLCounterSamplingPointAtBlitBoundary], [gpu supportsCounterSampling:MTLCounterSamplingPointAtDispatchBoundary], [gpu supportsCounterSampling:MTLCounterSamplingPointAtTileDispatchBoundary]);
  for (id<MTLCounterSet> s in gpu.counterSets) printf("counter set %s\n", s.name.UTF8String);
  printf("bc %d raster order %d programmable sample %d 32f msaa %d 32f filter %d\n", gpu.supportsBCTextureCompression, gpu.rasterOrderGroupsSupported, gpu.programmableSamplePositionsSupported, gpu.supports32BitMSAA, gpu.supports32BitFloatFiltering);
  NSError* e = nil;
  id<MTLLibrary> lib = [gpu newLibraryWithSource:kSource options:nil error:&e];
  if (!lib) { printf("library: %s\n", e.localizedDescription.UTF8String); return 1; }
  id<MTLCommandQueue> queue = [gpu newCommandQueue];
  const NSUInteger W = 3840, H = 2160;
  // Grids: `layers` sheets of about 330k triangles each, one behind another.
  const int N = 408, layers = 5;
  struct V { float p[3]; float pad[8]; float uv[2]; float extra; };
  static_assert(sizeof(V) == 56);
  std::vector<V> verts; std::vector<uint32_t> idx;
  for (int l = 0; l < layers; ++l) { const auto base = uint32_t(verts.size());
    for (int y = 0; y <= N; ++y) for (int x = 0; x <= N; ++x) { V v{}; float fx = float(x) / N, fy = float(y) / N; v.p[0] = fx * 2.2f - 1.1f; v.p[1] = fy * 2.2f - 1.1f; v.p[2] = 0.1f + 0.15f * l; v.uv[0] = fx; v.uv[1] = fy; for (int k = 0; k < 8; ++k) v.pad[k] = 0.1f * k; verts.push_back(v); }
    for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) { uint32_t a = base + y * (N + 1) + x, b = a + 1, c = a + N + 1, d = c + 1; for (uint32_t i : {a, b, c, b, d, c}) idx.push_back(i); } }
  id<MTLBuffer> vb = [gpu newBufferWithBytes:verts.data() length:verts.size() * sizeof(V) options:MTLResourceStorageModeShared];
  id<MTLBuffer> ib = [gpu newBufferWithBytes:idx.data() length:idx.size() * 4 options:MTLResourceStorageModeShared];
  printf("scene %zu triangles, %zu vertices\n", idx.size() / 3, verts.size());
  auto texture = [&](MTLPixelFormat f, NSUInteger w, NSUInteger h, int s, MTLTextureUsage u, bool memoryless = false) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:h mipmapped:NO];
    if (s > 1) { d.textureType = MTLTextureType2DMultisample; d.sampleCount = s; }
    d.usage = u; d.storageMode = memoryless ? MTLStorageModeMemoryless : MTLStorageModePrivate; return [gpu newTextureWithDescriptor:d]; };
  const MTLTextureUsage RT = MTLTextureUsageRenderTarget, RS = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  id<MTLTexture> albedo = texture(MTLPixelFormatRGBA8Unorm, 1024, 1024, 1, RS), shadow = texture(MTLPixelFormatDepth32Float, 2048, 2048, 1, RS);
  id<MTLTexture> color1 = texture(MTLPixelFormatRGBA16Float, W, H, 1, RS), depth1 = texture(MTLPixelFormatDepth32Float, W, H, 1, RS), copy = texture(MTLPixelFormatDepth32Float, W, H, 1, RS), out = texture(MTLPixelFormatBGRA8Unorm, W, H, 1, RS);
  MTLTextureDescriptor* cd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:512 height:512 mipmapped:NO]; cd.textureType = MTLTextureType2DArray; cd.arrayLength = 48; cd.usage = RS; cd.storageMode = MTLStorageModePrivate;
  id<MTLTexture> cube = [gpu newTextureWithDescriptor:cd];
  auto pso = [&](NSString* v, NSString* f, int samples, MTLPixelFormat cf, bool depth, bool blend, bool layered = false) {
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new]; d.vertexFunction = [lib newFunctionWithName:v]; if (f) d.fragmentFunction = [lib newFunctionWithName:f];
    d.rasterSampleCount = samples; d.colorAttachments[0].pixelFormat = cf; if (depth) d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    if (layered) d.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
    if (blend) { auto c = d.colorAttachments[0]; c.blendingEnabled = YES; c.sourceRGBBlendFactor = MTLBlendFactorOne; c.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha; }
    NSError* err = nil; id<MTLRenderPipelineState> p = [gpu newRenderPipelineStateWithDescriptor:d error:&err]; if (!p) printf("pso %s\n", err.localizedDescription.UTF8String); return p; };
  auto ds = [&](MTLCompareFunction c, bool w) { MTLDepthStencilDescriptor* d = [MTLDepthStencilDescriptor new]; d.depthCompareFunction = c; d.depthWriteEnabled = w; return [gpu newDepthStencilStateWithDescriptor:d]; };
  auto less = ds(MTLCompareFunctionLess, true), equal = ds(MTLCompareFunctionLessEqual, false), always = ds(MTLCompareFunctionAlways, false);
  auto run = [&](const Cfg& c) { @autoreleasepool {
    const int S = c.samples;
    auto zone = pso(c.frag == 2 ? @"vs_thin" : @"vs", c.frag == 1 ? @"fs_mask" : c.frag == 2 ? @"fs_thin" : @"fs", S, MTLPixelFormatRGBA16Float, true, false), zonex = pso(@"vs_tex", @"fs", S, MTLPixelFormatRGBA16Float, true, false);
    auto pre = pso(@"vs_depth", nil, S, MTLPixelFormatRGBA16Float, true, false), sun = pso(c.suncut ? @"vs_cut" : @"vs_depth", c.suncut ? @"fs_cut" : nil, 1, MTLPixelFormatInvalid, true, false);
    auto face = pso(@"vs_depth", nil, 1, MTLPixelFormatInvalid, true, false), layer = pso(@"vs_layer", nil, 1, MTLPixelFormatInvalid, true, false, true);
    const int S2 = c.split == 3 ? 1 : S;
    auto part = pso(@"part", @"soft", S2, MTLPixelFormatRGBA16Float, true, true), post = pso(@"full", @"post", 1, MTLPixelFormatBGRA8Unorm, false, false);
    id<MTLTexture> mc = S > 1 ? texture(MTLPixelFormatRGBA16Float, W, H, S, RT) : color1, md = S > 1 ? texture(MTLPixelFormatDepth32Float, W, H, S, RT) : depth1;
    dispatch_semaphore_t sem = dispatch_semaphore_create(2);
    __block double gpu_ms = 0, last_end = 0, busy = 0; __block int errors = 0;
    const int frames = c.frames; double start = 0;
    const int warm = 6;
    for (int f = 0; f < frames + warm; ++f) { @autoreleasepool {
      dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
      if (f == warm) start = now();
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      U u{}; u.vp[0] = u.vp[5] = 1; u.vp[10] = 1; u.vp[15] = 1; u.time = f * 0.01f;
      // Sun shadow: one layer of geometry a frame, twice.
      for (int k = 0; k < 2; ++k) { MTLRenderPassDescriptor* p = [MTLRenderPassDescriptor new]; p.depthAttachment.texture = shadow; p.depthAttachment.loadAction = k ? MTLLoadActionLoad : MTLLoadActionClear; p.depthAttachment.storeAction = MTLStoreActionStore; p.depthAttachment.clearDepth = 1;
        auto en = [cb renderCommandEncoderWithDescriptor:p]; [en setRenderPipelineState:sun]; if (c.suncut) [en setFragmentTexture:albedo atIndex:0]; [en setDepthStencilState:less]; [en setVertexBuffer:vb offset:0 atIndex:0]; [en setVertexBytes:&u length:sizeof u atIndex:1];
        [en drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:N * N * 6 * 2 indexType:MTLIndexTypeUInt32 indexBuffer:ib indexBufferOffset:0]; [en endEncoding]; }
      // Lamp cubes: 48 faces of 512 with 1.5k triangles each, as 48 encoders or as one layered encoder.
      if (c.cubes == 1) for (uint32_t k = 0; k < 48; ++k) { MTLRenderPassDescriptor* p = [MTLRenderPassDescriptor new]; p.depthAttachment.texture = cube; p.depthAttachment.slice = k; p.depthAttachment.loadAction = MTLLoadActionLoad; p.depthAttachment.storeAction = MTLStoreActionStore;
        auto en = [cb renderCommandEncoderWithDescriptor:p]; [en setRenderPipelineState:face]; [en setDepthStencilState:less]; [en setVertexBuffer:vb offset:0 atIndex:0]; [en setVertexBytes:&u length:sizeof u atIndex:1];
        [en drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:4500 indexType:MTLIndexTypeUInt32 indexBuffer:ib indexBufferOffset:k * 4500 * 4]; [en endEncoding]; }
      if (c.cubes == 2) { MTLRenderPassDescriptor* p = [MTLRenderPassDescriptor new]; p.depthAttachment.texture = cube; p.renderTargetArrayLength = 48; p.depthAttachment.loadAction = MTLLoadActionLoad; p.depthAttachment.storeAction = MTLStoreActionStore;
        auto en = [cb renderCommandEncoderWithDescriptor:p]; [en setRenderPipelineState:layer]; [en setDepthStencilState:less]; [en setVertexBuffer:vb offset:0 atIndex:0]; [en setVertexBytes:&u length:sizeof u atIndex:1];
        for (uint32_t k = 0; k < 48; ++k) { [en setVertexBytes:&k length:4 atIndex:2]; [en drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:4500 indexType:MTLIndexTypeUInt32 indexBuffer:ib indexBufferOffset:k * 4500 * 4]; } [en endEncoding]; }
      auto open = [&](id<MTLTexture> ct, id<MTLTexture> dt, bool load, bool last, bool ms) { MTLRenderPassDescriptor* p = [MTLRenderPassDescriptor new];
        p.colorAttachments[0].texture = ct; p.colorAttachments[0].loadAction = load ? MTLLoadActionLoad : MTLLoadActionClear; p.depthAttachment.texture = dt; p.depthAttachment.loadAction = load ? MTLLoadActionLoad : MTLLoadActionClear; p.depthAttachment.clearDepth = 1;
        const bool store = !last || c.msaa_store; const bool keep = store && !(c.split == 3 && ms);
        if (ms && S > 1) { p.colorAttachments[0].resolveTexture = color1; p.colorAttachments[0].storeAction = keep ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionMultisampleResolve;
          p.depthAttachment.resolveTexture = depth1; p.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0; p.depthAttachment.storeAction = keep ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionMultisampleResolve; }
        else { p.colorAttachments[0].storeAction = MTLStoreActionStore; p.depthAttachment.storeAction = MTLStoreActionStore; }
        return [cb renderCommandEncoderWithDescriptor:p]; };
      auto en = open(mc, md, false, c.split == 0, true);
      [en setVertexBuffer:vb offset:0 atIndex:0]; [en setVertexBytes:&u length:sizeof u atIndex:1]; [en setFragmentTexture:albedo atIndex:0]; [en setFragmentTexture:shadow atIndex:1];
      if (c.prepass) { [en setRenderPipelineState:pre]; [en setDepthStencilState:less]; [en drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:idx.size() indexType:MTLIndexTypeUInt32 indexBuffer:ib indexBufferOffset:0]; }
      [en setRenderPipelineState:zone]; [en setDepthStencilState:c.prepass ? equal : less];
      // Back to front, so nothing but hidden surface removal (or the pre-pass) saves the overdraw.
      for (int l = layers - 1; l >= 0; --l) [en drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:N * N * 6 indexType:MTLIndexTypeUInt32 indexBuffer:ib indexBufferOffset:NSUInteger(l) * N * N * 6 * 4];
      if (c.vertex_hazard == 1) { [en setRenderPipelineState:zonex]; [en setVertexTexture:shadow atIndex:1]; [en drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:600 indexType:MTLIndexTypeUInt32 indexBuffer:ib indexBufferOffset:0]; }
      if (c.split) { [en endEncoding];
        if (c.split == 1 || c.split == 3) { auto b = [cb blitCommandEncoder]; [b copyFromTexture:depth1 toTexture:copy]; [b endEncoding]; }
        en = c.split == 3 ? open(color1, copy, true, true, false) : open(mc, md, true, true, true);
        if (c.split == 3) { } }
      if (c.blend) { [en setRenderPipelineState:part]; [en setDepthStencilState:always]; [en setFragmentTexture:c.split ? (c.split == 3 ? depth1 : copy) : albedo atIndex:0]; if (c.split) [en drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:200]; }
      [en endEncoding];
      { MTLRenderPassDescriptor* p = [MTLRenderPassDescriptor new]; p.colorAttachments[0].texture = out; p.colorAttachments[0].loadAction = MTLLoadActionDontCare; p.colorAttachments[0].storeAction = MTLStoreActionStore; auto q = [cb renderCommandEncoderWithDescriptor:p]; [q setRenderPipelineState:post]; [q setFragmentTexture:color1 atIndex:0]; [q drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [q endEncoding]; }
      const bool counted = f >= warm;
      [cb addCompletedHandler:^(id<MTLCommandBuffer> d) { if (d.error) { if (!errors++) printf("error %s\n", d.error.localizedDescription.UTF8String); }
        if (counted) { const double a = d.GPUStartTime * 1e3, b = d.GPUEndTime * 1e3; gpu_ms += b - a; busy += b - std::max(a, last_end); } last_end = d.GPUEndTime * 1e3; dispatch_semaphore_signal(sem); }];
      [cb commit]; } }
    dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER); dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
    const double wall = now() - start; dispatch_semaphore_signal(sem); dispatch_semaphore_signal(sem);
    printf("%-46s wall %7.2f ms/frame  busy %7.2f  start-to-end %7.2f%s\n", c.name, wall / frames, busy / frames, gpu_ms / frames, errors ? "  ERRORS" : ""); fflush(stdout); } };
  const int F = 40;
  const std::vector<Cfg> cases = {
    {"4x to 1x, solid fragments", 4, false, 3, 0, F, true, 0, 0, 0, 0},
    {"4x to 1x, discard and sample mask", 4, false, 3, 0, F, true, 0, 1, 0, 0},
    {"4x to 1x, discard and mask, prepass", 4, true, 3, 0, F, true, 0, 1, 0, 0},
    {"1x, solid fragments", 1, false, 1, 0, F, true, 0, 0, 0, 0},
    {"1x, discard and sample mask", 1, false, 1, 0, F, true, 0, 1, 0, 0},
    {"1x, narrow vertex outputs", 1, false, 1, 0, F, true, 0, 2, 0, 0},
    {"1x, 48 cube encoders", 1, false, 1, 0, F, true, 0, 0, 1, 0},
    {"1x, one layered cube encoder", 1, false, 1, 0, F, true, 0, 0, 2, 0},
    {"1x, sun casters with a discard shader", 1, false, 1, 0, F, true, 0, 0, 0, 1},
  };
  for (int pass = 0; pass < 3; ++pass) { printf("-- pass %d\n", pass); for (const auto& c : cases) run(c); }
} return 0; }
