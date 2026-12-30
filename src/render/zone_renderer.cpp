#include "render/zone_renderer.h"
#ifdef HAILSTONE_METAL_MODULE
#include "render/metal/light_masks.h"
#endif
#include "core/gpu_memory.h"
#include "core/path_utf8.h"
#include "core/worker_pool.h"
#include "render/horizon_scenery.h"
#include "render/zone_geometry.h"
#include "render/ray_lighting.h"
#include "render/actor_renderer.h"
#include "render/object_renderer.h"
#include "render/far_reach.h"
#include "render/depth_tiles_pass.h"
#include "render/zone_visibility.h"
#include "render/lighting_plus.h"
#include "render/gpu_shared_cache.h"
#include "render/texture_prepare.h"
#include "render/zone_texture_stream.h"
#include "render/zone_surface.h"
#include "assets/zone_cell.h"

#include <bit>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <future>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/dds_mips.h"
#include "assets/eqg.h"
#include "assets/ground_refine.h"
#include "assets/mesh_tangents.h"
#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "assets/wld_detail.h"
#include "assets/zone.h"
#include "assets/zone_fires.h"
#include "core/atomic_file.h"
#include "core/env.h"
#include "core/file_writer.h"
#include "core/game_dir.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "core/profile.h"
#include "game/scene_light.h"
#include "game/view_distance.h"
#include "render/cover_map.h"
#include "render/culling.h"
#include "render/light_grid.h"
#include "render/material_state.h"
#include "render/shadow_chunks.h"
#include "render/tree_impostor.h"
#include "render/weather_look.h"
#include "render/pipeline_objects.h"
#include "render/scene_shader.h"
#include "platform/process.h"

namespace hailstone::render {

namespace {
using namespace zone_mode;
using GpuInstance = ZoneGpuInstance;

using namespace zone_flags;
using PushConstants = ZonePush; // zone.vert / zone.frag's push block (render/zone_draw_plan.h)
constexpr VkColorComponentFlags kAllChannels =
    VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

// The capture tools' names for the light grid's buffers (render/debug_labels.h).
void name_light_grid(VkDevice device, const ZoneLightBuffers& buffers) {
    name_buffer(device, buffers.grid[0].buffer, "zone lights");
    name_buffer(device, buffers.grid[1].buffer, "zone light grid cells");
    name_buffer(device, buffers.grid[2].buffer, "zone light grid indices");
}

} // namespace

struct ZoneRenderer::Prepared : ZoneBuild {};

struct ZoneRenderer::Streaming {
    struct Entry : ZoneStreamEntry {
        Texture detail;
        std::array<bool, VkContext::kFramesInFlight> dirty{};
    };
    std::vector<Entry> entries;
    std::vector<zone_stream::Demand> demand;
    std::vector<std::size_t> order;
    std::vector<std::size_t> by_slot;
    std::array<VkSampler, assets::kMaxPackDrop * zone_stream::kFadeSteps> samplers{};
    std::future<std::optional<assets::Image>> read;
    std::size_t pending = 0;
    std::uint64_t resident = 0, budget = 0, limit = 0;
    std::uint64_t next_plan = 0;
    unsigned promoted = 0, evicted = 0;
    bool busy = false;
    std::array<bool, VkContext::kFramesInFlight> refresh{};
};

static ZoneStreamLimits texture_stream_limits(VkContext& vk) {
    // Broker-owned images may serve several clients and always need their complete chains.
    if (!vk.caps().bc_textures || vk.gpu_shared_cache()) return {};
    std::uint64_t limit = std::numeric_limits<std::uint64_t>::max();
    if (const char* value = core::env("TEXTURE_STREAM_MIB")) {
        std::uint32_t mib = 0;
        const auto end = value + std::strlen(value);
        auto result = std::from_chars(value, end, mib);
        if (result.ec == std::errc{} && result.ptr == end) limit = std::uint64_t{mib} << 20;
    }
    return {vk.caps().max_image_2d, limit};
}

namespace {
// One of the two buffers a zone's vertices are split into, made a staged piece at a time.
template <typename Part>
Buffer upload_stream(UploadBatch& upload, std::span<const ZoneGpuVertex> vertices, std::size_t budget) {
    std::vector<Part> parts;
    const std::size_t piece_bytes = budget / sizeof(Part) * sizeof(Part);
    return upload.buffer_pieces(
        vertices.size() * sizeof(Part),
        [&](std::size_t at, std::size_t n) {
            parts.clear();
            parts.reserve(n / sizeof(Part));
            for (const auto& v : vertices.subspan(at / sizeof(Part), n / sizeof(Part))) parts.emplace_back(v);
            return std::as_bytes(std::span(parts));
        },
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, piece_bytes);
}

constexpr unsigned kZoneTextureThreads = 4;
constexpr std::size_t kZoneTextureGroupImages = 8;
constexpr std::size_t kZoneTextureGroupBytes = 24u * 1024 * 1024;

// The largest full RGBA8 chain this image can turn into, so a group stays under its byte budget.
std::size_t prepared_texture_bytes(const assets::Image& image) {
    std::size_t bytes = 0;
    std::uint32_t width = image.width, height = image.height;
    if (width == 0 || height == 0) return 0;
    for (;;) {
        bytes += static_cast<std::size_t>(width) * height * 4;
        if (width == 1 && height == 1) break;
        width = std::max(1u, width / 2);
        height = std::max(1u, height / 2);
    }
    return bytes;
}

// What ray lighting measures before the mip levels are prepared (ZoneTextureImage::ray_tint).
unsigned zone_texture_tint(const assets::Image& image) {
    unsigned tint = 0x808080;
    if (image.mips.empty() || image.mips.size() > 32 || image.mips.back().size() > 16 ||
        (std::max(image.width, image.height) >> (image.mips.size() - 1)) != 1)
        return tint;
    assets::Image pixel;
    pixel.width = pixel.height = 1;
    pixel.format = image.format;
    pixel.mips.push_back(image.mips.back());
    const auto rgb = assets::to_rgba8(pixel);
    if (!rgb.mips.empty() && rgb.mips.front().size() >= 3) {
        const auto& bytes = rgb.mips.front();
        tint = unsigned(bytes[0]) | unsigned(bytes[1]) << 8 | unsigned(bytes[2]) << 16;
    }
    return tint;
}

bool zone_gpu_mips(VkContext& vk) {
    const auto* cache = vk.gpu_shared_cache();
    return vk.caps().srgb_mip_blit && !(cache && cache->active());
}
} // namespace

void prepare_zone_texture_levels(std::span<ZoneTextureImage> images, bool gpu_mips, unsigned threads) {
    if (threads == 0) threads = std::clamp(std::thread::hardware_concurrency() / 2, 1u, kZoneTextureThreads);
    // An incomplete image goes up as the white fallback and its levels are never built.
    std::vector<bool> complete(images.size(), false);
    for (std::size_t i = 0; i < images.size(); ++i) {
        complete[i] = texture_image_complete(images[i].image);
        if (!images[i].levels_final) images[i].ray_tint = zone_texture_tint(images[i].image);
    }
    std::vector<std::optional<assets::Image>> prepared;
    for (std::size_t first = 0; first < images.size();) {
        std::size_t last = first, bytes = 0;
        while (last < images.size() && last - first < kZoneTextureGroupImages) {
            const std::size_t need = prepared_texture_bytes(images[last].image);
            if (last > first && bytes + need > kZoneTextureGroupBytes) break;
            bytes += need;
            ++last;
        }
        const std::size_t count = last - first;
        prepared.assign(count, std::nullopt);
        auto prepare = [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                if (!complete[first + i]) continue;
                const ZoneTextureImage& texture = images[first + i];
                prepared[i] = prepare_texture_image(texture.image, texture.use, gpu_mips);
            }
        };
        if (threads <= 1 || count == 1) {
            prepare(0, count);
        } else {
            core::WorkerPool pool(threads - 1);
            pool.parallel_for(count, 1, prepare);
        }
        for (std::size_t i = 0; i < count; ++i) {
            ZoneTextureImage& texture = images[first + i];
            if (prepared[i]) texture.image = std::move(*prepared[i]);
            texture.levels_final = complete[first + i] && texture.image.mips.size() > 1;
        }
        first = last;
    }
}


ZoneRenderer::PreparedCounts ZoneRenderer::prepared_counts(const Prepared& p) {
    PreparedCounts counts{p.vertices.size(), p.indices.size(), p.instances.empty() ? 0 : p.instances.size() - 1,
                          p.triangles, p.draw_chunks, p.images.size(), p.pack_map_lookups, p.absent, p.undecodable,
                          p.out_of_slots};
    for (std::size_t i = 1; i < p.images.size(); ++i)
        if (p.images[i].use == TextureUse::Data) ++counts.data_textures;
    for (const auto& vertex : p.vertices)
        if (vertex.tangent != 0) ++counts.tangents;
    for (const auto& draw : p.draws) {
        if (draw.liquid == Liquid::Water) ++counts.water_draws;
        if (blended_ground(draw)) ++counts.blended_ground_draws;
    }
    return counts;
}

bool ZoneRenderer::prepared_blends_background(const Prepared& p) {
    return std::any_of(p.draws.begin(), p.draws.end(), blends_background);
}

ZoneRenderer::PreparedLand ZoneRenderer::prepared_land(const Prepared& p) {
    PreparedLand out;
    out.build = p.horizon_build;
    std::vector<std::uint32_t> tree_models;
    for (const Draw& d : p.draws) {
        if (d.land_trees) {
            out.trees += d.chunk_count;
            if (std::find(tree_models.begin(), tree_models.end(), d.instanced) == tree_models.end())
                tree_models.push_back(d.instanced);
        }
        if (!d.distant) continue;
        if (d.liquid == Liquid::Water) {
            out.water_triangles += d.index_count / 3;
            out.water_two_sided &= d.two_sided;
            continue;
        }
        out.triangles += d.index_count / 3;
    }
    out.tree_kinds = tree_models.size();
    return out;
}

ZoneRenderer::PreparedGround ZoneRenderer::prepared_ground(const Prepared& prepared) {
    PreparedGround out;
    out.blocks = prepared.ground_cells.size();
    for (std::size_t i = 0; i < prepared.draw_chunks; ++i) {
        const Chunk& c = prepared.chunks[i];
        out.block.push_back(c.cell);
        out.ranges.push_back({IndexRange{c.first_index, c.index_count}, c.coarse[0], c.coarse[1]});
    }
    out.indices = prepared.indices;
    for (const ZoneGpuVertex& v : prepared.vertices) out.positions.push_back(v.position);
    return out;
}

std::size_t ZoneRenderer::prepared_cover_triangles(const Prepared& p) {
    std::size_t total = p.solid.index_count / 3;
    for (const auto& d : p.draws) {
        if (!casts_instanced_cover(d)) continue;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i)
            total += std::size_t{d.index_count / 3} * p.chunks[i].instance_count;
    }
    return total;
}

std::size_t ZoneRenderer::prepared_detail_triangles(const Prepared& p, glm::vec2 eye, float fog_end) {
    std::size_t total = 0;
    for (const Draw& d : p.draws) {
        if (d.mode != kWldDetail) continue;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i)
            if (detail_shows(p.chunks[i].detail, eye, fog_end)) total += p.chunks[i].index_count / 3;
    }
    return total;
}

std::size_t ZoneRenderer::prepared_bytes(const Prepared& p) {
    std::size_t n = p.vertices.size() * sizeof(ZoneGpuVertex) + p.indices.size() * sizeof(std::uint32_t) +
                    p.instances.size() * sizeof(GpuInstance);
    for (const auto& i : p.images)
        for (const auto& level : i.image.mips) n += level.size();
    return n;
}

