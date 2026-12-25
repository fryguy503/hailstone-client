#pragma once

// PortableObjects' GPU path (render/portable_objects.h): each model built as the Vulkan renderer builds it
// (render/object_build.h), its textures decoded on the file thread and uploaded with their slots, and each frame's
// rhi::Objects planned as ObjectRenderer plans its passes (render/object_plan.h).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "assets/model.h"
#include "render/light_grid.h"
#include "render/object_build.h"
#include "render/object_plan.h"
#include "render/portable_objects.h"
#include "render/rhi.h"

namespace hailstone::core { class FileWriter; }

namespace hailstone::render {

struct PortableObjects::Gpu {
    Gpu(Renderer& owner, core::FileWriter& reader);
    ~Gpu();
    Gpu(const Gpu&) = delete;
    Gpu& operator=(const Gpu&) = delete;

    // A model as built, with its buffers; `priority` this frame's (the placements'), as the draws' path ranks them.
    struct Model : ObjectModel {
        rhi::Buffer vertices, indices;
        int priority = 0;
    };
    // What the file thread hands back: the model's geometry, its mesh (for its parts; the vertices dropped) and its
    // textures decoded.
    struct Built {
        ObjectGeometry geometry;
        assets::Mesh mesh;
        std::vector<ObjectTextureSource> sources;
    };
    struct Waiting {
        std::size_t model = 0;
        assets::Mesh mesh;
        FileReader read;
    };
    struct Loading {
        std::size_t model = 0;
        std::future<Built> result;
        std::optional<Built> built; // collected, its parts waiting on a texture another model is still reading
    };

    Renderer& renderer;
    core::FileWriter& files;
    std::vector<Model> models;
    std::deque<Waiting> waiting;
    std::vector<Loading> loading;
    ObjectTextureSlots slots;
    std::unordered_set<std::string> reading; // keys reserved by a model whose textures are still on the file thread
    std::vector<rhi::Texture> textures;      // by slot, slot 0 white
    // The zone's lights (set_zone_lights): the grid, its buffers, each light's shadow entry (none here).
    std::vector<assets::PointLight> zone_lights;
    LightGrid grid;
    rhi::Buffer grid_buffers[3]{};
    std::vector<std::int32_t> lamp_shadows;
    std::size_t pending_visible = 0;

    // The frame's: the instances, their matrices, the plan, the parts and the lamp constants.
    std::vector<ObjectInstance> instances;
    std::vector<glm::mat4> matrices;
    ObjectFramePlan plan;
    std::vector<ObjectVisible> visible, blended;
    std::vector<const ObjectPrepared*> casters;
    PointCasterLists lamp_casters; // a live lamp cube's casters by face (gpu_finish)
    std::vector<rhi::ObjectPart> parts;
    std::vector<glm::vec4> lamp_constants;
    rhi::Objects objects{};

    int add(assets::Mesh mesh, FileReader read, float radius);
    // Starts the waiting models' reads, most urgent first, and installs those read.
    void advance();
    void set_zone_lights(std::span<const assets::PointLight> lights);

private:
    void start(Waiting job);
    bool install(Loading& job);
};

// The frame's rhi::Objects from the instances the last append placed (null with none drawn).
const rhi::Objects* gpu_finish(PortableObjects::Gpu& gpu, const PortableObjectsScene& scene);

} // namespace hailstone::render
