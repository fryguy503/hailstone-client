#pragma once

// The CPU half of putting a character's look up, shared by the renderers (docs/graphics.md "Worker threads: characters
// and particles"): on
// worker jobs, the look's mesh dressed (assets::CharacterLibrary::dress), planned as the shaders take it (its vertices,
// parts and boxes, render/actor_parts.h) and the textures its parts name read and prepared (render/texture_prepare.h),
// each texture by one job (render/texture_claims.h); finished looks wait (render/actor_dress_queue.h) for the frame to
// put them up within its budget. Putting them up (the Vulkan renderer's buffers and texture slots, a module's uploads)
// is the renderer's: it says which textures it has up already, and installs a finished look's plan.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "assets/character.h"
#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "core/worker_pool.h"
#include "game/appearance.h"
#include "render/actor_dress_queue.h"
#include "render/actor_parts.h"
#include "render/bone_boxes.h"
#include "render/texture_claims.h"
#include "render/texture_use.h"

namespace hailstone::render {

// A texture read for the GPU: the image as it goes up as `use` (a colour texture's mips built already), or nullopt
// with the reason; the names reading it looked up in the library; and, for a texture pack's image streamed by detail,
// where its finer levels are.
struct ActorReadTexture {
    std::shared_ptr<const assets::PackMipSource> source;
    std::optional<assets::Image> image;
    TextureUse use = TextureUse::Data;
    std::string error;
    assets::CharacterLookups::Names lookups;
};

// The CPU half of putting a mesh up: its vertices as the shaders take them, its equipment's and bones' boxes, its parts
// with the textures they name, and the textures read for it so far (by ActorTextureRef::key).
struct ActorMeshPlan {
    using PartPlan = ActorPartPlan; // render/actor_parts.h
    std::vector<std::byte> vertices;
    std::vector<BoneBox> equipment;
    std::vector<BoneBox> bones;
    std::vector<PartPlan> parts;
    std::unordered_map<std::string, ActorReadTexture> textures;
};

// A new appearance built on a worker for a spawn: what it was asked for, the dressed mesh, and its plan.
struct ActorDressing {
    std::shared_ptr<const assets::CharacterModel> model;
    game::Appearance appearance;
    std::shared_ptr<const assets::CharacterMesh> mesh;
    std::optional<ActorMeshPlan> plan;
    ClaimHold held;    // the textures this job claimed: given back if it is dropped before they are installed
    int deferred = 0;  // frames it waited for a texture another job is reading
    int fetches = 0;   // times it went back to the worker for textures it missed (ActorLooks::textures_ready)
    bool applied = false; // the first subscriber already paid for this install
    std::optional<std::uint64_t> deferred_frame; // a crowd waiting for a texture counts once per frame
};

// Equipment vertices in the input space of each bone they follow (held items: the mesh's vertices from
// first_held_vertex), for the posed radius. Empty where a vertex cannot be bounded: the full clip bound stays.
std::vector<BoneBox> actor_equipment_boxes(const assets::CharacterMesh& mesh);
// The mesh's plan, without textures (ActorMeshPlan::textures empty).
ActorMeshPlan plan_actor_mesh(const assets::CharacterMesh& mesh);
// Reads a texture through the library's thread-safe calls (any thread). `stream`: a texture pack's images are read by
// detail (render/zone_texture_stream.h), their finer levels left in ActorReadTexture::source. `gpu_mips`: a colour
// image the GPU can build its own chain for keeps one level (prepare_texture_image); without, every level is built.
ActorReadTexture read_actor_texture(const assets::CharacterLibrary& library, const ActorTextureRef& ref, bool stream,
                                    bool gpu_mips = true);

// fn(ref) for every texture the plan's parts name; one named twice comes twice.
template <class Fn>
void for_each_actor_texture(const ActorMeshPlan& plan, Fn&& fn) {
    for (const auto& pp : plan.parts) {
        for (const auto& frame : pp.frames) fn(frame);
        if (pp.texture2) fn(*pp.texture2);
        fn(pp.normal);
        fn(pp.rough);
        if (pp.native_normal) fn(*pp.native_normal);
        if (pp.auxiliary_surface) fn(*pp.auxiliary_surface);
        if (pp.coverage) fn(*pp.coverage);
        if (pp.secondary) fn(*pp.secondary);
    }
}

// The worker's job: dresses `appearance` on `model` (or takes `cached`, a mesh the look owns already), plans it and
// reads its textures, claiming them all first. Touches nothing but `claims` and the library through its locked calls.
ActorDressing dress_actor_look(const assets::CharacterLibrary& library,
                               std::shared_ptr<const assets::CharacterModel> model, const game::Appearance& appearance,
                               std::shared_ptr<TextureClaims> claims,
                               std::shared_ptr<const assets::CharacterMesh> cached, bool stream, bool gpu_mips = true);
// The worker's job for a look that misses textures: reads `refs` into its plan.
ActorDressing fetch_actor_textures(const assets::CharacterLibrary& library, ActorDressing d,
                                   const std::vector<ActorTextureRef>& refs, bool stream, bool gpu_mips = true);

// How long a frame may spend putting finished looks up (both renderers): a look past it waits for the next frame
// (drawn as it was), and the first one of a frame is always put up. 4 ms: a quarter of a 60 Hz frame. Behind the
// loading screen nobody sees the frame that builds them, so a crowd is dressed in a few: 100 ms keeps the loading
// screen's bar moving about ten times a second, while the rest of each frame (about 10 to 20 ms in the bazaar) stays
// a small part of the time. The bazaar's 327 appearances took 12 frames of 32 each, up to 800 ms a frame.
inline constexpr double kLookBuildBudgetMs = 4.0;
inline constexpr double kLoadingLookBuildBudgetMs = 100.0;

// The looks a renderer asks for and their jobs: the queue, its worker (started on first use) and helpers, the
// texture claims, and what a finished look does about textures it still misses.
class ActorLooks {
public:
    using Ready = ActorDressQueue<ActorDressing>::Ready;
    // Whether the renderer has the texture of a key up (it reads it no more).
    using Installed = std::function<bool(const std::string& key)>;