void ZoneRenderer::upload(Prepared& p) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Zone);
    const core::profile::Zone timed("zone upload");
    UploadBatch upload(vk_);
    if (p.streaming) {
        // The build's plan (render/zone_build.h ZoneStreamPlan), with the GPU's state for each entry.
        streaming_ = std::make_unique<Streaming>();
        auto& plan = *p.streaming;
        for (auto& from : plan.entries) {
            Streaming::Entry entry;
            static_cast<ZoneStreamEntry&>(entry) = std::move(from);
            streaming_->entries.push_back(std::move(entry));
        }
        streaming_->demand = std::move(plan.demand);
        streaming_->order = std::move(plan.order);
        streaming_->by_slot = std::move(plan.by_slot);
        streaming_->limit = plan.limit;
        p.streaming.reset();
    }
    textures_.reserve(p.images.size());
    // What the zone's textures and geometry cost, so a load that holds much more than this can be read (the
    // textures are held twice on the way up: decoded on the CPU, then in the staging buffers).
    std::size_t texture_bytes = 0;
    // A big zone has thousands of textures and a vertex buffer as big as its geometry: their staging is released
    // as the GPU reads it, so the load does not hold the zone twice over.
    constexpr std::size_t kStagingBudget = 32u * 1024 * 1024;
    for (auto& i : p.images) {
        for (const auto& level : i.image.mips) texture_bytes += level.size();
        const TextureUse use = i.levels_final ? TextureUse::Data : i.use;
        textures_.push_back(upload.immutable_texture(i.image, use));
        i.image = {}; // freed as it goes
        if (upload.staging_bytes() >= kStagingBudget) {
            upload.submit();
            vk_.release_finished_uploads(kStagingBudget);
            vk_.check_device("ZoneRenderer texture upload");
        }
    }
    zone_build_mark("textures staged", p.started);
    if (vk_.gpu_shared_cache()) {
        const auto shared = std::count_if(textures_.begin(), textures_.end(), [](const Texture& texture) {
            return static_cast<bool>(texture.shared);
        });
        log::info("GPU immutable zone textures: total={} shared={} private={}", textures_.size(), shared,
                  textures_.size() - static_cast<std::size_t>(shared));
    }
    light_buffers_.grid[0] = upload.buffer(p.lights, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    particle_lamps_ = std::move(p.particle_lamps);
    const auto& grid = particle_lamps_.grid;
    light_buffers_.grid[1] = upload.buffer(std::as_bytes(std::span(grid.cells)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    light_buffers_.grid[2] = upload.buffer(std::as_bytes(std::span(grid.indices)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    name_light_grid(vk_.device(), light_buffers_);
    lamp_shadows_ = LampShadowEntries(p.lamp_keys);
    lamp_count_ = static_cast<std::uint32_t>(p.lamp_keys.size());
    create_lamp_shadows(light_buffers_, lamp_count_);
    create_lamp_constants(light_buffers_, lamp_count_);
    vertex_buffer_ = upload_stream<ZonePlaceVertex>(upload, p.vertices, kStagingBudget);
    shade_vertex_buffer_ = upload_stream<ZoneShadeVertex>(upload, p.vertices, kStagingBudget);
    vk_.check_device("ZoneRenderer vertex upload");
    index_buffer_ = upload.buffer_pieces(std::as_bytes(std::span(p.indices)), VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                         kStagingBudget);
    vk_.check_device("ZoneRenderer index upload");
    name_buffer(vk_.device(), vertex_buffer_.buffer, "zone vertices");
    name_buffer(vk_.device(), shade_vertex_buffer_.buffer, "zone vertices (shading)");
    ground_layer_buffer_ =
        upload.buffer(std::as_bytes(std::span(p.ground_layers)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    name_buffer(vk_.device(), ground_layer_buffer_.buffer, "zone ground layers");
    name_buffer(vk_.device(), index_buffer_.buffer, "zone indices");
    if (p.instances.empty()) p.instances.emplace_back();
    motions_ = std::move(p.motions);
    animations_ = std::move(p.animations);
    animation_poses_.assign(animations_.size(), {});
    motion_rows_.clear();
    animated_frame_ = 0;
    instance_buffer_ = upload.buffer(std::as_bytes(std::span(p.instances)), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    name_buffer(vk_.device(), instance_buffer_.buffer, "zone instances");
    {
        // The motions' rows now and a frame ago (6 per motion; motion 0 the identity), one buffer per frame in flight:
        // the identity until animate_instances writes them.
        const std::array<glm::vec4, 3> identity{glm::vec4(1, 0, 0, 0), glm::vec4(0, 1, 0, 0), glm::vec4(0, 0, 1, 0)};
        std::vector<std::array<glm::vec4, 3>> rows((motions_.size() + 1) * 2, identity);
        for (std::size_t i = 0; i < motion_slots_.size(); ++i) {
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.size = rows.size() * sizeof(rows[0]);
            bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            VmaAllocationCreateInfo ai{};
            ai.usage = VMA_MEMORY_USAGE_AUTO;
            ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo info{};
            check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &motion_slots_[i].buffer,
                                          &motion_slots_[i].allocation, &info),
                          motion_slots_[i].buffer, "create the zone's motion buffer");
            motion_slots_[i].size = bi.size;
            motion_mapped_[i] = info.pMappedData;
            std::memcpy(motion_mapped_[i], rows.data(), bi.size);
            vk_check(vmaFlushAllocation(vk_.allocator(), motion_slots_[i].allocation, 0, bi.size),
                     "flush zone motion");
        }
    }
    upload.submit();
    zone_build_mark("submitted", p.started);
    log::info("zone renderer prepared: {} textures ({} MB), {} vertices ({} MB), {} indices ({} MB), {} instances",
              textures_.size(), texture_bytes / (1024 * 1024), p.vertices.size(),
              p.vertices.size() * sizeof(ZoneGpuVertex) / (1024 * 1024), p.indices.size(),
              p.indices.size() * sizeof(std::uint32_t) / (1024 * 1024), p.instances.size() - 1);
    draws_ = std::move(p.draws);
    water_draws_.clear();
    shadow_cutouts_.clear();
    for (const Draw& draw : draws_) {
        if (draw.liquid == Liquid::Water) water_draws_.push_back(&draw);
        if (draw.animated_cutout) shadow_cutouts_.push_back({draw.frame_delay_ms, draw.frame_slots.size()});
    }
    opaque_blends_background_ = std::any_of(draws_.begin(), draws_.end(), blends_background);
    chunks_ = std::move(p.chunks);
    cells_ = std::move(p.ground_cells);
    cell_levels_.assign(cells_.size(), 0);
    ground_limit_ = ground_pixel_limit();
    instance_origins_ = zone_instance_origins(p.instances);
    solid_ = p.solid;
    list_moving_casters();
    stats_.triangles = p.triangles;
    stats_.draws = draws_.size();
    stats_.textures = textures_.size();
    stats_.chunks = p.draw_chunks;
    stats_.missing_textures = p.absent + p.undecodable + p.out_of_slots;
}

std::uint32_t zone_texture_layout_count(std::uint32_t textures, std::uint32_t max_sampled_images) {
    return std::max(textures, std::max(1u, std::min(kZoneTextureBound, max_sampled_images)));
}

namespace {
// This renderer's zone.frag reads the ground's detail layers itself (create_descriptors kShadeLayersBinding).
ZoneRenderOptions with_ground_layers(ZoneRenderOptions options) {
    options.ground_layers = true;
    return options;
}
} // namespace

ZoneRenderer::ZoneRenderer(VkContext& vk, const assets::Zone& zone, const std::filesystem::path& shader_dir,
                           const ZoneRenderOptions& options)
    : ZoneRenderer(vk, prepare(zone, options, device_inputs(vk)), shader_dir) {}

ZoneRenderer::ZoneRenderer(VkContext& vk, PreparedPtr prepared, const std::filesystem::path& shader_dir)
    : ZoneRenderer(vk) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Zone);
    vk_.check_device("ZoneRenderer construction");
    static std::atomic<std::uint64_t> made{0};
    id_ = ++made;
    horizon_ = prepared->horizon;
    horizon_build_ = std::move(prepared->horizon_build);
    // Any zone builds the depth pre-pass's pipelines whether it is on or not (set_depth_prepass switches it at once);
    // it starts as the options have it.
    depth_prepass_built_ = true;
    depth_prepass_on_ = vk.scene_options().depth_prepass;
    using Ms = std::chrono::duration<float, std::milli>;
    auto step = std::chrono::steady_clock::now();
    const auto lap = [&step] {
        const auto now = std::chrono::steady_clock::now();
        return Ms(now - std::exchange(step, now)).count();
    };
    if (vk.caps().ray_light && vk.scene_options().modern_lighting) {
        const core::profile::Zone timed("ray lighting");
        try {
            const auto& p = *prepared;
            std::vector<glm::vec4> vertices;
            for (const auto& d : p.draws) {
                if (!casts_shadow(d) || d.moving || d.alpha_ref > 0 || d.lod.banded()) continue;
                // The colour measured from the decoded image before its mip levels were prepared.
                unsigned tint = 0x808080;
                if (!d.frame_slots.empty() && d.frame_slots.front() < p.images.size())
                    tint = p.images[d.frame_slots.front()].ray_tint;
                for (unsigned c = d.first_chunk; c < d.first_chunk + d.chunk_count; ++c) {
                    const auto& chunk = p.chunks[c];
                    if (chunk.sways) continue;
                    if (std::uint64_t(chunk.index_count) * chunk.instance_count > 3600000 - vertices.size())
                        throw std::runtime_error("zone exceeds ray triangle budget");
                    for (unsigned i = 0; i < chunk.instance_count; ++i) {
                        for (unsigned j = 0; j < chunk.index_count; ++j) {
                            const auto index = p.indices[chunk.first_index + j];
                            glm::vec4 v(p.vertices[index].position, 1);
                            if (chunk.instance + i != 0) {
                                const auto& m = p.instances[chunk.instance + i];
                                v = {glm::dot(m.row[0], v), glm::dot(m.row[1], v), glm::dot(m.row[2], v), 1};
                            }
                            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
                                throw std::runtime_error("non-finite ray geometry");
                            v.w = static_cast<float>(tint);
                            vertices.push_back(v);
                        }
                    }
                }
            }
            if (!vertices.empty()) ray_light_ = std::make_unique<RayLighting>(vk, shader_dir, vertices);
        } catch (const DeviceLost&) {
            throw;
        } catch (const std::exception& e) {
            log::warn("Ray lighting unavailable: {}", e.what());
        }
    }
    upload(*prepared);
    vk_.check_device("ZoneRenderer geometry upload");
    prepared.reset();
    stats_.upload_ms = lap();
    const core::profile::Zone timed("zone pipelines");
    if (vk_.scene_options().quality.reflections && vk_.scene_options().modern_lighting && has_water() && textures_.size() < vk_.caps().max_sampled_images) create_mirror();
    create_descriptors();
    stats_.descriptors_ms = lap();
    create_pipelines(shader_dir);
    create_shadow_pipeline(shader_dir);
    create_underwater_pipeline(shader_dir);
    create_lamp_pipeline(shader_dir);
    stats_.pipelines_ms = lap();
    const CullMode culling = vk_.scene_options().quality.culling;
    // The pre-pass's triangles over the whole zone.
    std::uint64_t solid = 0;
    for (const Draw& d : draws_) {
        if (!in_depth_prepass(d)) continue;
        for (unsigned i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i)
            solid += std::uint64_t{chunks_[i].index_count / 3} * chunks_[i].instance_count;
    }
    if (culling != CullMode::Cpu && depth_prepass_built_ &&
        (culling == CullMode::Gpu || cull_can_pay(solid, stats_.chunks)) &&
        zone_visibility_supported(vk_.caps(), vk_.depth_proof_samples(), stats_.chunks)) {
        std::vector<VisibilityChunk> bounds(stats_.chunks);
        std::vector<glm::uvec2> ranges;
        for (const Draw& d : draws_) {
            if (!in_depth_prepass(d)) continue;
            if (d.chunk_count) ranges.emplace_back(d.first_chunk, d.chunk_count);
            const unsigned flags = ((d.distant || d.land_trees) ? 1u : 0u) | (d.flame ? 2u : 0u);
            for (unsigned i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
                const auto& c = chunks_[i];
                const auto origin = c.instance < instance_origins_.size() ? instance_origins_[c.instance]
                                                                          : (c.box_min + c.box_max) * 0.5f;
                bounds[i] = {{c.box_min, d.lod.near * (1.0f - 0.5f * kLodFade)},
                             {c.box_max, d.lod.far * (1.0f + 0.5f * kLodFade)},
                             {origin, static_cast<float>(flags)},
                             {c.index_count, c.instance_count, c.first_index, c.instance},
                             {c.coarse[0].first, c.coarse[0].count, c.coarse[1].first, c.coarse[1].count},
                             {c.cell, 0, 0, 0}};
            }
        }
        try {
            visibility_ = std::make_unique<ZoneVisibility>(vk_);
            visibility_->create(bounds, shader_dir, ranges, cells_.size());
        } catch (const DeviceLost&) {
            throw;
        } catch (const std::exception& e) {
            visibility_.reset();
            log::warn("GPU visibility unavailable: {}", e.what());
        }
    }
    list_unsteady_chunks();
    if (hidden_actors() != HiddenActors::Off && unsteady_chunks_.size() <= kMostUnsteadyChunks) {
        try {
            tiles_pass_ = std::make_unique<DepthTilesPass>(vk_, shader_dir);
        } catch (const DeviceLost&) {
            throw;
        } catch (const std::exception& e) {
            log::warn("Hidden characters are drawn: {}", e.what());
        }
    }
}

ZoneRenderer::ZoneRenderer(VkContext& vk) : vk_(vk) {}

ZoneRenderer::~ZoneRenderer() {
    // Retired rather than destroyed after a wait for the device: its objects go once the frames that may still draw
    // it, and its uploads, are done (VkContext::retire).
    struct Objects {
        std::vector<VkPipeline> pipelines;
        std::vector<VkPipelineLayout> layouts;
        VkDescriptorPool pool;
        std::vector<VkDescriptorSetLayout> set_layouts;
        std::vector<Buffer> buffers;
        VkSampler sampler;
        std::vector<VkSampler> mip_samplers;
        std::vector<Texture> textures;
    } o{{shadow_pipeline_, shadow_solid_pipeline_, point_shadow_pipeline_, underwater_pipeline_, depth_pipeline_, opaque_equal_pipeline_,
         depth_solid_pipeline_, light_pipeline_, opaque_light_pipeline_, ground_pipeline_, ground_equal_pipeline_,
         ground_light_pipeline_, opaque_solid_pipeline_, opaque_solid_equal_pipeline_, point_shadow_layer_pipeline_,
         plain_.opaque, plain_.equal, plain_.solid, plain_.solid_equal,
         ground_blend_pipelines_[0], ground_blend_pipelines_[1]},
        {layout_},
        pool_,
        {set_layout_, shade_layout_},
        {},
        sampler_,
        {},
        std::move(textures_)};
    plain_variants_.take(o.pipelines);
    if (streaming_) {
        o.mip_samplers.assign(streaming_->samplers.begin(), streaming_->samplers.end());
        for (auto& entry : streaming_->entries)
            if (entry.detail.image) o.textures.push_back(std::move(entry.detail));
        log::debug("zone texture streaming: {} promotions, {} evictions, {} bytes detail",
                   streaming_->promoted, streaming_->evicted, streaming_->resident);
    }
    if (mirror_depth_.image) o.textures.push_back(std::move(mirror_depth_));
    if (mirror_pipeline_) o.pipelines.push_back(mirror_pipeline_);
    for (VkPipeline p : pipelines_) o.pipelines.push_back(p);
    for (const auto& b : scene_buffers_) o.buffers.push_back(b);
    for (const auto& b : light_buffers_.grid) o.buffers.push_back(b);
    for (const auto& b : light_buffers_.shadows) o.buffers.push_back(b);
    for (const auto& b : light_buffers_.constants) o.buffers.push_back(b);
    if (lamp_pipeline_) o.pipelines.push_back(lamp_pipeline_);
    o.layouts.push_back(lamp_layout_);
    o.buffers.push_back(vertex_buffer_);
    o.buffers.push_back(shade_vertex_buffer_);
    o.buffers.push_back(ground_layer_buffer_);
    o.buffers.push_back(instance_buffer_);
    for (const auto& b : motion_slots_) o.buffers.push_back(b);
    o.buffers.push_back(index_buffer_);
    vk_.retire([d = vk_.device(), allocator = vk_.allocator(), o]() mutable {
        for (VkPipeline p : o.pipelines)
            if (p) vkDestroyPipeline(d, p, nullptr);
        for (VkPipelineLayout l : o.layouts)
            if (l) vkDestroyPipelineLayout(d, l, nullptr);
        if (o.pool) vkDestroyDescriptorPool(d, o.pool, nullptr);
        for (VkDescriptorSetLayout l : o.set_layouts)
            if (l) vkDestroyDescriptorSetLayout(d, l, nullptr);
        for (Buffer& b : o.buffers) b.destroy(allocator);
        if (o.sampler) vkDestroySampler(d, o.sampler, nullptr);
        for (auto sampler : o.mip_samplers)
            if (sampler) vkDestroySampler(d, sampler, nullptr);
        for (Texture& t : o.textures) t.destroy(d, allocator);
    });
}

static std::uint32_t refine_lamps_above() {
#ifdef HAILSTONE_METAL_MODULE
    if (const char* value = core::env("METAL_LAMP_GRID")) {
        if (std::string_view(value) == "24") return kMaxLightsPerCell;
        if (std::string_view(value) == "8") return 8;
    }
    return 4;
#else
    return kMaxLightsPerCell;
#endif
}

ZoneRenderer::PreparedPtr ZoneRenderer::prepare(const assets::Zone& zone, const ZoneRenderOptions& options,
                                                std::uint32_t max_images, ZoneStreamLimits limits, bool gpu_mips,
                                                bool drop_empty_leaves, bool far_reach) {
    PreparedPtr prepared(new Prepared, {[](Prepared* p) { delete p; }});
    if (!build_zone(*prepared, zone, options, max_images, limits, drop_empty_leaves, refine_lamps_above())) return nullptr;
    prepare_zone_texture_levels(prepared->images, gpu_mips);
    zone_build_mark("texture levels", prepared->started);
    if (far_reach) {
        // Last: it writes light_or_sway.w, which the build reads.
        const auto start = std::chrono::steady_clock::now();
        render::far_reach(*prepared);
        log::debug("zone build: far reach in {:.1f} ms",
                   std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    return prepared;
}

ZoneRenderer::DeviceInputs ZoneRenderer::device_inputs(VkContext& vk) {
    const bool one_sample = vk.scene_samples() == VK_SAMPLE_COUNT_1_BIT;
    return {vk.caps().max_sampled_images, texture_stream_limits(vk), zone_gpu_mips(vk), one_sample,
            one_sample && vk.scene_options().upscaler == Upscaler::Fsr1};
}

ZoneRenderer::PreparedPtr ZoneRenderer::prepare(const assets::Zone& zone, const ZoneRenderOptions& options,
                                                const DeviceInputs& device) {
    return prepare(zone, with_ground_layers(options), device.max_images, device.limits, device.gpu_mips,
                   device.drop_empty_leaves, device.far_reach);
}

void ZoneRenderer::prepare_light_grid(Prepared& prep, const assets::Zone& zone, bool shadow_keys) {
    build_zone_light_grid(prep, zone, shadow_keys, refine_lamps_above());
}

void ZoneRenderer::refresh_light_grid(const assets::Zone& zone) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Zone);
    Prepared data;
    prepare_light_grid(data, zone, true);
    LampShadowEntries entries(data.lamp_keys);
    const auto count = static_cast<std::uint32_t>(data.lamp_keys.size());
    const auto allocator = vk_.allocator();
    light_buffers_.replace(
        [&](ZoneLightBuffers& next) {
            create_lamp_shadows(next, count);
            create_lamp_constants(next, count);
            UploadBatch upload(vk_);
            const auto& grid = data.particle_lamps.grid;
            next.grid[0] = upload.buffer(data.lights, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            next.grid[1] = upload.buffer(std::as_bytes(std::span(grid.cells)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            next.grid[2] = upload.buffer(std::as_bytes(std::span(grid.indices)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            name_light_grid(vk_.device(), next);
            upload.submit();
            vk_.check_device("refresh fire lights");
        },
        [allocator](ZoneLightBuffers& partial) { partial.destroy(allocator); },
        [&](ZoneLightBuffers old) {
            vk_.retire([old, allocator]() mutable { old.destroy(allocator); });
        });
    particle_lamps_ = std::move(data.particle_lamps);
    lamp_shadows_ = std::move(entries);
    lamp_count_ = count;
    for (auto& written : lamp_shadow_written_) written.clear();
    light_grid_dirty_.fill(true);
}

void ZoneRenderer::choose_ground_levels(const glm::vec3& eye, std::uint32_t height) {
    // Before the first frame the view is not known.
    if (scene_.view_proj == glm::mat4(1.0f)) return;
    depth_changes_ += render::choose_ground_levels(cells_, eye, scene_.view_proj, static_cast<float>(height),
                                                   ground_limit_, cell_levels_);
}

void ZoneRenderer::stream_textures(const FrameInfo& frame, glm::vec3 eye) {
    // The first thing of a frame that runs before any recording, in the client and both viewers.
    choose_ground_levels(eye, frame.extent.height);
    if (!streaming_ || vk_.device_lost()) return;
    auto& s = *streaming_;
    if (vk_.frames_begun() >= s.next_plan) {
        s.next_plan = vk_.frames_begun() + 12;
        s.budget = std::min(s.limit, vk_.texture_allowance(false, s.resident));
        for (auto& demand : s.demand) demand.distance = std::numeric_limits<float>::max();
        // A material can cover the whole zone. Measure its nearest chunk, not the union of their boxes.
        for (const auto& d : draws_) {
            if (d.distant || d.frame_slots.empty()) continue;
            const std::size_t ids[] = {s.by_slot[d.frame_slots.front()], s.by_slot[d.maps & 0xffffu],
                                       s.by_slot[d.maps >> 16], s.by_slot[d.height_slot]};
            const bool any_base = std::any_of(std::begin(ids), std::end(ids), [](auto i) { return i != SIZE_MAX; });
            const bool any_layer = std::any_of(d.layer_slots.begin(), d.layer_slots.end(),
                                               [&](std::uint32_t slot) { return s.by_slot[slot] != SIZE_MAX; });
            if (!any_base && !any_layer) continue;
            float distance = std::numeric_limits<float>::max();
            for (std::size_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
                const auto& c = chunks_[i];
                distance = std::min(distance, glm::distance(eye, glm::clamp(eye, c.box_min, c.box_max)));
                if (distance == 0.0f) break;
            }
            for (auto i : ids)
                if (i != SIZE_MAX) s.demand[i].distance = std::min(s.demand[i].distance, distance);
            // The ground reads its layers' textures in its own draw now, at the same distance.
            for (const std::uint32_t slot : d.layer_slots) {
                const std::size_t i = s.by_slot[slot];
                if (i != SIZE_MAX) s.demand[i].distance = std::min(s.demand[i].distance, distance);
            }
        }
        const float range = std::clamp(static_cast<float>(frame.extent.height) / 4.5f, 160.0f, 480.0f);
        zone_stream::select(s.demand, s.order, s.budget, range);
        s.busy = true;
    }
    // A loading screen can skip this zone for one slot. Refresh that slot on its next use even
    // if the transition finished in another slot and the read queue has since gone idle.
    if (!s.busy && !s.refresh[frame.frame_slot]) return;
    s.busy = false;
    // One job and at most one upload per frame. A read captures no renderer, Vulkan object or zone.
    // The old zone can retire while the reader is still working.
    if (s.read.valid() && s.read.wait_for(std::chrono::seconds(0)) == std::future_status::ready &&
        vk_.upload_staging_in_flight() < VkContext::kMaxStagingInFlight / 2) {
        auto& item = s.demand[s.pending];
        auto& entry = s.entries[s.pending];
        try {
            auto image = s.read.get();
            if (!image) {
                item.failed = true;
                log::warn("zone texture slot {} changed or unreadable, keeping its smaller mips", entry.slot);
            } else if (item.wanted && s.resident + item.bytes <= s.budget) {
                const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Zone);
                UploadBatch batch(vk_);
                entry.detail = batch.texture(*image);
                batch.submit();
                vk_.check_device("zone texture promotion");
                item.resident = true;
                s.resident += item.bytes;
                ++s.promoted;
            }
        } catch (const DeviceLost& e) {
            vk_.note_device_lost(e.what());
            return;
        } catch (const std::exception& e) {
            // A failed read or allocation must leave the resident tail usable.
            entry.detail.destroy(vk_.device(), vk_.allocator());
            item.failed = true;
            log::warn("zone texture slot {} kept its smaller mips: {}", entry.slot, e.what());
        }
    }
    for (auto i : s.order) {
        auto& item = s.demand[i];
        auto& entry = s.entries[i];
        if (item.resident) {
            const auto before = entry.fade;
            if (item.wanted) {
                if (entry.fade) --entry.fade;
            } else if (++entry.fade >= entry.coarse * zone_stream::kFadeSteps) {
                // The other frame slot can still reference this view. Its descriptor is refreshed
                // after its own fence, before it can be bound again.
                vk_.retire([old = std::move(entry.detail), d = vk_.device(), a = vk_.allocator()]() mutable {
                    old.destroy(d, a);
                });
                item.resident = false;
                s.resident -= item.bytes;
                ++s.evicted;
            }
            if (before != entry.fade) {
                entry.dirty.fill(true);
                s.refresh.fill(true);
                s.busy = true;
            }
        }
        if (entry.dirty[frame.frame_slot]) {
            const auto sampler = item.resident && entry.fade ? s.samplers[entry.fade - 1] : sampler_;
            const auto view = item.resident ? entry.detail.view : textures_[entry.slot].view;
            VkDescriptorImageInfo info{sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = texture_sets_[frame.frame_slot];
            write.dstArrayElement = entry.slot;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &info;
            vkUpdateDescriptorSets(vk_.device(), 1, &write, 0, nullptr);
            entry.dirty[frame.frame_slot] = false;
            ++depth_changes_; // a cut-out's other mip has other holes
        }
        if (!s.read.valid() && item.wanted && !item.resident && !item.failed && s.resident + item.bytes <= s.budget) {
            s.pending = i;
            s.read = core::file_writer().read([source = entry.source] { return source.reload(); });
        }
    }
    s.refresh[frame.frame_slot] = false;
    s.busy |= s.read.valid();
}

void ZoneRenderer::write_texture_set(VkDescriptorSet set) {
    std::vector<VkDescriptorImageInfo> infos;
    for (const auto& t : textures_) infos.push_back({sampler_, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.dstBinding = 0;
    w.descriptorCount = static_cast<std::uint32_t>(infos.size());
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = infos.data();
    vkUpdateDescriptorSets(vk_.device(), 1, &w, 0, nullptr);
}

namespace {
constexpr unsigned kMirrorSize = 512;
constexpr VkFormat kMirrorFormat = VK_FORMAT_R8G8B8A8_UNORM;
}

void ZoneRenderer::create_mirror() {
    auto make = [&](Texture& t, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = format;
        ci.extent = {kMirrorSize, kMirrorSize, 1};
        ci.mipLevels = ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.usage = usage;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        vk_check(vmaCreateImage(vk_.allocator(), &ci, &ai, &t.image, &t.allocation, nullptr), "water mirror image");
        t.width = t.height = kMirrorSize;
        t.view = create_image_view(vk_.device(), t.image, format, aspect, 1);
    };
    Texture color;
    try {
        make(mirror_depth_, vk_.depth_format(), VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        make(color, kMirrorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        mirror_slot_ = static_cast<unsigned>(textures_.size());
        textures_.push_back(std::move(color));
    } catch (const DeviceLost&) {
        color.destroy(vk_.device(), vk_.allocator());
        throw;
    } catch (const std::exception& e) {
        color.destroy(vk_.device(), vk_.allocator());
        mirror_depth_.destroy(vk_.device(), vk_.allocator());
        mirror_slot_ = 0;
        log::warn("water mirror unavailable: {}", e.what());
    }
}

void ZoneRenderer::write_shade_image(VkDescriptorSet set, std::uint32_t binding, VkDescriptorImageInfo image) {
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &image;
    vkUpdateDescriptorSets(vk_.device(), 1, &w, 0, nullptr);
}

void ZoneRenderer::update_shade(std::uint32_t slot, VkDescriptorImageInfo clouds) {
    if (!clouds.imageView) clouds = {sampler_, textures_.front().view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    write_shade_image(shade_sets_[slot], kShadeCloudBinding, clouds);
    write_shade_image(light_shade_sets_[slot], kShadeCloudBinding, clouds);
}

bool ZoneRenderer::update_light_shade(std::uint32_t slot) {
    const VkDescriptorImageInfo light = vk_.zone_light_image();
    if (!light.imageView) return false;
    if (light_shade_made_[slot] != vk_.scene_targets_made()) {
        write_shade_image(light_shade_sets_[slot], kShadeLightBinding, light);
        light_shade_made_[slot] = vk_.scene_targets_made();
    }
    return true;
}

void ZoneRenderer::create_descriptors() {
    VkDevice d = vk_.device();
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.maxLod = VK_LOD_CLAMP_NONE;
    if (vk_.caps().max_anisotropy > 0.0f) {
        si.anisotropyEnable = VK_TRUE;
        si.maxAnisotropy = std::min(8.0f, vk_.caps().max_anisotropy);
    }
    check_created(vkCreateSampler(d, &si, nullptr, &sampler_), sampler_, "vkCreateSampler");

    if (streaming_) {
        for (unsigned i = 0; i < streaming_->samplers.size(); ++i) {
            si.minLod = static_cast<float>(i + 1) / zone_stream::kFadeSteps;
            auto& sampler = streaming_->samplers[i];
            check_created(vkCreateSampler(d, &si, nullptr, &sampler), sampler, "zone mip sampler");
        }
    }
    auto count = static_cast<std::uint32_t>(textures_.size());
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    // The variable-count binding's upper bound (the set is allocated with the zone's own count below).
    binding.descriptorCount = zone_texture_layout_count(count, vk_.caps().max_sampled_images);
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorBindingFlags flags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT |
        vk_.texture_array_binding_flags();
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    bf.bindingCount = 1;
    bf.pBindingFlags = &flags;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext = &bf;
    li.flags = vk_.texture_array_layout_flags();
    li.bindingCount = 1;
    li.pBindings = &binding;
    check_created(vkCreateDescriptorSetLayout(d, &li, nullptr, &set_layout_), set_layout_, "vkCreateDescriptorSetLayout");

    const VkDescriptorSetLayoutBinding shade_bindings[kShadeBindings]{
        {kShadeCloudBinding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {kShadeLightBinding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {kShadeLayersBinding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo shade{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    shade.bindingCount = kShadeBindings;
    shade.pBindings = shade_bindings;
    check_created(vkCreateDescriptorSetLayout(d, &shade, nullptr, &shade_layout_), shade_layout_, "cloud shade layout");
    const auto scene_layout = vk_.zone_scene_layout();
    for (std::size_t i = 0; i < scene_buffers_.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sizeof(SceneUniforms);
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &scene_buffers_[i].buffer,
                                      &scene_buffers_[i].allocation, &out),
                      scene_buffers_[i].buffer, "create scene uniform buffer");
        scene_buffers_[i].size = bi.size;
        scene_mapped_[i] = out.pMappedData;
    }

    const std::uint32_t copies = streaming_ ? VkContext::kFramesInFlight : 1;
    const auto sets = copies + (mirror_slot_ ? 1u : 0u);
    // The shade sets, two a frame in flight (shade_sets_, light_shade_sets_).
    constexpr std::uint32_t kShadeSets = 2 * VkContext::kFramesInFlight;
    VkDescriptorPoolSize sizes[3] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, count * sets + kShadeSets * kShadeImages},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VkContext::kFramesInFlight},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6 * VkContext::kFramesInFlight + kShadeSets}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    // The texture set's flags; the scene sets (set 1) come from it too, as a plain layout may.
    pi.flags = vk_.texture_array_pool_flags();
    pi.maxSets = sets + VkContext::kFramesInFlight + kShadeSets;
    pi.poolSizeCount = 3;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &pool_), pool_, "vkCreateDescriptorPool");

    VkDescriptorSetVariableDescriptorCountAllocateInfo vc{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO};
    vc.descriptorSetCount = 1;
    vc.pDescriptorCounts = &count;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.pNext = &vc;
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout_;
    for (std::uint32_t i = 0; i < copies; ++i) {
        vk_check(vkAllocateDescriptorSets(d, &ai, &texture_sets_[i]), "vkAllocateDescriptorSets");
        write_texture_set(texture_sets_[i]);
    }
    if (!streaming_) texture_sets_.fill(texture_sets_[0]);
    VkDescriptorSetAllocateInfo sai_shade{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai_shade.descriptorPool = pool_;
    sai_shade.descriptorSetCount = 1;
    sai_shade.pSetLayouts = &shade_layout_;
    // Until a light pass runs, both hold the stand-in at kShadeLightBinding (sampled by no pipeline that runs).
    const VkDescriptorImageInfo stand_in{sampler_, textures_.front().view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    for (unsigned i = 0; i < shade_sets_.size(); ++i) {
        vk_check(vkAllocateDescriptorSets(d, &sai_shade, &shade_sets_[i]), "cloud shade descriptors");
        vk_check(vkAllocateDescriptorSets(d, &sai_shade, &light_shade_sets_[i]), "zone light descriptors");
        for (VkDescriptorSet set : {shade_sets_[i], light_shade_sets_[i]}) {
            write_shade_image(set, kShadeLightBinding, stand_in);
            const VkDescriptorBufferInfo layers{ground_layer_buffer_.buffer, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = set;
            w.dstBinding = kShadeLayersBinding;
            w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo = &layers;
            vkUpdateDescriptorSets(d, 1, &w, 0, nullptr);
        }
        update_shade(i, {});
    }
    if (mirror_slot_) {
        // The capture reads the permanent mip tails. Its set excludes the active attachment.
        vk_check(vkAllocateDescriptorSets(d, &ai, &mirror_set_), "water mirror set");
        std::vector<VkDescriptorImageInfo> images;
        for (unsigned i = 0; i < mirror_slot_; ++i)
            images.push_back({sampler_, textures_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = mirror_set_;
        write.descriptorCount = mirror_slot_;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = images.data();
        vkUpdateDescriptorSets(d, 1, &write, 0, nullptr);
    }

    for (std::size_t i = 0; i < scene_sets_.size(); ++i) {
        VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        sai.descriptorPool = pool_;
        sai.descriptorSetCount = 1;
        sai.pSetLayouts = &scene_layout;
        vk_check(vkAllocateDescriptorSets(d, &sai, &scene_sets_[i]), "vkAllocateDescriptorSets (scene)");
        VkDescriptorBufferInfo bi[kSceneBindings] = {{scene_buffers_[i].buffer, 0, sizeof(SceneUniforms)}};
        for (std::uint32_t b = 0; b < 3; ++b) bi[b + 1] = {light_buffers_.grid[b].buffer, 0, VK_WHOLE_SIZE};
        bi[4] = {motion_slots_[i].buffer, 0, VK_WHOLE_SIZE};
        bi[kLampShadowBinding] = {light_buffers_.shadows[i].buffer, 0, VK_WHOLE_SIZE};
        bi[kLampConstantsBinding] = {light_buffers_.constants[i].buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet sw[kSceneBindings]{};
        for (std::uint32_t b = 0; b < kSceneBindings; ++b) {
            sw[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            sw[b].dstSet = scene_sets_[i];
            sw[b].dstBinding = b;
            sw[b].descriptorCount = 1;
            sw[b].descriptorType = b == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            sw[b].pBufferInfo = &bi[b];
        }
        vkUpdateDescriptorSets(d, kSceneBindings, sw, 0, nullptr);
    }
}

void ZoneRenderer::set_scene_light(const game::SceneLight& light) {
    scene_.lighting.ambient = glm::vec4(light.ambient, scene_.lighting.ambient.w); // w: set_classic_smooth
    scene_.lighting.special_ambient = glm::vec4(light.special_ambient, 0.0f);
    scene_.lighting.directional = glm::vec4(light.directional, 0.0f);
    scene_.lighting.direction = glm::vec4(light.direction, 0.0f);
    scene_.lighting.bounce = glm::vec4(light.bounce, 0.0f);
}

void ZoneRenderer::update_ray_light(const FrameInfo& frame, SceneLighting& lighting) {
    lighting.ray_origin = {};
    if (!ray_light_ || lighting.params.x < 0.5f) return;
    try {
        ray_light_->update(frame, lighting);
    } catch (const DeviceLost&) {
        throw;
    } catch (const std::exception& e) {
        log::warn("Ray lighting disabled: {}", e.what());
        ray_light_.reset();
    }
}

void ZoneRenderer::set_lighting(const SceneLighting& lighting) {
    // The classic fields stay as set_scene_light left them.
    SceneLighting l = lighting;
    l.ambient = scene_.lighting.ambient;
    l.special_ambient = scene_.lighting.special_ambient;
    l.directional = scene_.lighting.directional;
    l.direction = scene_.lighting.direction;
    l.bounce = scene_.lighting.bounce;
    scene_.lighting = l;
    follow_far_steady();
}

void ZoneRenderer::follow_far_steady() {
    if (!layout_ || pipelines_steady_ == vk_.far_steady()) return;
    std::vector<VkPipeline> old;
    for (VkPipeline* p : {&pipelines_[0], &pipelines_[1], &pipelines_[2], &ground_blend_pipelines_[0],
                          &ground_blend_pipelines_[1], &depth_pipeline_, &depth_solid_pipeline_,
                          &opaque_equal_pipeline_, &light_pipeline_, &opaque_light_pipeline_, &ground_pipeline_,
                          &ground_equal_pipeline_, &ground_light_pipeline_}) {
        if (*p) old.push_back(std::exchange(*p, VK_NULL_HANDLE));
    }
    plain_variants_.take(old);
    vk_.retire([d = vk_.device(), old = std::move(old)] {
        for (VkPipeline p : old) vkDestroyPipeline(d, p, nullptr);
    });
    create_pipelines(shader_dir_);
}

namespace {

// The zone shader's plain-surface build for one base pipeline: the same info and specialization values, only the
// fragment module replaced, and only where the module was built. A missing module leaves the kind on its base.
void make_zone_plain(VkDevice d, VkPipelineCache cache, const std::filesystem::path& shader_dir, bool steady,
                     zone_plain::Kind kind, const VkGraphicsPipelineCreateInfo& info,
                     VkPipelineShaderStageCreateInfo* stages, zone_plain::Table& table) {
    const std::string name = zone_plain::module_name(kind, steady);
    std::error_code missing;
    if (!std::filesystem::exists(shader_dir / name, missing)) return;
    const VkShaderModule base = stages[1].module;
    PipelineShader fs(d, shader_dir / name);
    stages[1].module = fs;
    VkPipeline pipeline = VK_NULL_HANDLE;
    check_created(make_pipeline(d, cache, info, &pipeline, "zone plain surface"), pipeline,
                  "vkCreateGraphicsPipelines (zone plain surface)");
    table.at[static_cast<unsigned>(kind)] = pipeline;
    stages[1].module = base;
}

} // namespace

void ZoneRenderer::create_pipelines(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    VkPushConstantRange pc{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayout set_layouts[4] = {set_layout_, vk_.zone_scene_layout(), vk_.shadow_set_layout(), shade_layout_};
    li.setLayoutCount = 4;
    li.pSetLayouts = set_layouts;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &pc;
    if (!layout_)
        check_created(vkCreatePipelineLayout(d, &li, nullptr, &layout_), layout_, "vkCreatePipelineLayout");

    // The calm distance's builds are never the temporal upscaler's (scene_motion): it needs a frame without one.
    shader_dir_ = shader_dir;
    pipelines_steady_ = vk_.far_steady();
    PipelineShader vs(d, pipelines_steady_ ? shader_dir / "steady_zone.vert.spv"
                                           : scene_shader(vk_, shader_dir, "zone.vert.spv"));
    PipelineShader fs(d, pipelines_steady_ ? shader_dir / "steady_zone.frag.spv"
                                           : scene_shader(vk_, shader_dir, "zone.frag.spv"));
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};

    const VkVertexInputBindingDescription vb[] = {{0, sizeof(ZonePlaceVertex), VK_VERTEX_INPUT_RATE_VERTEX},
                                                  {1, sizeof(GpuInstance), VK_VERTEX_INPUT_RATE_INSTANCE},
                                                  {2, sizeof(ZoneShadeVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ZonePlaceVertex, position)},
        {1, 2, VK_FORMAT_R16G16_SNORM, offsetof(ZoneShadeVertex, normal)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ZonePlaceVertex, uv)},
        {3, 2, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ZoneShadeVertex, color)},
        {4, 2, VK_FORMAT_R32G32_SFLOAT, offsetof(ZoneShadeVertex, uv2)},
        {5, 2, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ZoneShadeVertex, color2)},
        {6, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ZonePlaceVertex, light_or_sway)},
        {15, 2, VK_FORMAT_R8G8B8A8_SNORM, offsetof(ZoneShadeVertex, tangent)},
        {8, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row)},
        {9, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row) + sizeof(glm::vec4)},
        {10, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row) + 2 * sizeof(glm::vec4)},
        {11, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row)},
        {12, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row) + sizeof(glm::vec4)},
        {13, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row) + 2 * sizeof(glm::vec4)},
        {14, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, tint)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = static_cast<std::uint32_t>(std::size(vb));
    vi.pVertexBindingDescriptions = vb;
    vi.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(std::size(attrs));
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_BACK_BIT; // dynamic: none for two-sided materials
    rs.frontFace = kEqFrontFace;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = vk_.scene_samples();
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE,
                            VK_DYNAMIC_STATE_FRONT_FACE};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 4;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = vk_.scene_rendering();

    // Multisampled, the zone shaders combine alpha coverage with the LOD mask themselves. Fixed-function
    // alpha-to-coverage plus SampleMask and discard can hide all zone geometry on Radeon RX 9070 XT.
    const VkBool32 coverage = vk_.scene_samples() != VK_SAMPLE_COUNT_1_BIT ? VK_TRUE : VK_FALSE;
    // constant_id 1: the scene's samples, which a level of detail's fade shares out (lighting.glsl lod_fade_samples).
    // constant_id 2 and 3: zone.frag's kLightOnly and kLightFetched (the light pass, create_light_pipelines).
    // constant_id 4 and 5: kGroundRings (shaders/ground_rings.glsl) and kPlainSurface, in the build for tile memory.
    // constant_id 6: its kScenePass, what it puts in the alpha (the AO's share of the pixel, shaders/ao_share.glsl).
    struct Spec {
        VkBool32 coverage = VK_FALSE;
        std::int32_t samples = 1;
        VkBool32 light_only = VK_FALSE;
        VkBool32 light_fetched = VK_FALSE;
        std::int32_t ground_rings = 0;
        VkBool32 plain_surface = VK_FALSE;
        std::int32_t scene_pass = 0;
    } spec_value;
    spec_value.samples = static_cast<std::int32_t>(vk_.scene_samples());
    const VkSpecializationMapEntry spec_entries[] = {{0, offsetof(Spec, coverage), sizeof(VkBool32)},
                                                     {1, offsetof(Spec, samples), sizeof(std::int32_t)},
                                                     {2, offsetof(Spec, light_only), sizeof(VkBool32)},
                                                     {3, offsetof(Spec, light_fetched), sizeof(VkBool32)},
                                                     {4, offsetof(Spec, ground_rings), sizeof(std::int32_t)},
                                                     {5, offsetof(Spec, plain_surface), sizeof(VkBool32)},
                                                     {6, offsetof(Spec, scene_pass), sizeof(std::int32_t)}};
    VkSpecializationInfo spec{static_cast<std::uint32_t>(std::size(spec_entries)), spec_entries, sizeof(Spec),
                              &spec_value};
    stages[1].pSpecializationInfo = &spec;

    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDynamicState = &ds;
    info.layout = layout_;

    // On a tile GPU the ordinary opaque pipeline already writes the ground's reactive mark.
    const auto make_ground_pipeline = [&](VkPipeline& pipeline, const char* name) {
        if (!vk_.scene_motion() || vk_.caps().tile_memory) return;
        VkPipelineColorBlendAttachmentState color{};
        color.colorWriteMask = kAllChannels;
        const SceneBlends marks = vk_.scene_blends(color, SceneOutput::MotionMark);
        const VkPipelineColorBlendStateCreateInfo state = marks.info();
        VkGraphicsPipelineCreateInfo ground = info;
        ground.pColorBlendState = &state;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), ground, &pipeline, name), "vkCreateGraphicsPipelines (ground)");
    };

    // With both light specializations off, the existing light pass build of zone.frag shades the full colour.
    // Its tile build also has a motion variant. Neither can change coverage.
    const bool want_plain = !vk_.scene_motion() && !vk_.caps().tile_memory;
    std::optional<PipelineShader> solid;
    if (!vk_.scene_motion() || vk_.caps().tile_memory) {
        const auto path = scene_shader(vk_, shader_dir, "zone_light.frag.spv");
        std::error_code error;
        if (std::filesystem::exists(path, error)) solid.emplace(d, path);
    }
    const auto solid_colour = [&](VkPipeline& pipeline, zone_plain::Kind kind) {
        if (!solid) return;
        stages[1].module = *solid;
        check_created(make_pipeline(d, vk_.pipeline_cache(), info, &pipeline, "zone opaque (solid)"),
                      pipeline, "vkCreateGraphicsPipelines (solid colour)");
        if (want_plain)
            make_zone_plain(d, vk_.pipeline_cache(), shader_dir, pipelines_steady_, kind, info, stages,
                            plain_variants_);
        stages[1].module = fs;
    };
    // `info`'s pipeline and its solid build once more for the plain surfaces.
    const bool plain = vk_.caps().tile_memory;
    const auto plain_colour = [&](VkPipeline& pipeline, VkPipeline& without_discard) {
        if (!plain) return;
        spec_value.plain_surface = VK_TRUE;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &pipeline, "zone plain"),
                 "vkCreateGraphicsPipelines (plain)");
        solid_colour(without_discard, zone_plain::Kind::Solid);
        spec_value.plain_surface = VK_FALSE;
    };

    for (int pass = 0; pass < 3; ++pass) {
        spec_value.coverage = pass == 0 ? coverage : VK_FALSE;
        spec_value.ground_rings = pass == 0 ? 1 : pass == 1 ? 2 : 0;
        spec_value.scene_pass = pass;
        ms.alphaToCoverageEnable = VK_FALSE;
        VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        dss.depthTestEnable = VK_TRUE;
        dss.depthWriteEnable = pass == 0 ? VK_TRUE : VK_FALSE;
        // Behind the current zone, a tie goes to the current zone (drawn first).
        dss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = kAllChannels;
        if (pass == 1) {
            ba.blendEnable = VK_TRUE;
            ba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.colorBlendOp = VK_BLEND_OP_ADD;
            // The alpha is the AO's share of the pixel under it: a cover of a leaves share x (1 - a).
            ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.alphaBlendOp = VK_BLEND_OP_ADD;
        } else if (pass == 2) {
            ba.blendEnable = VK_TRUE;
            ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.colorBlendOp = VK_BLEND_OP_ADD;
            // Additive draws take the share off by what they add (shaders/ao_share.glsl ao_added_cover).
            ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        // The opaque pass draws the zone's own motion (swaying plants, and the camera's exactly); the blended and
        // additive ones (water, glass, glows) the reactive mask.
        const SceneBlends blends = pass == 0 ? scene_opaque_blends(ba, vk_.scene_motion(), vk_.caps().tile_memory)
                                             : vk_.scene_blends(ba, SceneOutput::Reactive);
        const VkPipelineColorBlendStateCreateInfo cb = blends.info();

        info.pDepthStencilState = &dss;
        info.pColorBlendState = &cb;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &pipelines_[pass], "zone"),
                 "vkCreateGraphicsPipelines");
        if (pass == 0) {
            if (want_plain) {
                make_zone_plain(d, vk_.pipeline_cache(), shader_dir, pipelines_steady_, zone_plain::Kind::Opaque, info,
                                stages, plain_variants_);
                make_zone_plain(d, vk_.pipeline_cache(), shader_dir, pipelines_steady_,
                                zone_plain::Kind::ClassicOpaque, info, stages, plain_variants_);
            }
            make_ground_pipeline(ground_pipeline_, "zone ground");
            solid_colour(opaque_solid_pipeline_, zone_plain::Kind::Solid);
            plain_colour(plain_.opaque, plain_.solid);
            continue;
        }
        // An overlay of the ground is part of it: the share under it stays, where a see-through draw lowers it.
        if (std::any_of(draws_.begin(), draws_.end(), [pass](const Draw& draw) {
                return blended_ground(draw) && static_cast<int>(draw.pass) == pass;
            })) {
            ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            const SceneBlends overlay = vk_.scene_blends(ba, SceneOutput::Reactive);
            const VkPipelineColorBlendStateCreateInfo state = overlay.info();
            info.pColorBlendState = &state;
            vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &ground_blend_pipelines_[pass - 1],
                                   "zone ground overlay"),
                     "vkCreateGraphicsPipelines (ground overlay)");
        }
    }
    spec_value.scene_pass = 0; // the pipelines below are the opaque pass's

    // The depth pre-pass uses the same vertex shader and matching alpha/sample-mask tests, writes depth and no
    // colour. Its shader is optional: an install without it draws the single pass.
    const std::filesystem::path depth_shader = shader_dir / "zone_depth.frag.spv";
    std::error_code missing;
    if (depth_prepass_built_ && !std::filesystem::exists(depth_shader, missing)) {
        log::warn("depth pre-pass unavailable: no {}", depth_shader.string());
        depth_prepass_built_ = false;
    }
    if (depth_prepass_built_) {
        // Both pipelines take the opaque pass's coverage, so an edge covers the same samples in each.
        spec_value.coverage = coverage;
        spec_value.ground_rings = 1;
        ms.alphaToCoverageEnable = VK_FALSE;
        VkPipelineColorBlendAttachmentState ba{};
        // The depth-only pass writes nothing; the colour pass over it writes the opaque pass's motion.
        SceneBlends blends = vk_.scene_blends(ba, SceneOutput::Nothing);
        VkPipelineColorBlendStateCreateInfo cb = blends.info();
        VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        dss.depthTestEnable = VK_TRUE;
        info.pDepthStencilState = &dss;
        info.pColorBlendState = &cb;

        PipelineShader dfs(d, depth_shader);
        stages[1].module = dfs;
        ba.colorWriteMask = 0;
        dss.depthWriteEnable = VK_TRUE;
        dss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &depth_pipeline_, "zone depth"),
                 "vkCreateGraphicsPipelines (depth)");
        // For solid ground the pixel shader decides nothing (depth_is_solid): the vertex shader alone, the same
        // module, so the depth is the same to the bit.
        info.stageCount = 1;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &depth_solid_pipeline_, "zone depth (solid)"),
                 "vkCreateGraphicsPipelines (solid depth)");
        info.stageCount = 2;

        // The colour pass over it: the depth is already the nearest, so test equal and write none.
        stages[1].module = fs;
        ba.colorWriteMask = kAllChannels;
        blends = scene_opaque_blends(ba, vk_.scene_motion(), vk_.caps().tile_memory);
        cb = blends.info();
        dss.depthWriteEnable = VK_FALSE;
        dss.depthCompareOp = VK_COMPARE_OP_EQUAL;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &opaque_equal_pipeline_, "zone opaque"),
                 "vkCreateGraphicsPipelines (equal)");
        if (want_plain)
            make_zone_plain(d, vk_.pipeline_cache(), shader_dir, pipelines_steady_, zone_plain::Kind::Equal, info,
                            stages, plain_variants_);
        make_ground_pipeline(ground_equal_pipeline_, "zone ground (equal)");
        solid_colour(opaque_solid_equal_pipeline_, zone_plain::Kind::SolidEqual);
        plain_colour(plain_.equal, plain_.solid_equal);
        if (light_pass_built())
            create_light_pipelines(shader_dir, info, spec_value.light_only, spec_value.light_fetched,
                                   [&] { make_ground_pipeline(ground_light_pipeline_, "zone ground (light read)"); });
    }
    if (mirror_slot_ && !mirror_pipeline_) {
        PipelineShader mirror_vs(d, shader_dir / "zone_mirror.vert.spv");
        PipelineShader mirror_fs(d, shader_dir / "zone_mirror.frag.spv");
        stages[0].module = mirror_vs;
        stages[1].module = mirror_fs;
        stages[1].pSpecializationInfo = nullptr;
        const VkVertexInputAttributeDescription inputs[] = {attrs[0], attrs[2], attrs[3], attrs[8], attrs[9], attrs[10]};
        vi.vertexAttributeDescriptionCount = 6;
        vi.pVertexAttributeDescriptions = inputs;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &kMirrorFormat;
        ri.depthAttachmentFormat = vk_.depth_format();
        ri.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
        VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
        depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = kAllChannels;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &ba;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &mirror_pipeline_, "water mirror"), "water mirror");
    }
}

