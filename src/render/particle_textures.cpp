#include "render/particle_textures.h"

#include <algorithm>
#include <cctype>

#include "assets/texture_overrides.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "game/particles.h"
#include "render/texture_prepare.h"

namespace hailstone::render {

ParticleTextureFrame particle_texture_frame(const assets::EmitterDefinition& definition, std::uint32_t frame) {
    if (definition.texture_frames.empty()) {
        if (definition.grid.x > 0 && definition.grid.y > 0) return {definition.texture, definition.grid, frame};
        return {definition.texture, game::flipbook_grid(definition.frames), frame};
    }
    return {definition.texture_frames[frame % definition.texture_frames.size()], glm::uvec2(1), 0};
}

bool particle_rows_bottom_up(const assets::EmitterDefinition& definition, bool bmp) {
    // Only the WLD list swaps V (EQGraphicsDX9 0x100759a0, 0x10075614). Its separate bitmaps include even a
    // single frame. Decoding a BMP already turns its bottom-origin rows upright, unlike a DDS named .bmp.
    return !definition.texture_frames.empty() && !bmp;
}

LoadedParticleTexture load_particle_texture(const std::string& name, std::optional<std::vector<std::byte>> zone_bytes,
                                            const GameDir& game) {
    LoadedParticleTexture out;
    std::optional<std::vector<std::byte>> data = std::move(zone_bytes);
    for (const char* dir : {"SpellEffects/", "EnvEmitterEffects/", "ActorEffects/"}) {
        if (data) break;
        data = game.read(std::string(dir) + name);
    }
    if (!data) return out;
    assets::TextureMapSource source;
    out.image = assets::decode_game_texture(name, data, {}, nullptr, {}, &source);
    out.bmp = source.bmp;
    if (!out.image) return out;
    // Its colour: the mean of rgb x alpha, scaled so the brightest channel is 1.
    assets::Image rgba = assets::to_rgba8(*out.image);
    glm::dvec3 sum(0.0);
    const auto& px = rgba.mips[0];
    for (std::size_t i = 0; i + 3 < px.size(); i += 4) {
        double a = std::to_integer<int>(px[i + 3]) / 255.0;
        sum += glm::dvec3(std::to_integer<int>(px[i]), std::to_integer<int>(px[i + 1]), std::to_integer<int>(px[i + 2])) *
               a;
    }
    double top = std::max({sum.r, sum.g, sum.b});
    out.color = top > 0.0 ? glm::vec3(sum / top) : glm::vec3(0.0f);
    return out;
}

std::uint32_t particle_upload_slot(bool decoded, std::size_t textures, std::uint32_t max_textures) {
    if (!decoded || textures >= max_textures) return kMissingParticleTexture;
    return static_cast<std::uint32_t>(textures);
}

std::optional<std::uint32_t> particle_texture_slot(const std::string& name,
                                                   const std::unordered_map<std::string, std::uint32_t>& slots,
                                                   const std::unordered_set<std::string>& loading) {
    if (name.empty() || loading.contains(name)) return std::nullopt;
    auto found = slots.find(name);
    if (found == slots.end() || found->second == kMissingParticleTexture) return std::nullopt;
    return found->second;
}

void prepare_particle_texture(LoadedParticleTexture& texture, ParticleLevels levels) {
    if (!texture.image) return;
    if (levels == ParticleLevels::FirstRgba8) {
        if (texture.image->format != assets::PixelFormat::RGBA8) *texture.image = assets::to_rgba8(*texture.image);
        return;
    }
    if (auto prepared = prepare_texture_image(*texture.image, TextureUse::Color, levels == ParticleLevels::GpuBuilds))
        texture.image = std::move(prepared);
    texture.levels_final = texture.image->mips.size() > 1;
}

void prepare_particle_levels(LoadedParticleTexture& texture, bool gpu_mips) {
    prepare_particle_texture(texture, gpu_mips ? ParticleLevels::GpuBuilds : ParticleLevels::All);
}

ParticleTextures::ParticleTextures(const GameDir& game, std::uint32_t max_slots) : game_(game), max_slots_(max_slots) {}

ParticleTextures::~ParticleTextures() {
    loader_.reset(); // joins before the reader and the folder its jobs use
}

const std::string& ParticleTextures::lowered(std::string_view name) const {
    // assign keeps the buffer's capacity, so the lookups made every frame allocate nothing once it has grown.
    scratch_.assign(name);
    for (char& c : scratch_) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return scratch_;
}

void ParticleTextures::set_reader(Reader reader, bool any_thread) {
    // LatestJobs cancels by ticket, so even work already running cannot hand back what the old reader found.
    if (loader_)
        for (const auto& name : loading_) loader_->cancel(name);
    loading_.clear();
    slots_.clear();
    colors_.clear();
    bmp_.clear();
    next_slot_ = 1;
    reader_ = std::move(reader);
    reader_any_thread_ = any_thread;
}

void ParticleTextures::ask(std::string_view texture) {
    // Every live emitter's definition asks; only a name not yet up or loading is copied.
    const std::string& name = lowered(texture);
    if (name.empty() || slots_.contains(name) || loading_.contains(name)) return;
    if (!loader_) loader_ = std::make_unique<core::LatestJobs<std::string, LoadedParticleTexture>>("particle images");
    std::optional<std::vector<std::byte>> zone_bytes;
    Reader late; // read in the job
    if (reader_ && reader_any_thread_) late = reader_;
    else if (reader_) zone_bytes = reader_(name);
    loading_.insert(name);
    // A job that throws would hand back no result, and the name would stay loading for the session; failing here, it
    // comes back empty and counts as a missing texture.
    loader_->submit(name, [name, bytes = std::move(zone_bytes), late = std::move(late), game = &game_,
                           levels = levels_]() mutable {
        try {
            if (late) bytes = late(name);
            auto loaded = load_particle_texture(name, std::move(bytes), *game);
            prepare_particle_texture(loaded, levels);
            return loaded;
        } catch (...) {
            return LoadedParticleTexture{};
        }
    });
}

void ParticleTextures::request(const game::ParticleSystem& particles) {
    if (++pass_ == 0) {
        std::fill(def_pass_.begin(), def_pass_.end(), 0u);
        pass_ = 1;
    }
    if (def_pass_.size() < particles.definitions().size()) def_pass_.resize(particles.definitions().size(), 0u);
    for (const auto& e : particles.emitters()) {
        if (e.definition >= particles.definitions().size() || def_pass_[e.definition] == pass_) continue;
        def_pass_[e.definition] = pass_;
        const auto& d = particles.definitions()[e.definition];
        if (d.texture_frames.empty()) ask(d.texture);
        else for (const auto& name : d.texture_frames) ask(name);
    }
}

std::uint32_t ParticleTextures::record(const std::string& name, const LoadedParticleTexture& texture) {
    loading_.erase(name);
    const bool decoded = texture.image && !texture.image->mips.empty();
    const std::uint32_t given = particle_upload_slot(decoded, next_slot_, max_slots_);
    if (given != kMissingParticleTexture) {
        ++next_slot_;
        colors_[name] = texture.color;
        if (bmp_.size() <= given) bmp_.resize(given + 1, 0);
        bmp_[given] = texture.bmp ? 1 : 0;
    } else if (!decoded) {
        log::debug("particle texture {} not found", name);
    } else {
        log::debug("particle texture {} past the limit of {}", name, max_slots_);
    }
    slots_.insert_or_assign(name, given);
    return given;
}

std::optional<std::uint32_t> ParticleTextures::slot(std::string_view name) const {
    return particle_texture_slot(lowered(name), slots_, loading_);
}

std::optional<glm::vec3> ParticleTextures::color(std::string_view name) const {
    // Only textures that came up have a colour: missing, past the limit and loading ones give no light.
    auto it = colors_.find(lowered(name));
    if (it == colors_.end()) return std::nullopt;
    return it->second;
}

void ParticleTextures::begin_looks(const game::ParticleSystem& particles) {
    look_particles_ = &particles;
    looks_.resize(particles.definitions().size());
    for (auto& l : looks_) l.known = false;
}

const ParticleDefinitionLook& ParticleTextures::look(std::size_t definition) {
    ParticleDefinitionLook& l = looks_[definition];
    if (l.known) return l;
    const auto& d = look_particles_->definitions()[definition];
    l.known = true;
    l.separate_frames = !d.texture_frames.empty();
    const auto frame_count = std::max<std::size_t>(d.texture_frames.size(), 1);
    l.frames.clear();
    l.frames.reserve(frame_count);
    for (std::size_t i = 0; i < frame_count; ++i) {
        const auto frame = particle_texture_frame(d, static_cast<std::uint32_t>(i));
        l.grid = frame.grid;
        const auto texture_slot = slot(frame.texture);
        const bool bottom_up = texture_slot && particle_rows_bottom_up(d, bmp_[*texture_slot] != 0);
        l.frames.push_back({texture_slot.value_or(0u), !texture_slot, bottom_up});
    }
    return l;
}

} // namespace hailstone::render
