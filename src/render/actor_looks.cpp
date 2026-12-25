#include "render/actor_looks.h"

#include <iterator>
#include <string_view>
#include <unordered_set>
#include <utility>

#include "assets/mesh_tangents.h"
#include "core/profile.h"
#include "render/texture_prepare.h"

namespace hailstone::render {

std::vector<BoneBox> actor_equipment_boxes(const assets::CharacterMesh& mesh) {
    if (!(mesh.held_reach > 0.0f) || mesh.first_held_vertex >= mesh.vertices.size()) return {};
    // Empty where a vertex cannot be bounded: the full clip bound stays.
    return bone_boxes(std::span(mesh.vertices).subspan(mesh.first_held_vertex));
}

ActorMeshPlan plan_actor_mesh(const assets::CharacterMesh& mesh) {
    ActorMeshPlan plan;
    plan.equipment = actor_equipment_boxes(mesh);
    plan.bones = bone_boxes(mesh.vertices);
    plan.vertices = actor_vertex_bytes(mesh);
    plan.parts = plan_actor_parts(mesh);
    return plan;
}

ActorReadTexture read_actor_texture(const assets::CharacterLibrary& library, const ActorTextureRef& ref, bool stream,
                                    bool gpu_mips) {
    ActorReadTexture t;
    {
        assets::CharacterLookups rec; // what the image depends on, for the next zone (ActorRenderer::adopt)
        const std::string_view archive = ref.item_archive ? *ref.item_archive : std::string_view{};
        if (ref.environment) {
            if (auto data = library.read_file(ref.name, archive)) t.image = assets::decode_environment_as_octahedral(*data);
            if (!t.image) t.error = "missing or invalid environment map";
        } else if (stream && ref.map && !ref.name.starts_with("layers:") && assets::texture_maps_possible()) {
            assets::PackMipSource source;
            t.image = assets::decode_texture_map(ref.name, library.read_file(ref.name, archive), *ref.map, true, {}, &source);
            if (source.drop) t.source = std::make_shared<assets::PackMipSource>(std::move(source));
        } else if (stream && !ref.map && ref.use == TextureUse::OpaqueColor && !ref.masked &&
                   !ref.name.starts_with("layers:")) {
            auto data = library.read_file(ref.name, archive);
            assets::PackMipSource source;
            t.image = assets::decode_game_texture(ref.name, data, {.wld_bmp_rows = true}, &t.error, {}, nullptr, &source);
            if (source.drop) t.source = std::make_shared<assets::PackMipSource>(std::move(source));
        } else {
            t.image = ref.map ? library.texture_map(ref.name, *ref.map, archive)
                              : library.texture(ref.name, ref.masked, &t.error, archive);
        }
        t.lookups = rec.names();
    }
    t.use = ref.map ? TextureUse::Data : ref.use;
    // UploadBatch::texture's CPU half, here: on the worker, the decoding and the mips stay off the main thread.
    if (t.image)
        if (auto prepared = prepare_texture_image(*t.image, t.use, gpu_mips)) {
            t.image = std::move(prepared);
            t.use = TextureUse::Data;
        }
    return t;
}

ActorDressing dress_actor_look(const assets::CharacterLibrary& library,
                               std::shared_ptr<const assets::CharacterModel> model, const game::Appearance& appearance,
                               std::shared_ptr<TextureClaims> claims,
                               std::shared_ptr<const assets::CharacterMesh> cached, bool stream, bool gpu_mips) {
    core::profile::Steps steps;
    steps.next("character dress");
    ActorDressing d;
    d.held = ClaimHold(std::move(claims));
    d.model = std::move(model);
    d.appearance = appearance;
    // Texture capacity recovery may have dropped only the GPU copy. Keep the exact mesh the look
    // already owns, including a fallback body that the library's dress cache does not hold.
    d.mesh = cached ? std::move(cached) : library.dress(*d.model, appearance);
    if (!d.mesh) {
        // A failed appearance still gets the model's default body. Preparing even that body can read a
        // full set of textures, so do it here, never as a side effect of posing an actor on the frame.
        auto body = d.model->default_mesh();
        assets::add_character_tangents(*d.model, body);
        d.mesh = std::make_shared<const assets::CharacterMesh>(std::move(body));
    }
    d.plan = plan_actor_mesh(*d.mesh);
    steps.next("character textures");
    std::vector<const ActorTextureRef*> refs;
    std::vector<std::string> keys;
    auto need = [&](const ActorTextureRef& ref) {
        refs.push_back(&ref);
        keys.push_back(ref.key());
    };
    for_each_actor_texture(*d.plan, need);
    // All claimed before the first is read (ClaimHold::claim_all): other jobs run beside this one.
    for (const std::size_t i : d.held.claim_all(keys))
        d.plan->textures.emplace(std::move(keys[i]), read_actor_texture(library, *refs[i], stream, gpu_mips));
    return d;
}

ActorDressing fetch_actor_textures(const assets::CharacterLibrary& library, ActorDressing d,
                                   const std::vector<ActorTextureRef>& refs, bool stream, bool gpu_mips) {
    const core::profile::Zone timed("character textures again");
    std::vector<std::string> keys;
    keys.reserve(refs.size());
    for (const auto& ref : refs) keys.push_back(ref.key());
    // Claimed where they can be, so later jobs leave them to this one. One claimed elsewhere is read all the same: this
    // look waited for it long enough, or it was free a moment ago. Whichever is installed first gets the slot.
    d.held.claim_all(keys);
    for (std::size_t i = 0; i < refs.size(); ++i)
        d.plan->textures.emplace(std::move(keys[i]), read_actor_texture(library, refs[i], stream, gpu_mips));
    return d;
}

ActorLooks::ActorLooks(std::shared_ptr<const assets::CharacterLibrary> library) : library_(std::move(library)) {}

ActorLooks::~ActorLooks() { stop(); }

void ActorLooks::start(const std::function<void(TextureClaims&)>& seed) {
    if (queue_) return;
    claims_ = std::make_shared<TextureClaims>();
    if (seed) seed(*claims_);
    queue_ = std::make_unique<ActorDressQueue<ActorDressing>>(ready_);
    queue_->set_helpers(helpers_);
}

void ActorLooks::request(std::uint32_t id, const std::shared_ptr<const assets::CharacterModel>& model,
                         const game::Appearance& appearance, core::JobPriority priority,
                         std::shared_ptr<const assets::CharacterMesh> cached) {
    if (!queue_) start({});
    // The job holds its own references (the library, the model, the claims), never the renderer's.
    queue_->submit(id, model, appearance,
                   [library = library_, model, appearance, claims = claims_, cached, stream = stream_,
                    gpu_mips = gpu_mips_] {
                       return dress_actor_look(*library, model, appearance, claims, cached, stream, gpu_mips);
                   },
                   priority);
}

void ActorLooks::set_helpers(bool loading) {
    const core::WorkerPool* pool = core::workers();
    helpers_ = loading && pool ? dress_helper_count(pool->workers()) : 0;
    if (queue_) queue_->set_helpers(helpers_);
}

void ActorLooks::stop() {
    queue_.reset(); // joins its worker and waits for its helpers
    ready_.clear();
}

ActorLooks::Missing ActorLooks::missing_textures(const ActorMeshPlan& plan, const Installed& installed) const {
    Missing missing;
    std::unordered_set<std::string> seen;
    for_each_actor_texture(plan, [&](const ActorTextureRef& ref) {
        std::string key = ref.key();
        if (installed(key) || plan.textures.contains(key)) return;
        const bool claimed = claims_ && claims_->pending(key);
        if (seen.insert(std::move(key)).second) (claimed ? missing.claimed : missing.unclaimed).push_back(ref);
    });
    return missing;
}

ActorLooks::Step ActorLooks::textures_ready(std::uint32_t id, ActorDressing& d, core::JobPriority priority,
                                            std::uint64_t frame, const Installed& installed) {
    Missing missing = missing_textures(*d.plan, installed);
    switch (dress_step(!missing.unclaimed.empty(), !missing.claimed.empty(), d.deferred, d.fetches)) {
    case DressStep::Install: return Step::Install;
    case DressStep::Wait:
        ++d.deferred;
        d.deferred_frame = frame;
        return Step::Wait;
    case DressStep::Fetch: break;
    }
    ++d.fetches;
    auto refs = std::move(missing.unclaimed);
    if (d.deferred >= kMaxDressDefer)
        refs.insert(refs.end(), std::make_move_iterator(missing.claimed.begin()),
                    std::make_move_iterator(missing.claimed.end()));
    queue_->redo(id, [library = library_, look = std::make_shared<ActorDressing>(std::move(d)), refs = std::move(refs),
                      stream = stream_, gpu_mips = gpu_mips_] {
        return fetch_actor_textures(*library, std::move(*look), refs, stream, gpu_mips);
    }, priority);
    return Step::Fetching;
}

} // namespace hailstone::render