bool ZoneRenderer::light_pass_built() const {
    // With or without the scene's motion (scene_motion): the light read colour pipeline is the equal one's, motion
    // targets and all, and the light pass's own fragment shader leaves the motion vertex outputs unread.
    return depth_prepass_built_ && vk_.caps().shading_rate && vk_.scene_samples() == VK_SAMPLE_COUNT_1_BIT;
}

void ZoneRenderer::create_light_pipelines(const std::filesystem::path& shader_dir, VkGraphicsPipelineCreateInfo info,
                                          VkBool32& light_only, VkBool32& light_fetched,
                                          const std::function<void()>& light_read_made) {
    VkDevice d = vk_.device();
    // The light pass's own build of zone.frag (no sample mask write): an install without it draws one pass.
    const std::filesystem::path light_shader = shader_dir / "zone_light.frag.spv";
    std::error_code missing;
    if (!std::filesystem::exists(light_shader, missing)) {
        log::warn("zone light pass unavailable: no {}", path_utf8(light_shader));
        return;
    }
    // The colour pass over the light pass: the equal pipeline `info` holds, reading the light.
    VkPipelineShaderStageCreateInfo stages[2] = {info.pStages[0], info.pStages[1]};
    info.pStages = stages;
    const bool want_plain = !vk_.scene_motion() && !vk_.caps().tile_memory;
    light_fetched = VK_TRUE;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &opaque_light_pipeline_, "zone opaque (light read)"),
             "vkCreateGraphicsPipelines (light read)");
    if (want_plain)
        make_zone_plain(d, vk_.pipeline_cache(), shader_dir, pipelines_steady_, zone_plain::Kind::LightRead, info,
                        stages, plain_variants_);
    light_read_made();
    light_fetched = VK_FALSE;
    // The light pass: the same depth test into the light target alone, unblended, at the rate draw_light sets.
    const VkPipelineRenderingCreateInfo ri = vk_.zone_light_rendering();
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = kAllChannels;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &ba;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE,
                                  VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = static_cast<std::uint32_t>(std::size(dyn));
    ds.pDynamicStates = dyn;
    PipelineShader fs(d, light_shader);
    stages[1].module = fs;
    info.pNext = &ri;
    info.pColorBlendState = &cb;
    info.pDynamicState = &ds;
    light_only = VK_TRUE;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &light_pipeline_, "zone light"),
             "vkCreateGraphicsPipelines (light)");
    if (want_plain)
        make_zone_plain(d, vk_.pipeline_cache(), shader_dir, pipelines_steady_, zone_plain::Kind::LightOnly, info,
                        stages, plain_variants_);
    light_only = VK_FALSE;
}

