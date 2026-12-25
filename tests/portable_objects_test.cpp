#include <doctest/doctest.h>

#include <array>
#include <atomic>
#include <future>
#include <memory>
#include <optional>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/model.h"
#include "assets/zone_fires.h"
#include "core/byte_io.h"
#include "core/file_writer.h"
#include "render/portable_objects.h"
#include "render/renderer.h"
#include "render/scene_lighting.h"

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
    rhi::kVersion, "test", "objects",
    [](const rhi::DeviceOptions& opts, rhi::Error&) { return &static_cast<Recorder*>(opts.sdl_window)->device; },
    [](rhi::Device*) {}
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
    Renderer renderer(backend, {.sdl_window = &recorder});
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
    Renderer renderer(backend, {.sdl_window = &recorder});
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

TEST_CASE("Portable objects replace moving flame meshes in HDR and keep placement lights visual only") {
    Recorder recorder;
    Renderer renderer(backend, {.sdl_window = &recorder});
    core::FileWriter files;
    PortableObjects objects(renderer, files);
    auto mesh = triangle();
    mesh.materials[0].name = "BFIRE1_MDF";
    mesh.materials[0].blend = assets::BlendMode::Additive;
    mesh.materials[0].frames.resize(1);
    mesh.vertices[2].position.z = 1.0f;
    mesh.parts.push_back({3000, 3, 0}); // Invalid ranges cannot reach the flame box builder.
    const auto handle = objects.stream_model(std::move(mesh), pixel, 1);
    REQUIRE(handle >= 0);

    std::vector<rhi::Draw> draws;
    std::vector<assets::ZoneFire> fires;
    const auto frame = [&](bool modern) {
        draws.clear();
        fires.clear();
        objects.place(handle, glm::translate(identity, glm::vec3(0.5f, 0, 0)));
        objects.place(handle, identity, PortableObjects::Preview::Allowed);
        objects.place(handle, glm::translate(identity, glm::vec3(10, 0, 0)));
        objects.append(draws, identity, glm::vec3(0), 0, modern);
        objects.prepared_fires(fires);
    };
    frame(true);
    CHECK(fires.empty());
    files.read([] {}).get();
    frame(true);
    CHECK(draws.empty());
    REQUIRE(fires.size() == 3);
    CHECK(fires[0].base.x == 0.75f);
    CHECK(fires[0].hue == assets::FlameHue::Blue);
    CHECK(fires[0].height == doctest::Approx(1.1));
    CHECK_FALSE(fires[0].visual_only);
    CHECK(fires[1].visual_only);
    CHECK(fires[2].base.x == 10.25f); // Can illuminate the scene from outside the frustum.
    frame(false);
    CHECK(fires.empty());
    REQUIRE(draws.size() == 2);
    CHECK(draws[0].blend == rhi::Blend::Additive);
    frame(true);
    objects.clear_models();
    fires.clear();
    objects.prepared_fires(fires);
    CHECK(fires.empty());
}

TEST_CASE("Portable objects: a module that draws them gets the Vulkan renderer's build as parts") {
    struct GpuRecorder : Recorder {
        std::optional<rhi::Objects> objects;
        std::vector<rhi::ObjectPart> parts;
    } recorder;
    recorder.device.submit = [](void* self, const rhi::Frame& frame, rhi::Error&) {
        auto& owner = *static_cast<GpuRecorder*>(static_cast<Recorder*>(self));
        owner.objects = frame.objects ? std::optional<rhi::Objects>(*frame.objects) : std::nullopt;
        owner.parts.clear();
        if (frame.objects) owner.parts.assign(frame.objects->parts, frame.objects->parts + frame.objects->part_count);
        return rhi::Status::Ok;
    };
    constexpr rhi::Backend gpu_backend{
        rhi::kVersion, "test", "objects",
        [](const rhi::DeviceOptions& opts, rhi::Error&) { return &static_cast<Recorder*>(opts.sdl_window)->device; },
        [](rhi::Device*) {}, rhi::Surface::Native, rhi::kDrawsObjects};
    Renderer renderer(gpu_backend, {.sdl_window = static_cast<Recorder*>(&recorder)});
    core::FileWriter files;
    PortableObjects objects(renderer, files);
    REQUIRE(objects.draws_itself());
    const auto handle = objects.stream_model(triangle(), [](std::string_view name) { return pixel(name); }, 1);
    REQUIRE(handle >= 0);
    std::vector<rhi::Draw> draws;
    const auto place = [&] {
        draws.clear();
        objects.place(handle, identity);
        objects.place(handle, glm::translate(identity, glm::vec3(0.5f, 0, 0)), PortableObjects::Preview::Blocked);
        objects.place(handle, glm::translate(identity, glm::vec3(5, 0, 0))); // out of view
        objects.append(draws, identity, glm::vec3(0), 0);
    };
    SceneLighting lighting{};
    PortableObjectsScene scene;
    scene.lighting = &lighting;
    place();
    CHECK(draws.empty()); // never draws: the module draws the objects
    CHECK_FALSE(objects.drawable(handle));
    CHECK(objects.visible_pending() == 1);
    CHECK(objects.finish(scene) == nullptr);
    files.read([] {}).get();
    place();
    CHECK(draws.empty());
    REQUIRE(objects.drawable(handle));
    CHECK(objects.visible_pending() == 0);

    const auto* frame = objects.finish(scene);
    REQUIRE(frame);
    CHECK(frame->matrix_bytes == 3 * sizeof(glm::mat4)); // every placement has a matrix (the casters out of view too)
    REQUIRE(frame->part_count == 2);                     // the scene draws those in view
    CHECK(frame->opaque.count == 2);
    CHECK(frame->translucent.count == 0);
    CHECK(frame->texture_count == 3); // white, then the two frames
    const auto push = [&](std::uint32_t part, std::uint32_t word) { return frame->parts[part].push[word]; };
    CHECK(push(0, rhi::Objects::kPushInstance) == 0);
    CHECK(push(1, rhi::Objects::kPushInstance) == 1);
    CHECK(push(1, 31) == (2u << 2)); // the blocked preview's flags (object_flags)
    const auto first_frame = push(0, rhi::Objects::kPushTexture);
    CHECK(first_frame != 0);
    CHECK(renderer.present(100, 100, draws, clear, {}, nullptr, nullptr, nullptr, nullptr, nullptr, frame));
    REQUIRE(recorder.objects);
    CHECK(recorder.parts.size() == 2);

    // The animated texture's next frame by the clock.
    place();
    scene.seconds = 0.15;
    frame = objects.finish(scene);
    REQUIRE(frame);
    CHECK(frame->parts[0].push[rhi::Objects::kPushTexture] != first_frame);

    objects.clear_models();
    CHECK_FALSE(objects.drawable(handle));
    CHECK(recorder.buffers == 0);
    CHECK(recorder.textures.size() == 1); // the new white slot alone
}