    explicit ActorLooks(std::shared_ptr<const assets::CharacterLibrary> library);
    ~ActorLooks();
    ActorLooks(const ActorLooks&) = delete;
    ActorLooks& operator=(const ActorLooks&) = delete;

    // Texture packs' images read by detail from now on (see read_actor_texture).
    void set_stream(bool stream) { stream_ = stream; }
    bool stream() const { return stream_; }
    // Whether the GPU builds a plain colour image's chain (see read_actor_texture); a module that takes images as
    // they are (rhi::Device::image) needs every level built: false.
    void set_gpu_mips(bool gpu_mips) { gpu_mips_ = gpu_mips; }

    // The queue is made by the first request; `seed` is called then, with the new claims, to mark the textures the
    // renderer has up already (kept from the last zone).
    bool started() const { return queue_ != nullptr; }
    void start(const std::function<void(TextureClaims&)>& seed);
    // Asks a worker for `id`'s appearance (start first); supersedes `id`'s request before. `cached`: a mesh the look
    // owns already, whose GPU copy alone was dropped.
    void request(std::uint32_t id, const std::shared_ptr<const assets::CharacterModel>& model,
                 const game::Appearance& appearance, core::JobPriority priority,
                 std::shared_ptr<const assets::CharacterMesh> cached);
    // The appearances the workers finished since the last call join ready().
    void poll() {
        if (queue_) queue_->poll();
    }
    void cancel(std::uint32_t id) {
        if (queue_) queue_->cancel(id);
    }
    // Whether `id` has a request queued, running or done, raising its priority; false with none.
    bool pending(std::uint32_t id, core::JobPriority priority) {
        return queue_ && queue_->prioritize_pending(id, priority);
    }
    // Finished looks by spawn, waiting for the frame to install them.
    Ready& ready() { return ready_; }
    const Ready& ready() const { return ready_; }

    // Behind the loading screen (`loading`) some of the frame's workers dress too (dress_helper_count of
    // core::workers); in play only the queue's own thread does.
    void set_helpers(bool loading);
    // Stops the queue (waiting for the appearance being built) and forgets what it finished.
    void stop();
    void wait_idle() { // tests: returns once the queue's own thread has nothing left
        if (queue_) queue_->wait_idle();
    }
    // The texture claims (null before start, or after drop_claims): the renderer marks a texture installed when it
    // has its slot, evicted when it frees it.
    TextureClaims* claims() { return claims_.get(); }
    void drop_claims() { claims_.reset(); }

    // What a finished look does about the textures it needs that are neither up (`installed`) nor in its plan
    // (dress_step): Install, all there; Wait, another job has them, look again next frame (`frame` marks d as having
    // waited this frame); Fetching, sent back to a worker for them, `d` moved from.
    enum class Step { Install, Wait, Fetching };
    Step textures_ready(std::uint32_t id, ActorDressing& d, core::JobPriority priority, std::uint64_t frame,
                        const Installed& installed);

private:
    struct Missing {
        std::vector<ActorTextureRef> unclaimed, claimed; // claimed: pending with another job
    };
    Missing missing_textures(const ActorMeshPlan& plan, const Installed& installed) const;

    std::shared_ptr<const assets::CharacterLibrary> library_;
    bool stream_ = false;
    bool gpu_mips_ = true;
    unsigned helpers_ = 0;
    std::shared_ptr<TextureClaims> claims_;
    Ready ready_;
    // Its jobs hold their own references (the library, the model, the claims), never this object's.
    std::unique_ptr<ActorDressQueue<ActorDressing>> queue_;
};

} // namespace hailstone::render