template <class Keep, class First>
void ZoneRenderer::draw_chunks(VkCommandBuffer cmd, const Draw& d, Counted counted, Keep&& keep, First&& first,
                               LodPick lod, bool ground_levels) {
    // The runs of render/zone_draw_plan.h: `first` before the first, so a draw with nothing to show sets up nothing.
    ZoneLod shown = this->lod();
    if (ground_levels) shown.ground_levels = cell_levels_;
    bool started = false;
    zone_draw_runs(d, chunks_, shown, lod, keep, [&](const ZoneRun& run) {
        if (!started) {
            first();
            started = true;
        }
        vkCmdDrawIndexed(cmd, run.index_count, run.instance_count, run.first_index, 0, run.instance);
        if (counted == Counted::Scene) {
            drawn_.triangles += run.triangles();
            ++drawn_.calls;
        } else if (counted == Counted::Shadow) {
            drawn_.shadow_triangles += run.triangles();
            ++drawn_.shadow_calls;
        } else if (counted == Counted::Depth) {
            depth_sum_ += run.triangles();
        }
    });
}

void ZoneRenderer::prepare_reflection(const FrameInfo& frame, const glm::mat4& vp, glm::vec3 eye,
                                      VkDescriptorImageInfo clouds, ActorRenderer* actors, ObjectRenderer* objects,
                                      const MirrorDraw& also) {
    update_shade(frame.frame_slot, clouds);
    cloud_shadows_ = clouds.imageView != VK_NULL_HANDLE;
    if (!mirror_pipeline_) return;
    if (!zone_mirror_height(water_draws_, chunks_, vp, eye, show_distant_, mirror_z_)) return;
    if (!mirror_frame_) log::debug("water mirror: capturing at height {}", mirror_z_);
    mirror_frame_ = vk_.frames_begun();
    const auto cmd = frame.cmd;
    auto& target = textures_[mirror_slot_];
    constexpr auto output = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr auto tests = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    image_barrier(cmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | output,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  output, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    image_barrier(cmd, mirror_depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, tests, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  tests, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = mirror_depth_.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    VkRenderingInfo render{VK_STRUCTURE_TYPE_RENDERING_INFO};
    render.renderArea.extent = {kMirrorSize, kMirrorSize};
    render.layerCount = render.colorAttachmentCount = 1;
    render.pColorAttachments = &color;
    render.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &render);
    constexpr float side = static_cast<float>(kMirrorSize);
    const VkViewport viewport{0, side, side, -side, 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &render.renderArea);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mirror_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &mirror_set_, 0, nullptr);
    bind_geometry(cmd);
    const auto reflected = vp * water_reflection(mirror_z_);
    const auto frustum = frustum_from(reflected);
    const auto keep = [&](const Chunk& c) { return zone_mirror_chunk(c, mirror_z_, frustum); };
    struct MirrorPush { glm::mat4 vp; glm::vec4 plane_slot, daylight; };
    lod_eye_ = eye;
    for (const Draw& d : draws_) {
        if (!zone_mirror_draw(d, show_distant_)) continue;
        draw_chunks(cmd, d, Counted::None, keep, [&] {
            vkCmdSetCullMode(cmd, d.two_sided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT);
            vkCmdSetFrontFace(cmd, d.front_ccw ? kEqFrontFace : opposite(kEqFrontFace));
            const MirrorPush push{reflected, {mirror_z_, static_cast<float>(d.frame_slots.front()), 0, 0},
                                  scene_.lighting.sky + scene_.lighting.light * 0.4f};
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(push), &push);
        }, kSceneLod);
    }
    if (actors) actors->draw_reflection(frame, reflected, mirror_z_);
    if (objects) objects->draw_reflection(frame, reflected, mirror_z_);
    if (also) also(frame, reflected, mirror_z_);
    vkCmdEndRendering(cmd);
    image_barrier(cmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, output, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

void ZoneRenderer::bind_geometry(VkCommandBuffer cmd) const {
    const VkBuffer buffers[] = {vertex_buffer_.buffer, instance_buffer_.buffer, shade_vertex_buffer_.buffer};
    const VkDeviceSize offsets[] = {0, 0, 0};
    vkCmdBindVertexBuffers(cmd, 0, static_cast<std::uint32_t>(std::size(buffers)), buffers, offsets);
    vkCmdBindIndexBuffer(cmd, index_buffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
}

bool ZoneRenderer::modern_lighting() const { return scene_.lighting.params.x > 0.5f; }

std::uint64_t ZoneRenderer::begin_draw(const FrameInfo& frame, const glm::mat4& view_proj,
                                       const glm::vec3& camera_pos, const game::ViewDistance& view,
                                       double time_seconds) {
    VkCommandBuffer cmd = frame.cmd;
    bind_geometry(cmd);
    auto time_ms = static_cast<std::uint64_t>(time_seconds * 1000.0);
    scene_.view_proj = view_proj;
    scene_.fog_color = glm::vec4(view.fog_color, 1.0f);
    scene_.camera_pos = glm::vec4(camera_pos, 1.0f);
    scene_.far_jitter = glm::vec4(vk_.far_jitter(), 0.0f, 0.0f);
    lod_eye_ = camera_pos;
    scene_.fog = glm::vec4(view.fog_start, view.fog_end, effect_scroll_seconds(time_ms), view.fog_density);
    if (wind_frame_ != vk_.frames_begun()) {
        // The last frame's wind clock if this zone was drawn then, else this frame's (and across the clock's wrap).
        const float now = scene_.lighting.time.x;
        wind_time_before_ = wind_frame_ + 1 == vk_.frames_begun() && wind_time_ <= now ? wind_time_ : now;
        wind_time_ = now;
        wind_frame_ = vk_.frames_begun();
    }
    set_clock_before(scene_.lighting, wind_time_before_);
    // The classic light vectors only consume rgb. Keep the zone-only options out of other renderers.
    const auto& quality = vk_.scene_options().quality;
    const bool plus = quality.materials && modern_lighting();
    scene_.lighting.bounce.w = plus ? 1.0f : 0.0f;
    scene_.lighting.directional.w = quality.atmosphere && modern_lighting() ? (cloud_shadows_ ? 2.0f : 1.0f) : 0.0f;
    scene_.lighting.special_ambient.w = quality.reflections && modern_lighting() && mirror_frame_ == vk_.frames_begun() ? static_cast<float>(mirror_slot_) : 0.0f;
    scene_.lighting.direction.w = mirror_z_;
    upload_scene(frame.frame_slot);
    const VkDescriptorSet sets[] = {texture_sets_[frame.frame_slot], scene_sets_[frame.frame_slot], vk_.shadow_set(),
                                    shade_sets_[frame.frame_slot]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, static_cast<std::uint32_t>(std::size(sets)),
                            sets, 0, nullptr);
    return time_ms;
}

void ZoneRenderer::bind_draw(VkCommandBuffer cmd, const Draw& d, std::uint32_t flags, std::uint64_t time_ms) {
    bind_draw(cmd, d, zone_push(d, flags, time_ms, lod_scale_, relief_));
}

void ZoneRenderer::bind_draw(VkCommandBuffer cmd, const Draw& d, const PushConstants& pc) {
    vkCmdSetCullMode(cmd, d.two_sided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT);
    vkCmdSetFrontFace(cmd, d.front_ccw ? opposite(kEqFrontFace) : kEqFrontFace);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
}

void ZoneRenderer::draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                        const game::ViewDistance& view, double time_seconds, ZonePhase phase) {
    if (draws_.empty()) return;
    const core::profile::Zone zone("zone draw");
    VkCommandBuffer cmd = frame.cmd;
    const std::uint64_t time_ms = begin_draw(frame, view_proj, camera_pos, view, time_seconds);

    // The modern water draws blended after the opaque world, reading begin_translucent's copies when split. The
    // regions' detail passes belong to the ground under it: blended, but with the opaque world (after its draws).
    const bool modern = modern_lighting();
    // The equal pipeline only where draw_depth wrote this frame's depth (a caller that draws without it, the model
    // viewer, would otherwise test equal against an empty buffer and lose the world).
    // draw_depth decided for this frame: the pre-pass switched off since does not change the frame it drew.
    bool prepassed = depth_prepass_built_ && modern && depth_drawn_;
    // draw_depth wrote only the cut-outs' depth: their colour comes last, below.
    const bool cutouts_last = phase != ZonePhase::Translucent && std::exchange(cutouts_drawn_, false);
    // draw_light's light, read by the colour pass over it (its own set: light_shade_sets_).
    const bool light_read = prepassed && light_drawn_ && phase == ZonePhase::Opaque;
    if (phase != ZonePhase::Translucent) depth_drawn_ = light_drawn_ = false;
    if (light_read)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, kShadeSet, 1,
                                &light_shade_sets_[frame.frame_slot], 0, nullptr);
    std::vector<const Draw*>& order = draw_order_; // kept from call to call (two or three a frame)
    zone_phase_order(draws_, water_draws_, phase, modern, hide_flames_, order);
    const std::uint32_t copies = phase == ZonePhase::Translucent ? kWaterCopies : 0u;
    // Only the chunks in the camera's view; a draw none of whose chunks shows sets up nothing.
    const Frustum frustum = frustum_from(view_proj);

    const bool cut = isometric_cut();
    const bool allow_solid = !vk_.scene_motion() || vk_.draws_tile_part(tile_part::kSolidShaders);
    const VkPipeline solid = allow_solid ? (prepassed ? opaque_solid_equal_pipeline_ : opaque_solid_pipeline_)
                                         : VK_NULL_HANDLE;
    const glm::vec4& weather = scene_.lighting.weather;
    const bool plain = plain_.opaque && vk_.draws_tile_part(tile_part::kPlainSurfaces) &&
                       !(weather.x > 0.0f || weather.y > 0.0f || weather.w > 0.0f);
    VkPipeline bound = VK_NULL_HANDLE;
    const auto bind = [&](const Draw& d) {
        const int pass = static_cast<int>(zone_pipeline_pass(d, modern));
        const bool opaque = modern && in_depth_prepass(d);
        const bool equal = prepassed && opaque, light = equal && light_read && in_light_pass(d);
        const PushConstants pc =
            zone_push(d, draw_flags(d, copies) | zone_ground_layers(d), time_ms, lod_scale_, relief_);
        VkPipeline pipeline = light ? opaque_light_pipeline_ : equal ? opaque_equal_pipeline_ : pipelines_[pass];
        if (zone_ground_layers(d) != 0u && ground_pipeline_) {
            pipeline = light ? ground_light_pipeline_ : equal ? ground_equal_pipeline_ : ground_pipeline_;
        } else if (opaque && !light) {
            const bool solid_draw = solid && depth_is_solid(d.alpha_ref, d.lod.banded(), cut);
            if (plain && zone_plain_surface(pc))
                pipeline = solid_draw ? (equal ? plain_.solid_equal : plain_.solid) : equal ? plain_.equal : plain_.opaque;
            else if (solid_draw)
                pipeline = solid;
        }
        // Never the opaque pass. Modern water is no part of the ground: it takes the see-through pipeline above, and so
        // `pass` here is the draw's own, which its overlay pipeline was made for.
        if (blended_ground(d) && !zone_modern_water(d, modern)) pipeline = ground_blend_pipelines_[pass - 1];
        if (opaque && pipeline) {
            zone_plain::Kind kind = zone_plain::Kind::Opaque;
            bool known = true;
            if (pipeline == opaque_light_pipeline_) kind = zone_plain::Kind::LightRead;
            else if (pipeline == opaque_equal_pipeline_) kind = zone_plain::Kind::Equal;
            else if (pipeline == pipelines_[0]) kind = zone_plain::Kind::Opaque;
            else if (pipeline == opaque_solid_equal_pipeline_) kind = zone_plain::Kind::SolidEqual;
            else if (pipeline == opaque_solid_pipeline_) kind = zone_plain::Kind::Solid;
            else known = false;
            if (known)
                pipeline = plain_variants_.pick(
                    kind, zone_plain::zone_plain_wanted(vk_.scene_motion(), vk_.caps().tile_memory, weather, pc),
                    pipeline);
        }
        // Classic's short build: the plain opaque surfaces.
        if (!modern && pipeline == pipelines_[0] && in_depth_prepass(d) && zone_ground_layers(d) == 0u)
            pipeline = plain_variants_.pick(
                zone_plain::Kind::ClassicOpaque,
                zone_plain::zone_classic_wanted(vk_.scene_motion(), vk_.caps().tile_memory, pc), pipeline);
        if (pipeline != bound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            bound = pipeline;
        }
        bind_draw(cmd, d, pc);
    };
    const auto seen = [&](const Chunk& c) { return box_in_frustum(frustum, Box{c.box_min, c.box_max}); };
    // A detail layer past its reach has alpha 0 at every vertex (zone.vert): not drawn. The eye and the fog are
    // begin_draw's, the shader's own.
    const glm::vec2 eye(scene_.camera_pos);
    const auto detail_seen = [&](const Chunk& c) { return seen(c) && detail_shows(c.detail, eye, scene_.fog.y); };
    const auto ordinary_draw = [&](const Draw& d) {
        if ((d.distant || d.land_trees) && !show_distant_) return;
        if (cutouts_last && in_prepass_round(d, false, cut)) return;
        if (prepassed && visibility_ && visibility_frame_ == vk_.frames_begun() && in_depth_prepass(d)) {
            if (d.wrote_depth) {
                bind(d);
                drawn_.calls += visibility_->draw(frame, d.first_chunk, d.chunk_count);
            }
            return;
        }
        if (d.mode == kWldDetail)
            draw_chunks(cmd, d, Counted::Scene, detail_seen, [&] { bind(d); }, kSceneLod);
        else
            draw_chunks(cmd, d, Counted::Scene, seen, [&] { bind(d); }, kSceneLod);
    };

    // Leave water and the layered ground to their own passes. The blended classic draws' chunks in view go back to
    // front, in the LOD the shader will draw (render/zone_draw_plan.h zone_phase_walk); reversed depth.
    const Draw* previous = nullptr;
    // draw_translucent_part's: the water at the front of the order (zone_phase_order), or the rest. The water is never
    // among the blended draws sorted back to front, so the two parts draw what the whole would, in its order.
    std::span<const Draw* const> walked = order;
    if (water_part_ && phase == ZonePhase::Translucent) {
        std::size_t water = 0;
        while (water < order.size() && zone_modern_water(*order[water], modern)) ++water;
        walked = *water_part_ ? walked.first(water) : walked.subspan(water);
    }
    zone_phase_walk(walked, draws_, chunks_, frustum, view_proj, true, modern, lod(), alpha_chunks_, ordinary_draw,
                    [&](const Draw& d, const ZoneRun& run) {
                        if (previous != &d) bind(d);
                        previous = &d;
                        vkCmdDrawIndexed(cmd, run.index_count, run.instance_count, run.first_index, 0, run.instance);
                        drawn_.triangles += run.triangles();
                        ++drawn_.calls;
                    });
    if (!cutouts_last) return;
    prepassed = true;
    for (const Draw* d : order)
        if (in_prepass_round(*d, false, cut))
            draw_chunks(cmd, *d, Counted::Scene, seen, [&] { bind(*d); }, kSceneLod);
}

