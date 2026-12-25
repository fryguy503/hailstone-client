#pragma once

// The particle textures a renderer puts up, found, read, decoded and prepared on a loader thread rather than in the
// frame (a new spell effect's first cast read, decoded and averaged its textures on the main thread), and the slots
// they draw with: shared by the Vulkan renderer (render::ParticleRenderer) and the modules' (render::PortableParticles),
// which only put the finished images up. Kept apart from the GPU so it is tested.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "assets/texture.h"
#include "core/latest_jobs.h"
#include "render/particle_build.h"

namespace hailstone { class GameDir; }
namespace hailstone::assets { struct EmitterDefinition; }
namespace hailstone::game { class ParticleSystem; }

namespace hailstone::render {

struct ParticleTextureFrame {
    std::string_view texture;
    glm::uvec2 grid{1};
    std::uint32_t atlas_frame = 0;
};

// EDD frames occupy cells of one texture; WLD sprites supply a separate whole bitmap per frame.
ParticleTextureFrame particle_texture_frame(const assets::EmitterDefinition& definition, std::uint32_t frame);

// Whether the last decoded row goes on the quad's top edge. A zone can draw both WLD clouds and EDD effects.
bool particle_rows_bottom_up(const assets::EmitterDefinition& definition, bool bmp);

struct LoadedParticleTexture {
    std::optional<assets::Image> image; // as decoded; nullopt when no folder has it or it does not decode
    glm::vec3 color{1.0f};              // ParticleRenderer::texture_color
    bool bmp = false;                  // original bytes, even when a pack replaces the image
    bool levels_final = false;         // the image goes up unchanged (prepare_particle_levels)
};

// The texture `name` (lower case): `zone_bytes` (the zone's archives' copy) when given, else the first of the game
// folder's SpellEffects/, EnvEmitterEffects/ and ActorEffects/ that has the file; the first source that has it is the
// one used, decoded or not. Its colour is the mean of rgb x alpha, scaled so the brightest channel is 1.
// An entirely black or transparent texture contributes no light.
LoadedParticleTexture load_particle_texture(const std::string& name, std::optional<std::vector<std::byte>> zone_bytes,
                                            const GameDir& game);

// ParticleRenderer's slot for a texture that no source has, that does not decode, or that came past its texture limit.
inline constexpr std::uint32_t kMissingParticleTexture = 0xffffffffu;

// The slot ParticleRenderer::prepare gives a texture that came back from the loader, `textures` (the white one
// included) being up already: the next one when it decoded and there is room under `max_textures`, else
// kMissingParticleTexture.
std::uint32_t particle_upload_slot(bool decoded, std::size_t textures, std::uint32_t max_textures);

// The slot a particle frame's texture `name` (lower case) draws with, from the slots put up (kMissingParticleTexture
// for none) and the names still loading; nullopt when its particles are not drawn. Only a texture put up draws: one
// still loading is not drawn yet, and one that is missing, that came past the texture limit (Hailstone's own cap), or
// whose name is empty is never drawn. The RoF2 client draws nothing for a texture it cannot load: EQGraphicsDX9's
// particle batch draw @0x10071b90 tries SpellEffects\, EnvEmitterEffects\ and ActorEffects\, then a resource
// already loaded under that name, and otherwise clears the batch's enabled byte and skips its DrawIndexedPrimitive
// (spell effect 226's impact emitter 1351 names spear2.dds, which no install has, and puts no square on the caster;
// six spellsnew.edd records have an empty name).
std::optional<std::uint32_t> particle_texture_slot(const std::string& name,
                                                   const std::unordered_map<std::string, std::uint32_t>& slots,
                                                   const std::unordered_set<std::string>& loading);

// How the loader leaves a texture's image for the renderer to put up.
enum class ParticleLevels {
    GpuBuilds, // the mip levels it is drawn with, but a colour image without levels of its own keeps one: the GPU
               // builds them (the Vulkan renderer, where gpu_builds_mips)
    All,       // every level built on the CPU, as the image goes up unchanged (a module's rhi::Device::image)
    FirstRgba8 // level zero alone, as RGBA8 (a module's particles drawn as its own draws, rhi::Device::texture)
};

// The CPU half of a particle texture's upload, for the loader's job: its image gets the mip levels it is drawn with
// (prepare_texture_image), so putting it up only copies them. levels_final stays false for an image without levels of
// its own that needs none from the CPU: the GPU builds them, where `gpu_mips` allows that (gpu_builds_mips).
void prepare_particle_levels(LoadedParticleTexture& texture, bool gpu_mips);
void prepare_particle_texture(LoadedParticleTexture& texture, ParticleLevels levels);

// The textures one particle layer asks for, the thread loading them (load_particle_texture, then
// prepare_particle_texture) and the slots they came up in: slot 0 is the renderer's white texture, the others
// numbered as they come up, to the limit; a texture that no source has, that does not decode or that came past the
// limit has none, and its particles are not drawn (particle_texture_slot). Names are matched without case. The
// owner's thread calls everything; the game folder outlives this object (its loader's jobs read it).
class ParticleTextures {
public:
    // A source tried before the game folder's effect folders (load_particle_texture's `zone_bytes`).
    using Reader = std::function<std::optional<std::vector<std::byte>>(const std::string&)>;

