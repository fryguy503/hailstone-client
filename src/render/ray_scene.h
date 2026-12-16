#pragma once

#include <array>
#include <cstring>
#include <stdexcept>

#include "render/gpu.h"
#include "render/pipeline_objects.h"
#include "render/vk_context.h"

namespace hailstone::render {

// One static triangle list, shared by zone lighting and the synthetic visibility test.
// Only construct after VkContext has negotiated acceleration structures and ray queries.
struct RayScene {
    explicit RayScene(VkContext& context) : vk(context) {}
    RayScene(const RayScene&) = delete;
    RayScene& operator=(const RayScene&) = delete;

    VkContext& vk;
    std::array<Buffer, 6 + VkContext::kFramesInFlight> storage{};
    std::size_t next = 0;
    VkAccelerationStructureKHR bottom{}, top{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};

    ~RayScene() {
        vk.retire([d = vk.device(), a = vk.allocator(), storage = storage, top = top, bottom = bottom,
                   pipeline = pipeline, layout = layout, pool = pool, set_layout = set_layout]() mutable {
            vkDestroyPipeline(d, pipeline, nullptr);
            vkDestroyPipelineLayout(d, layout, nullptr);
            vkDestroyDescriptorPool(d, pool, nullptr);
            vkDestroyDescriptorSetLayout(d, set_layout, nullptr);
            vkDestroyAccelerationStructureKHR(d, top, nullptr);
            vkDestroyAccelerationStructureKHR(d, bottom, nullptr);
            for (auto& b : storage) b.destroy(a);
        });
    }

    Buffer& buffer(VkDeviceSize bytes, VkBufferUsageFlags usage, const void* source = nullptr) {
        Buffer& b = storage.at(next++);
        b.size = bytes;
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = bytes;
        info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        VmaAllocationCreateInfo alloc{};
        alloc.usage = VMA_MEMORY_USAGE_AUTO;
        if (source) alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo memory{};
        vk_check(vmaCreateBuffer(vk.allocator(), &info, &alloc, &b.buffer, &b.allocation, &memory), "probe buffer");
        if (source) {
            std::memcpy(memory.pMappedData, source, bytes);
            vk_check(vmaFlushAllocation(vk.allocator(), b.allocation, 0, bytes), "probe upload");
        }
        return b;
    }

    VkDeviceAddress address(const Buffer& b) {
        VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        info.buffer = b.buffer;
        return vkGetBufferDeviceAddress(vk.device(), &info);
    }

    void build(VkAccelerationStructureKHR& result, VkAccelerationStructureGeometryKHR& shape, unsigned primitives) {
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        info.type = shape.geometryType == VK_GEOMETRY_TYPE_TRIANGLES_KHR ?
                    VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        info.geometryCount = 1;
        info.pGeometries = &shape;
        VkAccelerationStructureBuildSizesInfoKHR size{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(vk.device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                &info, &primitives, &size);
        VkPhysicalDeviceAccelerationStructurePropertiesKHR limits{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties.pNext = &limits;
        vkGetPhysicalDeviceProperties2(vk.physical_device(), &properties);
        if (primitives > limits.maxPrimitiveCount || size.accelerationStructureSize > (192ull << 20) ||
            size.buildScratchSize > (192ull << 20))
            throw std::runtime_error("Ray scene exceeds build budget");
        VkAccelerationStructureCreateInfoKHR create{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        create.type = info.type;
        create.size = size.accelerationStructureSize;
        create.buffer = buffer(create.size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR).buffer;
        check_created(vkCreateAccelerationStructureKHR(vk.device(), &create, nullptr, &result), result, "probe AS");
        info.dstAccelerationStructure = result;
        const VkDeviceSize mask = limits.minAccelerationStructureScratchOffsetAlignment - 1;
        auto& scratch = buffer(size.buildScratchSize + mask, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        info.scratchData.deviceAddress = (address(scratch) + mask) & ~mask;
        VkAccelerationStructureBuildRangeInfoKHR range{primitives, 0, 0, 0};
        const auto* ranges = &range;
        vk.immediate_submit([&](VkCommandBuffer cmd) {
            vkCmdBuildAccelerationStructuresKHR(cmd, 1, &info, &ranges);
            VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            ready.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            ready.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                 VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &ready, 0, nullptr, 0, nullptr);
        });
    }

    void geometry(std::span<const glm::vec4> vertices) {
        if (vertices.empty() || vertices.size() % 3 || vertices.size() > 3600000)
            throw std::invalid_argument("Invalid ray geometry");
        constexpr auto input = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        VkAccelerationStructureGeometryKHR mesh{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        mesh.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        auto& triangles = mesh.geometry.triangles;
        triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        triangles.vertexData.deviceAddress = address(buffer(vertices.size_bytes(), input | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, vertices.data()));
        triangles.vertexStride = sizeof(glm::vec4);
        triangles.maxVertex = static_cast<unsigned>(vertices.size() - 1);
        triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
        build(bottom, mesh, static_cast<unsigned>(vertices.size() / 3));
        VkAccelerationStructureDeviceAddressInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        info.accelerationStructure = bottom;
        VkAccelerationStructureInstanceKHR instance{};
        for (int i = 0; i < 3; ++i) instance.transform.matrix[i][i] = 1.0f;
        instance.mask = 255;
        instance.accelerationStructureReference = vkGetAccelerationStructureDeviceAddressKHR(vk.device(), &info);
        VkAccelerationStructureGeometryKHR scene{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        scene.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        scene.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
        scene.geometry.instances.data.deviceAddress = address(buffer(sizeof(instance), input, &instance));
        build(top, scene, 1);
        // The synchronous builds are complete. Retain the triangle data
        // (also sampled for bounce colours) and the two structures only.
        storage[2].destroy(vk.allocator());
        storage[3].destroy(vk.allocator());
        storage[5].destroy(vk.allocator());
    }

    void create_pipeline(const std::filesystem::path& shader_path, unsigned count, unsigned push_size);
    VkDescriptorSet bind(const Buffer& data);
};

} // namespace hailstone::render