void ZoneRenderer::draw_translucent_part(const FrameInfo& frame, const glm::mat4& view_proj,
                                         const glm::vec3& camera_pos, const game::ViewDistance& view,
                                         double time_seconds, bool water) {
    water_part_ = water;
    draw(frame, view_proj, camera_pos, view, time_seconds, ZonePhase::Translucent);
    water_part_.reset();
}

std::uint32_t ZoneRenderer::draw_flags(const Draw& d, std::uint32_t copies) const {
    return zone_draw_flags(d, lighting_ == VertexLighting::None, copies);
}

bool ZoneRenderer::in_light_pass(const Draw& d) const {
    // As draw_depth and draw's opaque phase choose them, lit.
    return zone_in_light_pass(d, lighting_ == VertexLighting::None) && d.wrote_depth && !(d.flame && hide_flames_) &&
           !((d.distant || d.land_trees) && !show_distant_);
}

float ZoneRenderer::light_work(const glm::mat4& view_proj) const {
    return zone_light_in_view(view_proj, particle_lamps_.lights, scene_.lighting);
}

bool ZoneRenderer::light_pass_ready(const glm::mat4& view_proj) {
    // Where the pass cannot run, the next frame it can starts from off: it must reach the upper threshold.
    const auto cannot = [&] {
        light_switch_.reset();
        return false;
    };
    if (!light_pipeline_ || draws_.empty() || !vk_.zone_light_image().imageView) return cannot();
    const SceneOptions& options = vk_.scene_options();
    ZoneLightConditions frame;
    frame.rate = options.zone_light;
    frame.shading_rate = vk_.caps().shading_rate;
    frame.samples = static_cast<std::uint32_t>(vk_.scene_samples());
    frame.depth_prepass = prepass_draws(depth_prepass_on_, depth_prepass_built_, modern_lighting());
    frame.modern_lighting = modern_lighting();
    // The light last: weighing it is what costs. Once a frame (the client asks before draw_light asks again), so the
    // last frame's choice is what the thresholds hold to.
    frame.light_pays = true;
    if (!zone_light_pass_runs(frame)) return cannot();
    // Before a zone's first pre-pass its triangles are not known: no choice yet, which the hold would keep.
    if (depth_load_.pixels == 0) return cannot();
    if (light_pays_frame_ != vk_.frames_begun()) {
        light_pays_frame_ = vk_.frames_begun();
        // The triangles the pass would draw: what the GPU kept where it chose this frame's chunks, else the pre-pass's.
        const bool culled = visibility_frame_ == vk_.frames_begun() && cull_result_ &&
                            vk_.frames_begun() - cull_result_->frame <= VkContext::kFramesInFlight;
        const std::uint64_t triangles = culled ? cull_result_->kept : depth_load_.triangles;
        const float per_pixel = static_cast<float>(triangles) / static_cast<float>(depth_load_.pixels);
        float needed = 0.0f;
        if (light_switch_.weigh(light_work(view_proj), per_pixel, std::chrono::steady_clock::now(), &needed))
            log::info("zone light pass {}: {:.2f} lamps a pixel in view, {:.2f} needed",
                      light_switch_.pays ? "on" : "off", light_switch_.work, needed);
    }
    frame.light_pays = light_switch_.runs();
    return zone_light_pass_runs(frame);
}