    explicit ParticleTextures(const GameDir& game, std::uint32_t max_slots = kMaxParticleTextures);
    ~ParticleTextures();
    ParticleTextures(const ParticleTextures&) = delete;
    ParticleTextures& operator=(const ParticleTextures&) = delete;

    // The slots at most (the white one's included); for those that come up from now on.
    void set_max_slots(std::uint32_t max_slots) { max_slots_ = max_slots; }
    // How the textures asked for from now on are prepared.
    void set_levels(ParticleLevels levels) { levels_ = levels; }
    // Forgets every texture, so each is asked for again through `reader` (the same name may be another image in the
    // next zone): those loading are dropped, even a job already running, and the slots begin again at 1 (the owner
    // frees what it put up). With `any_thread` (a reader safe on any thread, such as
    // assets::CharacterLibrary::read_file) it is called in the loader's job, so a read waiting on its source never
    // holds up a frame; otherwise when the texture is asked for, on the owner's thread.
    void set_reader(Reader reader, bool any_thread);

    // Asks for the textures of every definition with a live emitter (each definition once a call, not once an
    // emitter: emitters share definitions by the hundred) that are neither up nor loading.
    void request(const game::ParticleSystem& particles);
    // The textures the loader has finished: put(slot, name, texture) for each that gets a slot, in slot order, to put
    // its image up as that slot. False when none had finished.
    template <class Put>
    bool install(Put&& put) {
        if (!loader_) return false;
        auto done = loader_->take();
        for (auto& [name, texture] : done)
            if (const std::uint32_t at = record(name, texture); at != kMissingParticleTexture) put(at, name, texture);
        return !done.empty();
    }
    void wait_idle() { // offline tools and tests
        if (loader_) loader_->wait_idle();
    }

    // The slot `name`'s particles draw with (particle_texture_slot); nullopt when they are not drawn.
    std::optional<std::uint32_t> slot(std::string_view name) const;
    // Slots given out, the white one's included.
    std::uint32_t slots() const { return next_slot_; }
    // A texture's colour, its brightest channel 1 (what its additive particles add, on average): the hue of the
    // light they give off (game::particle_lights). None until it has a slot.
    std::optional<glm::vec3> color(std::string_view name) const;

    // The definitions' looks for ParticleStreamBuilder::build: their frames' slots and flipbook grids, looked up once
    // a frame rather than once a particle. begin_looks once a frame (on the thread that builds, before its workers
    // read them), then look(definition) for any of `particles`'s definitions.
    void begin_looks(const game::ParticleSystem& particles);
    const ParticleDefinitionLook& look(std::size_t definition);

private:
    // `name` lower-cased into scratch_, valid until the next call: the per-frame lookups make no string.
    const std::string& lowered(std::string_view name) const;
    void ask(std::string_view texture);
    std::uint32_t record(const std::string& name, const LoadedParticleTexture& texture);

    const GameDir& game_;
    std::uint32_t max_slots_;
    std::uint32_t next_slot_ = 1; // slot 0: the renderer's white texture
    ParticleLevels levels_ = ParticleLevels::GpuBuilds;
    Reader reader_;
    bool reader_any_thread_ = false;
    std::unordered_map<std::string, std::uint32_t> slots_; // lower-case name -> slot (kMissingParticleTexture: none)
    std::unordered_map<std::string, glm::vec3> colors_;    // lower-case name -> color
    std::vector<std::uint8_t> bmp_;                        // by slot: decoded from a BMP (particle_rows_bottom_up)
    mutable std::string scratch_;
    // request's pass over the emitters: def_pass_[d] is the pass that last asked for definition d.
    std::vector<std::uint32_t> def_pass_;
    std::uint32_t pass_ = 0;
    const game::ParticleSystem* look_particles_ = nullptr;
    std::vector<ParticleDefinitionLook> looks_; // kept frame to frame for their memory
    // Asked for and not come back yet (lower case), and the thread loading them. Last, so it stops first: its jobs
    // use game_.
    std::unordered_set<std::string> loading_;
    std::unique_ptr<core::LatestJobs<std::string, LoadedParticleTexture>> loader_;
};

} // namespace hailstone::render
