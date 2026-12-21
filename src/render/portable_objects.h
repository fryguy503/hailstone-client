#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "render/rhi.h"

namespace hailstone::core { class FileWriter; }
namespace hailstone::assets { struct Mesh; struct ZoneFire; }

namespace hailstone::render {
class Renderer;

// Movable zone objects share a mesh and textures. Only their world matrices change each frame.
class PortableObjects {
public:
    explicit PortableObjects(Renderer& renderer);
    PortableObjects(Renderer& renderer, core::FileWriter& files);
    ~PortableObjects();

    using FileReader = std::function<std::optional<std::vector<std::byte>>(std::string_view)>;
    enum class Preview : std::uint8_t { None, Allowed, Blocked };

    // The reader owns its archives. An in-flight read can finish after the zone has gone.
    int stream_model(assets::Mesh mesh, FileReader read, float radius);
    void clear_models();
    bool drawable(int handle) const;
    std::size_t visible_pending() const;

    // Place this frame's instances, then append once to advance uploads and consume the placements.
    void place(int handle, const glm::mat4& transform, Preview preview = Preview::None, bool transient = false);
    void append(std::vector<rhi::Draw>& draws, const glm::mat4& vp, const glm::vec3& eye, double seconds, bool modern = false);
    void prepared_fires(std::vector<assets::ZoneFire>& out) const;

private:
    struct Data;
    std::unique_ptr<Data> data_;
};

} // namespace hailstone::render