bool ZoneRenderer::draw_light(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                              const game::ViewDistance& view, double time_seconds) {
    light_drawn_ = false;
    if (!light_pass_ready(view_proj) || !depth_drawn_ || !update_light_shade(frame.frame_slot)) return false;
    const FragmentSize size = zone_light_fragment_size(vk_.scene_options().zone_light);
    light_drawn_ = vk_.zone_light_pass(frame, [&](VkCommandBuffer cmd) {
        FrameInfo pass = frame;
        pass.cmd = cmd;
        const std::uint64_t time_ms = begin_draw(pass, view_proj, camera_pos, view, time_seconds);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, light_pipeline_);
        VkPipeline bound = light_pipeline_;
        const VkExtent2D fragment{size.width, size.height};
        const VkFragmentShadingRateCombinerOpKHR keep[2] = {VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR,
                                                            VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR};
        vkCmdSetFragmentShadingRateKHR(cmd, &fragment, keep);
        const Frustum frustum = frustum_from(view_proj);
        const auto seen = [&](const Chunk& c) { return box_in_frustum(frustum, Box{c.box_min, c.box_max}); };
        // The chunks draw's opaque phase draws: the GPU's visible ones where it chose them this frame.
        const bool gpu_visible = visibility_ && visibility_frame_ == vk_.frames_begun();
        for (const Draw& d : draws_) {
            if (!in_light_pass(d)) continue;
            const PushConstants pc = zone_push(d, draw_flags(d, 0u), time_ms, lod_scale_, relief_);
            const bool plain = zone_plain::zone_plain_wanted(vk_.scene_motion(), vk_.caps().tile_memory,
                                                             scene_.lighting.weather, pc);
            const VkPipeline pipeline = plain_variants_.pick(zone_plain::Kind::LightOnly, plain, light_pipeline_);
            if (pipeline != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                bound = pipeline;
            }
            const auto bind = [&] { bind_draw(cmd, d, pc); };
            if (gpu_visible) {
                bind();
                visibility_->draw(pass, d.first_chunk, d.chunk_count);
            } else {
                draw_chunks(cmd, d, Counted::None, seen, bind, kSceneLod);
            }
        }
    });
    if (light_drawn_) light_frame_ = vk_.frames_begun();
    return light_drawn_;
}

void ZoneRenderer::restart_choices() {
    choice_ = {};
    depth_load_ = {};
    cull_result_.reset();
    light_frame_ = visibility_frame_ = 0;
    choices_from_ = vk_.frames_begun();
    late_pending_ = false;
    if (!early_stale()) std::fill(last_seen_.begin(), last_seen_.end(), std::uint64_t{0});
    light_switch_ = {};
    light_pays_frame_ = std::numeric_limits<std::uint64_t>::max();
    std::fill(cell_levels_.begin(), cell_levels_.end(), std::uint8_t{0});
    ++depth_changes_;
}

bool ZoneRenderer::gpu_visibility() {
    if (!visibility_ || !depth_prepass_on_) return false;
    if (vk_.scene_options().quality.culling == CullMode::Gpu) return true;
    // The frame's passes that draw the selection: the colour pass, and the light pass where it ran last frame.
    const unsigned passes = light_frame_ && light_frame_ + 1 >= vk_.frames_begun() ? kCullPasses : 1u;
    const std::chrono::duration<double> now = std::chrono::steady_clock::now().time_since_epoch();
    const bool gpu = choice_.next(depth_load_, stats_.chunks, passes, cull_result_, vk_.frames_begun(), now.count(),
                                  visibility_->can_draw_late());
    const CullResult& judged = choice_.judged();
    if (choice_.event() == CullChoice::Event::On)
        log::info("zone GPU culling on: {} triangles sent, {} kept", judged.sent, judged.kept);
    else if (choice_.event() == CullChoice::Event::Off)
        log::info("zone GPU culling off: {} triangles sent, {} kept", judged.sent, judged.kept);
    else if (choice_.event() == CullChoice::Event::Failed)
        log::debug("zone GPU culling does not pay: {} triangles sent, {} kept", judged.sent, judged.kept);
    return gpu;
}

void ZoneRenderer::cull_opaque(const FrameInfo& frame) {
    const core::profile::Zone zone("zone visibility");
    if (!visibility_ || !depth_drawn_ || !vk_.depth_proves_every_sample()) return;
    vk_.after_zone_depth(frame, [&](VkDescriptorImageInfo depth) {
        if (frame.split_stats) frame.split_stats->mark(SceneSplits::Visibility);
        const unsigned flags = (show_distant_ ? 0u : 1u) | (hide_flames_ ? 2u : 0u);
        const auto last = visibility_->dispatch(frame, depth, scene_.view_proj, lod_eye_, lod_scale_, flags,
                                                depth_load_.triangles, vk_.frames_begun(), cell_levels_,
                                                early_ ? std::span<const std::uint32_t>(early_bits_)
                                                       : std::span<const std::uint32_t>{});
        if (last.frame > choices_from_) {
            cull_result_ = CullResult{last.frame, last.sent, last.counts.triangles};
            // An older one is from before a pause of the GPU selection.
            if (vk_.frames_begun() - last.frame <= VkContext::kFramesInFlight) drawn_.triangles += last.counts.triangles;
        }
        if (last.counts.visible && !visibility_frame_reported_) {
            log::debug("GPU visibility: {} visible chunks, {} hidden by depth", last.counts.visible, last.counts.hidden);
            visibility_frame_reported_ = true;
        }
        visibility_frame_ = vk_.frames_begun();
    });
}

