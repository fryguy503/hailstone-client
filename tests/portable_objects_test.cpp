#include <doctest/doctest.h>

#include <array>
#include <atomic>
#include <future>
#include <memory>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/model.h"
#include "core/byte_io.h"
#include "core/file_writer.h"
#include "render/portable_objects.h"
#include "render/renderer.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

struct Recorder {
    std::uint64_t next = 1;
    int buffers = 0;
    std::unordered_map<std::uint64_t, std::array<std::uint8_t, 4>> textures;
    rhi::Device device{
        this,
        [](void* self, rhi::BufferKind, const void*, std::uint64_t, rhi::Error&) {
            auto& owner = *static_cast<Recorder*>(self);
            ++owner.buffers;
            return rhi::Buffer{owner.next++};
        },
        [](void* self, std::uint32_t, std::uint32_t, const std::uint8_t* p, rhi::Error&) {
            auto& owner = *static_cast<Recorder*>(self);
            const auto id = owner.next++;
            owner.textures[id] = {p[0], p[1], p[2], p[3]};
            return rhi::Texture{id};
        },
        [](void* self, rhi::Buffer) { --static_cast<Recorder*>(self)->buffers; },
        [](void* self, rhi::Texture t) { static_cast<Recorder*>(self)->textures.erase(t.id); },
        [](void*, const rhi::Frame&, rhi::Error&) { return rhi::Status::Ok; }
    };
};

constexpr rhi::Backend backend{
    rhi::kAbi, sizeof(rhi::Backend), "objects",
    [](const rhi::DeviceOptions& opts, rhi::Error&) { return &static_cast<Recorder*>(opts.sdl_window)->device; },
    [](rhi::Device*) {}, rhi::Surface::Native
};

assets::Mesh triangle() {
    assets::Mesh mesh;
    mesh.vertices.resize(3);
    mesh.vertices[1].position.x = 0.5f;
    mesh.vertices[2].position.y = 0.5f;
    mesh.indices = {0, 1, 2};
    mesh.parts.push_back({0, 3, 0});
    auto& material = mesh.materials.emplace_back();
    material.frames = {"fixture_a.tga", "fixture_b.tga"};
    material.frame_delay_ms = 100;
    return mesh;
}

std::vector<std::byte> pixel(std::string_view name) {
    ByteWriter writer;
    writer.zeros(2);
    writer.le<std::uint8_t>(2); // truecolour TGA
    writer.zeros(9);
    writer.le<std::uint16_t>(1);
    writer.le<std::uint16_t>(1);
    writer.le<std::uint8_t>(32);
    writer.le<std::uint8_t>(8);
    writer.le<std::uint8_t>(10);
    writer.le<std::uint8_t>(20);
    writer.le<std::uint8_t>(name == "fixture_a.tga" ? 30 : 50);
    writer.le<std::uint8_t>(0);
    return writer.take();
}

constexpr float clear[4]{0, 0, 0, 1};
const glm::mat4 identity(1.0f);

} // namespace

TEST_CASE("Portable objects publish one mesh after asynchronous reads, animate, cull and release by zone") {
    Recorder recorder;
    Renderer renderer(RendererModule::builtin(backend, "objects"), {.sdl_window = &recorder});
    core::FileWriter files;
    PortableObjects objects(renderer, files);
    auto worker_reads = std::make_shared<std::atomic<int>>(0);
    const auto handle = objects.stream_model(triangle(), [worker_reads, &files](std::string_view name) {
        if (files.on_reader_thread()) ++*worker_reads;
        return pixel(name);
    }, 1);
    REQUIRE(handle >= 0);
    std::vector<rhi::Draw> draws;
    const auto frame = [&](double seconds) {
        draws.clear();
        objects.place(handle, identity);
        objects.place(handle, glm::translate(identity, glm::vec3(0.5f, 0, 0)));
        objects.place(handle, glm::translate(identity, glm::vec3(5, 0, 0)));
        objects.append(draws, identity, glm::vec3(0), seconds);
    };
    frame(0);
    CHECK(draws.empty());
    CHECK_FALSE(objects.drawable(handle));
    CHECK(objects.visible_pending() == 1);
    files.read([] {}).get();
    frame(0);
    REQUIRE(draws.size() == 2);
    CHECK(objects.visible_pending() == 0);
    CHECK(objects.drawable(handle));
    CHECK(worker_reads->load() == 2);
    CHECK(recorder.buffers == 2);
    CHECK(draws[0].vertices.id == draws[1].vertices.id);
    CHECK(draws[0].texture.id == draws[1].texture.id);
    CHECK(draws[1].transform[12] == 0.5f);
    CHECK(draws[0].blend == rhi::Blend::Opaque);
    const auto first = draws[0].texture;
    CHECK(renderer.present(100, 100, draws, clear));
    frame(0.15);
    REQUIRE(draws.size() == 2);
    CHECK(draws[0].texture.id != first.id);
    frame(0.25);
    REQUIRE(draws.size() == 2);
    CHECK(draws[0].texture.id == first.id);
    objects.clear_models();
    CHECK_FALSE(objects.drawable(handle));
    CHECK_FALSE(renderer.has_texture(first));
    CHECK(recorder.buffers == 0);
    CHECK(recorder.textures.empty());
}

TEST_CASE("Portable objects preserve cutout coverage on previews, reject bad parts and forget queued reads") {
    Recorder recorder;
    Renderer renderer(RendererModule::builtin(backend, "objects"), {.sdl_window = &recorder});
    core::FileWriter files;
    PortableObjects objects(renderer, files);
    auto mesh = triangle();
    mesh.indices[2] = 3;
    CHECK(objects.stream_model(mesh, pixel, 1) == -1);
    mesh.indices[2] = 2;
    mesh.materials[0].blend = assets::BlendMode::Masked;
    mesh.materials[0].frames.resize(1);
    const auto handle = objects.stream_model(mesh, pixel, 1);
    REQUIRE(handle >= 0);
    std::vector<rhi::Draw> draws;
    const auto preview = [&] {
        draws.clear();
        objects.place(handle, identity, PortableObjects::Preview::Blocked);
        objects.append(draws, identity, glm::vec3(0), 0);
    };
    preview();
    files.read([] {}).get();
    preview();
    REQUIRE(draws.size() == 1);
    CHECK(draws[0].blend == rhi::Blend::Cutout);
    REQUIRE(recorder.textures.size() == 2);
    for (const auto& entry : recorder.textures) CHECK(entry.second[3] == 0);
    objects.clear_models();

    // A queued read should expire without entering the old zone's provider.
    std::promise<void> release;
    auto blocked = files.read([wait = release.get_future()] { wait.wait(); });
    auto reads = std::make_shared<std::atomic<int>>(0);
    const auto queued = objects.stream_model(mesh, [reads](std::string_view name) {
        ++*reads;
        return pixel(name);
    }, 1);
    objects.place(queued, identity);
    objects.append(draws, identity, glm::vec3(0), 0);
    objects.clear_models();
    release.set_value();
    blocked.get();
    files.read([] {}).get();
    CHECK(reads->load() == 0);
    CHECK(objects.visible_pending() == 0);
    CHECK(recorder.textures.empty());
}