void ZoneRenderer::list_unsteady_chunks() {
    unsteady_chunks_.clear();
    unsteady_flames_.clear();
    std::size_t in_prepass = 0;
    for (const Draw& d : draws_) {
        if (!in_depth_prepass(d)) continue;
        in_prepass += d.chunk_count;
        // The alpha test reads a texture that changes or slides, or an effect's (zone_depth.frag).
        const bool cutout = !shadow_is_solid(d.alpha_ref) &&
                            (d.frame_slots.size() > 1 || d.slide != glm::vec4(0.0f) || d.mode != kClassic);
        const bool whole = d.moving || d.flame || d.lod.banded() || cutout;
        auto& list = d.flame ? unsteady_flames_ : unsteady_chunks_;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i)
            if (const Chunk& c = chunks_[i]; whole || c.sways || c.scenery)
                list.push_back({c.box_min, c.box_max});
    }
    log::debug("hidden characters: {} of {} zone blocks may move{}", unsteady_chunks_.size(), in_prepass,
               unsteady_chunks_.size() > kMostUnsteadyChunks ? ", not tested here" : "");
}

bool ZoneRenderer::wants_depth_tiles(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& eye,
                                     std::size_t actor_draws) {
    // Only a depth that proves every sample can hide a character: the resolved depth of MSAA is one sample's unless
    // the farthest sample is resolved too (VkContext::depth_proves_every_sample).
    if (!tiles_pass_ || draws_.empty() || !vk_.depth_proves_every_sample() ||
        !prepass_draws(depth_prepass_on_, depth_prepass_built_, modern_lighting())) {
        still_.drop();
        return false;
    }
    const StillView view{view_proj, eye, lod_scale_, frame.extent.width, frame.extent.height, show_distant_,
                         hide_flames_, depth_changes_};
    // The isometric camera's cut follows what it shows.
    const bool cut = isometric_cut();
    const std::chrono::duration<double> now = std::chrono::steady_clock::now().time_since_epoch();
    const auto step = still_.next(view, cut, vk_.frames_begun(), now.count(), actor_draws);
    if (step == StillDepth::Step::Collect) {
        const auto result = tiles_pass_->collect(frame, still_.pending(), tiles_);
        if (result == DepthTilesPass::Result::Taken) {
            for (const Box& box : unsteady_chunks_) tiles_.forget(box);
            if (!hide_flames_)
                for (const Box& box : unsteady_flames_) tiles_.forget(box);
            tiles_.finish();
        }
        if (result != DepthTilesPass::Result::Waiting) still_.collected(result == DepthTilesPass::Result::Taken);
    }
    return step == StillDepth::Step::Capture;
}

void ZoneRenderer::capture_depth_tiles(const FrameInfo& frame, const glm::mat4& view_proj) {
    if (!tiles_pass_) return;
    const auto reduce = [&](VkDescriptorImageInfo depth) { tiles_pass_->record(frame, depth, view_proj); };
    if (!vk_.after_zone_depth(frame, reduce)) still_.collected(false);
    else if (frame.split_stats) frame.split_stats->mark(SceneSplits::StationaryDepth);
}

const DepthTiles* ZoneRenderer::still_depth() const {
    return still_.holds(vk_.frames_begun()) ? &tiles_ : nullptr;
}

bool ZoneRenderer::early_stale() {
    static const bool on = [] {
        const char* value = core::env("EARLY_CULL");
        return value && std::string_view(value) == "stale";
    }();
    return on;
}

bool ZoneRenderer::start_early(const FrameInfo& frame) {
    static const bool off = [] {
        const char* value = core::env("EARLY_CULL");
        return value && std::string_view(value) == "off";
    }();
    if (off || !gpu_visibility() || !visibility_->can_draw_late() || !vk_.depth_proves_every_sample()) return false;
    const VisibilityResult last = visibility_->collect(frame);
    // A result of the last frames, made since the last restart. Without one the whole pre-pass is drawn, as at a zone's
    // and a try's start.
    const bool fresh = last.frame > choices_from_ &&
                       vk_.frames_begun() - last.frame <= VkContext::kFramesInFlight + 1;
    if (!fresh && !(early_stale() && stale_result_)) return false;
    last_seen_.resize(chunks_.size(), 0);
    if (!early_stale() || !stale_result_) {
        const auto words = visibility_->seen();
        for (std::size_t w = 0; w < words.size(); ++w)
            for (std::uint32_t bits = words[w]; bits != 0; bits &= bits - 1) {
                const std::size_t chunk = w * 32 + static_cast<std::size_t>(std::countr_zero(bits));
                if (chunk < last_seen_.size()) last_seen_[chunk] = last.frame;
            }
        stale_result_ = last.frame;
    }
    early_bits_.assign(visibility_->bit_words(), 0);
    return true;
}

bool ZoneRenderer::in_prepass_round(const Draw& d, bool solid, bool cut) const {
    return zone_in_prepass_round(d, solid, cut, hide_flames_, show_distant_);
}

void ZoneRenderer::draw_depth(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                              const game::ViewDistance& view, double time_seconds) {
    // The modern lighting's: the classic one has no per-pixel shading to save.
    const bool only_cutouts = cutout_prepass();
    if (!(only_cutouts || full_prepass()) || draws_.empty()) return;
    const core::profile::Zone zone("zone depth prepass");
    VkCommandBuffer cmd = frame.cmd;
    const std::uint64_t time_ms = begin_draw(frame, view_proj, camera_pos, view, time_seconds);
    const Frustum frustum = frustum_from(view_proj);
    const bool cut = isometric_cut();
    // The cut-outs nearest first (zone_band_runs), where drawing them is what the GPU waits for: gathered by draw, then
    // drawn band by band.
    const bool near_first = vk_.draws_tile_part(tile_part::kNearCutouts);
    for (auto& band : cutout_runs_) band.clear();
    const auto draw_bands = [&](Counted counted) {
        const Draw* bound = nullptr;
        for (const auto& band : cutout_runs_)
            for (const auto& [d, run] : band) {
                if (!bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, depth_pipeline_);
                if (d != bound) bind_draw(cmd, *d, kDepthOnlyFlags, time_ms);
                bound = d;
                vkCmdDrawIndexed(cmd, run.index_count, run.instance_count, run.first_index, 0, run.instance);
                if (counted == Counted::Depth) depth_sum_ += run.triangles();
            }
    };
    ZoneLod shown = lod();
    shown.ground_levels = cell_levels_;
    if (only_cutouts) {
        const auto seen = [&](const Chunk& c) { return box_in_frustum(frustum, Box{c.box_min, c.box_max}); };
        if (!near_first) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, depth_pipeline_);
        for (const auto& d : draws_) {
            if (!in_prepass_round(d, false, cut)) continue;
            if (near_first)
                zone_band_runs(d, chunks_, shown, kSceneLod, camera_pos, seen, cutout_runs_);
            else
                draw_chunks(cmd, d, Counted::None, seen, [&] { bind_draw(cmd, d, kDepthOnlyFlags, time_ms); }, kSceneLod);
        }
        draw_bands(Counted::None);
        cutouts_drawn_ = true;
        return;
    }
    depth_sum_ = 0;
    early_ = start_early(frame);
    late_pending_ = false;
    for (auto& d : draws_) d.wrote_depth = d.skipped = false;
    const std::uint64_t result = early_stale() ? stale_result_ : visibility_ ? visibility_->collect(frame).frame : 0;
    // The solid draws first, so more of the cut-outs behind them fail the depth test before they are shaded.
    const auto draw_pass = [&](bool solid, VkPipeline pipeline) {
        bool bound = false;
        for (auto& d : draws_) {
            if (!in_prepass_round(d, solid, cut)) continue;
            const auto seen = [&](const Chunk& c) {
                if (!box_in_frustum(frustum, Box{c.box_min, c.box_max})) return false;
                // index_count 0: draw_chunks' test of the whole draw, not a block.
                if (!early_ || c.index_count == 0) return true;
                const auto chunk = static_cast<std::size_t>(&c - chunks_.data());
                if (early_block(last_seen_[chunk], result)) {
                    early_bits_[chunk / 32] |= 1u << (chunk % 32);
                    return true;
                }
                // Left out, but sent: the culling choice weighs all in view. The colour pass issues this draw's list.
                const std::uint8_t level = c.cell != kNoGroundCell ? cell_levels_[c.cell] : std::uint8_t{0};
                const std::uint32_t indices = level > 0 ? c.coarse[level - 1].count : c.index_count;
                depth_sum_ += std::uint64_t{indices / 3} * c.instance_count;
                d.wrote_depth = d.skipped = late_pending_ = true;
                return false;
            };
            if (near_first && !solid) {
                const auto any = [&](const Chunk& c) {
                    const bool drawn = seen(c);
                    if (drawn && c.index_count != 0) d.wrote_depth = true;
                    return drawn;
                };
                zone_band_runs(d, chunks_, shown, kSceneLod, camera_pos, any, cutout_runs_);
                continue;
            }
            draw_chunks(cmd, d, Counted::Depth, seen, [&] {
                if (!bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                bound = true;
                d.wrote_depth = true;
                bind_draw(cmd, d, kDepthOnlyFlags, time_ms);
            }, kSceneLod);
        }
    };
    draw_pass(true, depth_solid_pipeline_);
    draw_pass(false, depth_pipeline_);
    draw_bands(Counted::Depth);
    depth_load_ = {depth_sum_, std::uint64_t{frame.extent.width} * frame.extent.height};
    depth_drawn_ = true;
}

void ZoneRenderer::draw_depth_late(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                                   const game::ViewDistance& view, double time_seconds) {
    if (!late_pending_) return;
    const core::profile::Zone zone("zone depth late");
    late_pending_ = false;
    VkCommandBuffer cmd = frame.cmd;
    const std::uint64_t time_ms = begin_draw(frame, view_proj, camera_pos, view, time_seconds);
    const Frustum frustum = frustum_from(view_proj);
    const bool cut = isometric_cut();
    // Without this frame's test (cull_opaque could not run) every block left out is drawn.
    const bool tested = visibility_frame_ == vk_.frames_begun();
    const auto draw_pass = [&](bool solid, VkPipeline pipeline) {
        bool bound = false;
        for (const Draw& d : draws_) {
            if (!d.skipped || !in_prepass_round(d, solid, cut)) continue;
            const auto bind = [&] {
                if (!bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                bound = true;
                bind_draw(cmd, d, kDepthOnlyFlags, time_ms);
            };
            if (tested) {
                bind();
                drawn_.calls += visibility_->draw_late(frame, d.first_chunk, d.chunk_count);
                continue;
            }
            const auto left_out = [&](const Chunk& c) {
                return box_in_frustum(frustum, Box{c.box_min, c.box_max}) &&
                       (c.index_count == 0 || !early_drawn(static_cast<std::size_t>(&c - chunks_.data())));
            };
            draw_chunks(cmd, d, Counted::None, left_out, bind, kSceneLod);
        }
    };
    draw_pass(true, depth_solid_pipeline_);
    draw_pass(false, depth_pipeline_);
}

void ZoneRenderer::share_light_grid(FrameInfo& frame, [[maybe_unused]] const glm::mat4* scene_view) {
    update_light_grid(frame.frame_slot);
#ifdef HAILSTONE_METAL_MODULE
    // Same lifetime and flush as the per-slot shadow entries. Isolated actor previews
    // use the original light loop. Upload once before any draw using the shared grid.
    static const bool masks_enabled = !core::env("METAL_NO_LIGHT_MASKS");
    const auto entries = light_buffers_.mapped[frame.frame_slot];
    metal::LightMasks masks;
    if (masks_enabled && (!scene_view || !masks.screen(scene_.lighting, *scene_view, {frame.extent.width, frame.extent.height})))
        masks.build(scene_.lighting);
    std::memcpy(entries.data() + entries.size(), &masks, masks.bytes());
#endif
    write_lamp_shadows(frame.frame_slot);
    // The lamp constants read this frame's scene block (its lights and vision.w, as the characters' and objects'
    // lighting has them) even when the zone has nothing to draw, so no begin_draw writes it.
    write_scene_block(frame.frame_slot);
    compute_lamp_constants(frame);
    frame.lamp_grid = scene_sets_[frame.frame_slot];
    particle_lamps_.set_strength(scene_.lighting.vision.w);
    frame.particle_lamps = particle_lamps_.grid.width ? &particle_lamps_ : nullptr;
    frame.shadowed_lamps = lamp_shadow_written_[frame.frame_slot];
}

void ZoneRenderer::update_light_grid(std::uint32_t frame_slot) {
    // This slot's fence has completed. Update once before its first draw, never a set still in use.
    if (light_grid_dirty_[frame_slot]) {
        // Bindings 1 to 3 the grid, 5 and 6 this frame's lamp shadow entries and lamp constants.
        constexpr std::array<std::uint32_t, 5> kBindings{1, 2, 3, kLampShadowBinding, kLampConstantsBinding};
        const std::array<const Buffer*, kBindings.size()> sources{
            &light_buffers_.grid[0], &light_buffers_.grid[1], &light_buffers_.grid[2],
            &light_buffers_.shadows[frame_slot], &light_buffers_.constants[frame_slot]};
        std::array<VkDescriptorBufferInfo, kBindings.size()> buffers{};
        std::array<VkWriteDescriptorSet, kBindings.size()> writes{};
        for (std::uint32_t i = 0; i < writes.size(); ++i) {
            buffers[i] = {sources[i]->buffer, 0, VK_WHOLE_SIZE};
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = scene_sets_[frame_slot];
            writes[i].dstBinding = kBindings[i];
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &buffers[i];
        }
        vkUpdateDescriptorSets(vk_.device(), static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
        light_grid_dirty_[frame_slot] = false;
    }
}

void ZoneRenderer::create_lamp_shadows(ZoneLightBuffers& buffers, std::size_t lights) {
    // One entry per light (at least one, for a zone without lights), each frame in flight its own, all none.
    const std::size_t count = std::max<std::size_t>(lights, 1);
    for (std::size_t i = 0; i < buffers.shadows.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = count * sizeof(std::int32_t);
#ifdef HAILSTONE_METAL_MODULE
        bi.size += sizeof(metal::LightMasks);
#endif
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &buffers.shadows[i].buffer,
                                      &buffers.shadows[i].allocation, &info),
                      buffers.shadows[i].buffer, "create the zone's lamp shadow entries");
        buffers.shadows[i].size = bi.size;
        buffers.mapped[i] = std::span(static_cast<std::int32_t*>(info.pMappedData), count);
        std::fill(buffers.mapped[i].begin(), buffers.mapped[i].end(), kNoLampShadow);
#ifdef HAILSTONE_METAL_MODULE
        static_cast<std::int32_t*>(info.pMappedData)[count] = 0;
#endif
        vk_check(vmaFlushAllocation(vk_.allocator(), buffers.shadows[i].allocation, 0, VK_WHOLE_SIZE),
                 "flush zone lamp shadows");
    }
}

void ZoneRenderer::create_lamp_constants(ZoneLightBuffers& buffers, std::size_t count) {
    // One vec4 per scene light, then kLampConstantsPerLamp per zone light (at least one light, for a zone without
    // lights), each frame in flight its own; the GPU fills it.
    for (auto& buffer : buffers.constants) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = (kMaxSceneLights + std::max<std::size_t>(count, 1) * kLampConstantsPerLamp) * sizeof(glm::vec4);
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &buffer.buffer, &buffer.allocation, nullptr),
                      buffer.buffer, "create the zone's lamp constants");
        buffer.size = bi.size;
    }
}

void ZoneRenderer::create_lamp_pipeline(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    const VkDescriptorSetLayout scene_layout = vk_.zone_scene_layout();
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &scene_layout;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &lamp_layout_), lamp_layout_, "lamp constants layout");
    PipelineShader shader(d, shader_dir / "zone_lamps.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                shader, "main", nullptr};
    ci.layout = lamp_layout_;
    check_created(make_pipeline(d, vk_.pipeline_cache(), ci, &lamp_pipeline_, "zone lamp constants"),
                  lamp_pipeline_, "lamp constants pipeline");
}

void ZoneRenderer::compute_lamp_constants(const FrameInfo& frame) {
    if (!lamp_pipeline_) return;
    // Outside any pass, before this frame's zone passes (share_light_grid); the scene block is read as it stands
    // when the frame runs, as the zone's pixels read it. Every scene light, even in a zone without lights of its own.
    vkCmdBindPipeline(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, lamp_pipeline_);
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, lamp_layout_, 0, 1,
                            &scene_sets_[frame.frame_slot], 0, nullptr);
    const auto lights = std::max(lamp_count_, static_cast<std::uint32_t>(kMaxSceneLights));
    vkCmdDispatch(frame.cmd, (lights + kLampConstantsGroup - 1) / kLampConstantsGroup, 1, 1);
    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = light_buffers_.constants[frame.frame_slot].buffer;
    barrier.size = VK_WHOLE_SIZE;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(frame.cmd, &dep);
}

void ZoneRenderer::write_lamp_shadows(std::uint32_t frame_slot) {
    lamp_shadows_.fill(scene_.lighting, light_buffers_.mapped[frame_slot], lamp_shadow_written_[frame_slot]);
    vk_check(vmaFlushAllocation(vk_.allocator(), light_buffers_.shadows[frame_slot].allocation, 0, VK_WHOLE_SIZE),
             "flush zone lamp shadows");
}

void ZoneRenderer::upload_scene(std::uint32_t frame_slot) {
    update_light_grid(frame_slot);
    write_lamp_shadows(frame_slot);
    write_scene_block(frame_slot);
    animate_instances(frame_slot);
}

void ZoneRenderer::write_scene_block(std::uint32_t frame_slot) {
    std::memcpy(scene_mapped_[frame_slot], &scene_, sizeof(scene_));
    vk_check(vmaFlushAllocation(vk_.allocator(), scene_buffers_[frame_slot].allocation, 0, sizeof(scene_)),
             "flush zone uniforms");
}

void ZoneRenderer::animate_instances(std::uint32_t frame_slot) {
    if (motions_.empty() || animated_frame_ == vk_.frames_begun()) return;
    // A frame ago: the rows written then, if this zone was drawn in the frame before; else these (no motion).
    const bool continuous = animated_frame_ != 0 && animated_frame_ + 1 == vk_.frames_begun() &&
                            motion_rows_.size() == motions_.size();
    animated_frame_ = vk_.frames_begun();
    auto* out = static_cast<ZoneMotionRow*>(motion_mapped_[frame_slot]);
    zone_motion_rows(motions_, animations_, animation_ms_, continuous, animation_poses_, motion_rows_,
                     std::span(out, (motions_.size() + 1) * 2));
    vk_check(vmaFlushAllocation(vk_.allocator(), motion_slots_[frame_slot].allocation, 0, VK_WHOLE_SIZE),
             "flush zone motion");
}

void ZoneRenderer::draw_backdrop(const FrameInfo& frame, const glm::mat4& view_proj) {
    if (!underwater_pipeline_) return;
    VkCommandBuffer cmd = frame.cmd;
    scene_.view_proj = view_proj;
    upload_scene(frame.frame_slot);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, underwater_pipeline_);
    VkDescriptorSet sets[3] = {texture_sets_[frame.frame_slot], scene_sets_[frame.frame_slot], vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 3, sets, 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

void ZoneRenderer::create_underwater_pipeline(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    PipelineShader vs(d, shader_dir / "underwater.vert.spv");
    PipelineShader fs(d, shader_dir / "underwater.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = vk_.scene_samples();
    // Reverse Z: underwater.vert emits the clear depth (0). Only uncovered samples
    // receive the background; keep their depth clear for the sky and later effects.
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_FALSE;
    dss.depthCompareOp = VK_COMPARE_OP_EQUAL;
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                        VK_COLOR_COMPONENT_A_BIT;
    // The water's colour behind everything: the camera's motion (nothing of its own).
    const SceneBlends blends = vk_.scene_blends(ba, SceneOutput::Nothing);
    const VkPipelineColorBlendStateCreateInfo cb = blends.info();
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = vk_.scene_rendering();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &dss;
    info.pColorBlendState = &cb;
    info.pDynamicState = &ds;
    info.layout = layout_;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &underwater_pipeline_, "zone underwater"),
             "vkCreateGraphicsPipelines (underwater)");
}

bool ZoneRenderer::map_moves(std::uint32_t layer) const {
    // zone_shadow.vert moves only the swaying vertices, and only with wind (lighting.glsl wind_offset).
    if (scene_.lighting.wind.z <= 0.0f) return false;
    const Box area = cover_box(scene_.lighting.cover, scene_.lighting.cover_params);
    auto moves = [&](const Draw& d) {
        if (!boxes_overlap(area, Box{d.box_min, d.box_max})) return false;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i)
            if (chunks_[i].sways && boxes_overlap(area, Box{chunks_[i].box_min, chunks_[i].box_max})) return true;
        return false;
    };
    if (layer == kCoverLayer) return moves(solid_);
    return std::any_of(draws_.begin(), draws_.end(),
                       [&](const Draw& d) { return d.liquid == Liquid::Water && moves(d); });
}

bool ZoneRenderer::water_in_view(const glm::mat4& view_proj) const {
    if (water_draws_.empty()) return false;
    const Frustum frustum = frustum_from(view_proj);
    for (const Draw* water : water_draws_) {
        const auto chunks = std::span(chunks_).subspan(water->first_chunk, water->chunk_count);
        if (water_draw_seen(frustum, show_distant_, water->distant || water->land_trees,
                            {water->box_min, water->box_max}, chunks))
            return true;
    }
    return false;
}

void ZoneRenderer::list_moving_casters() { moving_casters_ = zone_moving_casters(solid_, draws_, chunks_); }

ShadowMotion ZoneRenderer::shadow_casters_move(const Frustum& view, const glm::vec4& wind) const {
    return moving_casters_.motion(view, wind);
}

bool ZoneRenderer::set_shadow_time(double time_seconds) {
    const auto before = shadow_texture_ms_;
    shadow_texture_ms_ = static_cast<std::uint64_t>(time_seconds * 1000.0);
    return std::any_of(shadow_cutouts_.begin(), shadow_cutouts_.end(),
                       [&](const auto& cutout) { return cutout.changed(before, shadow_texture_ms_); });
}

void ZoneRenderer::draw_shadow(const FrameInfo& frame, std::uint32_t cascade) {
    if (draws_.empty() || !shadow_pipeline_) return;
    VkCommandBuffer cmd = frame.cmd;
    // The cascades in this frame's block; draw() writes it again later in the frame with the same cascades.
    upload_scene(frame.frame_slot);
    bind_geometry(cmd);
    VkDescriptorSet sets[3] = {texture_sets_[frame.frame_slot], scene_sets_[frame.frame_slot], vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 3, sets, 0, nullptr);
    // Only the chunks in the layer's view, for a cascade cut down to its scissor. A cascade's box (render/shadows.h)
    // already reaches kShadowCasterReach towards the light past its slice, for the casters out there, and the
    // pipeline clips at its ends (no depth clamp), so that volume is exactly what can land in the scissor. The cover
    // and water maps see a square of the zone round the camera, through their depth range (render/cover_map.h).
    const bool map = cascade >= kShadowCascades;
    const Frustum frustum = map ? Frustum{}
                                : frustum_from(shadow_rect_view(scene_.lighting.shadow_view_proj[cascade],
                                                                vk_.shadow_scissor(cascade), vk_.shadow_size()));
    const Box area = map ? cover_box(scene_.lighting.cover, scene_.lighting.cover_params) : Box{};
    auto seen = [&](const Chunk& c) {
        Box b{c.box_min, c.box_max};
        return map ? boxes_overlap(area, b) : box_in_frustum(frustum, b);
    };
    // Both pipelines share layout_, so the sets and the push constants stay valid across a switch. Bound only
    // for a draw with something in view.
    VkPipeline bound = VK_NULL_HANDLE;
    const auto bind = [&](bool solid) {
        const VkPipeline wanted = solid ? shadow_solid_pipeline_ : shadow_pipeline_;
        if (wanted == bound) return;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, wanted);
        bound = wanted;
    };
    // The solid casters first, a cell at a time whatever their material: they need no texture.
    if (zone_shadow_solid(cascade))
        draw_chunks(cmd, solid_, Counted::Shadow, seen, [&] {
            bind(true);
            const PushConstants pc = zone_shadow_push(nullptr, cascade, shadow_texture_ms_);
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                               &pc);
        }, LodPick{}, cascade < kShadowCascades);
    // Then the other solid ones (trunks), and the cut-outs last: a leaf behind a trunk or the ground is not shaded.
    for (const bool solid : {true, false})
        for (const auto& d : draws_) {
            if (shadow_is_solid(d.alpha_ref) != solid || !zone_shadow_draw(d, cascade)) continue;
            draw_chunks(cmd, d, Counted::Shadow, seen, [&] {
                bind(solid);
                const PushConstants pc = zone_shadow_push(&d, cascade, shadow_texture_ms_);
                vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                   sizeof(pc), &pc);
            }, zone_shadow_lod(cascade), cascade < kShadowCascades);
        }
}

void ZoneRenderer::point_reach(const glm::vec3& light, float radius, PointReach& out, bool cached) const {
    zone_point_reach(solid_, draws_, chunks_, light, radius, out, cached);
}

ZoneRenderer::PointReach ZoneRenderer::prepared_point_reach(const Prepared& p, const glm::vec3& light,
                                                             float radius, bool cached) {
    PointReach out;
    zone_point_reach(p.solid, p.draws, p.chunks, light, radius, out, cached);
    return out;
}

void ZoneRenderer::draw_point_shadow(const FrameInfo& frame, const glm::vec3& light, float radius,
                                      std::span<const PointShadowChunk> chunks, std::uint32_t face,
                                      PointShadowTouched* touched) {
    if (chunks.empty() || !point_shadow_pipeline_) return;
    // A cube can be the first shadow drawn, including indoors with the sun off. The pose is uploaded
    // once per frame, shared with the other faces, sun and color passes.
    update_light_grid(frame.frame_slot);
    animate_instances(frame.frame_slot);
    VkCommandBuffer cmd = frame.cmd;
    bind_geometry(cmd);
    const std::int32_t layer = vk_.point_shadow_layer();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      layer >= 0 ? point_shadow_layer_pipeline_ : point_shadow_pipeline_);
    const VkDescriptorSet sets[] = {texture_sets_[frame.frame_slot], scene_sets_[frame.frame_slot]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
    // The chunks in the light's reach on this face's side of it (render/zone_draw_plan.h zone_point_face_runs), the
    // texture pushed when the draw changes.
    std::uint32_t pushed = 0;
    bool any_pushed = false;
    zone_point_face_runs(
        chunks, chunks_, light, face,
        [&](std::uint32_t draw, const ZoneRun& run) {
            if (!any_pushed || pushed != draw) {
                const PushConstants pc = zone_point_shadow_push(draw == kZoneSolidDraw ? nullptr : &draws_[draw], face,
                                                                light, radius, shadow_texture_ms_,
                                                                static_cast<std::uint32_t>(std::max(layer, 0)));
                vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                   sizeof(pc), &pc);
                pushed = draw;
                any_pushed = true;
            }
            vkCmdDrawIndexed(cmd, run.index_count, run.instance_count, run.first_index, 0, run.instance);
            drawn_.shadow_triangles += run.triangles();
            ++drawn_.shadow_calls;
        },
        touched);
}

void ZoneRenderer::create_shadow_pipeline(const std::filesystem::path& shader_dir) {
    create_shadow_pipeline(shader_dir, false);
    create_shadow_pipeline(shader_dir, true);
}

void ZoneRenderer::create_shadow_pipeline(const std::filesystem::path& shader_dir, bool point) {
    VkDevice d = vk_.device();
    PipelineShader vs(d, shader_dir / (point ? "zone_point_shadow.vert.spv" : "zone_shadow.vert.spv"));
    PipelineShader fs(d, shader_dir / (point ? "zone_point_shadow.frag.spv" : "zone_shadow.frag.spv"));
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
    const VkVertexInputBindingDescription vb[] = {{0, sizeof(ZonePlaceVertex), VK_VERTEX_INPUT_RATE_VERTEX},
                                                  {1, sizeof(GpuInstance), VK_VERTEX_INPUT_RATE_INSTANCE}};
    // The light cubes track authored motions but keep the plants at rest (omit the last attribute).
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ZonePlaceVertex, position)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ZonePlaceVertex, uv)},
        {8, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row)},
        {9, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row) + sizeof(glm::vec4)},
        {10, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row) + 2 * sizeof(glm::vec4)},
        // An animated part's first motion and its vertex's node (zone_motion.glsl).
        {12, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row) + sizeof(glm::vec4)},
        {6, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ZonePlaceVertex, light_or_sway)},
        {11, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 2;
    vi.pVertexBindingDescriptions = vb;
    vi.vertexAttributeDescriptionCount = point ? 7 : 8;
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE; // thin walls and cards shadow from either side
    rs.depthBiasEnable = point ? VK_FALSE : VK_TRUE; // VkContext::begin_shadow_cascade sets it; the cubes need none
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_TRUE;
    dss.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = point ? 2 : 3;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.depthAttachmentFormat = vk_.shadow_format();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &dss;
    info.pColorBlendState = &cb;
    info.pDynamicState = &ds;
    info.layout = layout_;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, point ? &point_shadow_pipeline_ : &shadow_pipeline_, "zone shadow"),
             "vkCreateGraphicsPipelines (zone shadow)");
    // The casters' cubes keep one pipeline: their pixel shader writes the depth itself.
    if (point) {
        if (!vk_.layered_point_shadows()) return;
        PipelineShader layered(d, shader_dir / "zone_point_shadow_layer.vert.spv");
        stages[0].module = layered;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &point_shadow_layer_pipeline_, "zone shadow (layered)"),
                 "vkCreateGraphicsPipelines (zone shadow, layered)");
        return;
    }
    // shadow_is_solid: the same state without the pixel shader, so the card writes depth without launching one.
    info.stageCount = 1;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &shadow_solid_pipeline_, "zone shadow (solid)"),
             "vkCreateGraphicsPipelines (zone shadow, solid)");
}

} // namespace hailstone::render
