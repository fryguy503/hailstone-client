#include "render/scene_services.h"
#include "app/world_objects.h"

#include "app/debug_hide.h"

#include "game/collision_callbacks.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <span>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/character.h"
#include "assets/eqg.h"
#include "assets/eqg_character.h"
#include "assets/model.h"
#include "assets/model_points.h"
#include "assets/pfs.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "game/bazaar.h"
#include "game/collision.h"
#include "game/coords.h"
#include "game/zone_ladders.h"
#include "net/game_connection.h"
#include "render/device_build.h"
#include "render/portable_objects.h"

namespace hailstone::app {

namespace {

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// An item model (equipment archives) as a static mesh.
assets::Mesh to_mesh(const assets::CharacterMesh& c) {
    assets::Mesh m;
    m.vertices.reserve(c.vertices.size());
    for (const auto& v : c.vertices) {
        assets::Vertex out;
        out.position = v.position;
        out.normal = v.normal;
        out.uv = v.uv;
        m.vertices.push_back(out);
    }
    m.indices = c.indices;
    // An M2 item's animated parts (its glowing, pulsing and scrolling layers) need the actor renderer's surfaces
    // (assets::MaterialAnimation): on the ground they are left out, as its glows and effects are for now.
    for (const auto& p : c.parts)
        if (p.material >= c.materials.size() || !c.materials[p.material].animation) m.parts.push_back(p);
    m.materials = c.materials;
    return m;
}

// "IT63_ACTORDEF" / "IT63" -> 63.
std::uint32_t item_number(const std::string& name) {
    if (name.size() > 2 && (name[0] == 'I' || name[0] == 'i') && (name[1] == 'T' || name[1] == 't') &&
        std::isdigit(static_cast<unsigned char>(name[2])))
        return static_cast<std::uint32_t>(std::strtoul(name.c_str() + 2, nullptr, 10));
    return 0;
}

// An EQGS (.mds) model placed as a switch (harbingers' BCN, the beacon): its default pieces (select_pieces(0, 0), as
// for a character) in the bind pose, as a static mesh. EQG triangles wind the other way.
std::optional<assets::Mesh> mds_mesh(std::span<const std::byte> data, const std::string& base) {
    try {
        auto file = assets::eqg_character::parse_mesh(data, base);
        if (file.pieces.empty()) return std::nullopt;
        assets::CharacterMesh c;
        assets::eqg_character::append_pieces(file, assets::eqg_character::select_pieces(file, base, 0, 0), c);
        if (c.indices.empty()) return std::nullopt;
        assets::Mesh m = to_mesh(c);
        m.front_ccw = true;
        return m;
    } catch (const std::exception& e) {
        log::debug("object model {}: {}", base, e.what());
        return std::nullopt;
    }
}

} // namespace

WorldObjects::WorldObjects(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir)
    : game_(game), renderer_(render::make_scene_resource<render::ObjectRenderer>(vk, shader_dir)) {}

WorldObjects::WorldObjects(const GameDir& game) : game_(game) {}

WorldObjects::WorldObjects(render::Renderer& renderer, const GameDir& game, const std::filesystem::path&)
    : game_(game), portable_(std::make_unique<render::PortableObjects>(renderer)) {}

WorldObjects::~WorldObjects() = default;

void WorldObjects::set_zone(const assets::Zone* zone, std::shared_ptr<const assets::CharacterLibrary> items) {
    zone_ = zone;
    items_ = std::move(items);
    // Models read the old zone's archives. The object and shadow pipelines stay valid across zones.
    if (renderer_) renderer_->clear_models();
    else if (portable_) portable_->clear_models();
    models_.clear();
    pending_missile_emitters_.clear();
    pending_object_emitters_.clear();
    zone_assets_.clear();
    zone_assets_loaded_ = false;
    doors_.clear();
    objects_.clear();
    dropped_keys_.clear();
    loose_coins_.clear();
    named_scene_.clear();
    placed_.clear();
    placed_tags_.clear();
    ghost_.reset();
    instances_.clear();
    // The missiles' emitter meshes were the old models' (Model::emitters, freed above).
    missile_actors_.clear();
    missile_transforms_.clear();
    object_actors_.clear();
    object_transforms_.clear();
    prepared_ = false;
    if (zone_) {
        // The archives <zone>_assets.txt names and Resources/OnDemandResources.txt, read now, during the zone's load,
        // rather than by the first model_for that misses the zone's own objects: a door, a dropped container or a
        // placed item that appears in play would otherwise read and parse them on the frame thread.
        load_zone_assets();
        load_on_demand_index();
    }
}

void WorldObjects::reset_game_files() {
    on_demand_.clear();
    on_demand_loaded_ = false;
    archives_.clear(); // the models made from them go at the next set_zone
}

struct WorldObjects::ModelSource {
    const assets::Mesh* mesh = nullptr;
    std::span<const glm::vec3> collision_hull;
    std::optional<assets::Mesh> owned;
    render::ObjectRenderer::FileReader read;
    std::vector<assets::ModelPoint> points;
    std::vector<assets::ModelEmitter> prt_emitters;
    std::vector<assets::MeshEmitter> node_emitters;

    assets::Mesh take() { return owned ? std::move(*owned) : *mesh; }
};

void WorldObjects::resolve_model(const std::string& base, ModelSource& out, bool geometry_only) {
    auto& mesh = out.mesh;
    auto& collision_hull = out.collision_hull;
    auto& owned = out.owned;
    // Different providers can have different images with the same member name. Visibility determines
    // dispatch order, so an earlier missing file must not claim another archive's texture slot.
    const auto qualify = [&](const std::string& provider) {
        auto id = std::make_shared<const std::string>(provider);
        for (auto& m : owned->materials)
            if (!m.item_archive) m.item_archive = id;
    };
    auto& read = out.read;
    auto& points = out.points;
    auto& prt_emitters = out.prt_emitters;
    auto& node_emitters = out.node_emitters;
    // Keep the model and its optional attachments together. A malformed companion must not invalidate geometry.
    const auto attachments = [&](const std::string& stem) {
        if (geometry_only) return;
        try {
            auto pts = read(stem + ".pts");
            if (!pts) return;
            auto prt = read(stem + ".prt");
            if (!prt) return;
            points = assets::parse_pts(*pts);
            prt_emitters = assets::parse_prt(*prt);
        } catch (const std::exception& e) {
            log::debug("object effects {}: {}", base, e.what());
        }
    };
    const auto decode = [&](const auto& data, bool skinned, const std::string& tag) {
        if (skinned) {
            owned = mds_mesh(data, base);
        } else {
            try {
                assets::eqg::MeshStats stats;
                owned = assets::eqg::build_mesh(assets::eqg::parse_model(data, false), tag, stats);
            } catch (const std::exception& e) {
                log::debug("object model {}: {}", base, e.what());
            }
        }
        if (owned) mesh = &*owned;
    };
    const std::string stem = lower(base);
    const auto loose_model = [&] {
        if (auto mod = read(stem + ".mod")) decode(*mod, false, base + ".MOD");
        if (!mesh)
            if (auto mds = read(stem + ".mds")) decode(*mds, true, base);
    };
    if (zone_) {
        // EQSwitch::PostInit creates "<name>_ACTORDEF" (classic object
        // archives); EQG zones name their models "<name>.mod".
        for (const std::string& key : {base + "_ACTORDEF", base, base + ".MOD"}) {
            if (auto it = zone_->objects.find(key); it != zone_->objects.end()) {
                mesh = &it->second;
                if (auto hull = zone_->object_collision_hulls.find(key); hull != zone_->object_collision_hulls.end())
                    collision_hull = hull->second;
                break;
            }
        }
        read = [z = zone_](std::string_view file) { return z->read_file(file); };
        if (!mesh) loose_model();
        if (mesh) {
            if (geometry_only) return;
            if (owned || zone_->from_eqg) attachments(stem);
            // A zone can go away while textures are being prepared. Keep the shared archives and only the
            // generated files this mesh can reference, never a pointer into the caller's zone.
            auto files = std::make_shared<assets::Zone>();
            files->archives = zone_->archives;
            if (!zone_->generated_files.empty()) {
                const auto keep = [&](const std::string& name) {
                    auto it = zone_->generated_files.find(lower(name));
                    if (it != zone_->generated_files.end()) files->generated_files.insert(*it);
                };
                for (const auto& m : mesh->materials) {
                    for (const auto& frame : m.frames) keep(frame);
                    keep(m.effect.normal_map);
                    for (const auto& file : m.effect.textures) keep(file);
                }
            }
            read = [files](std::string_view file) { return files->read_file(file); };
        }
    }
    if (!mesh) {
        // Extra zone archives (the Bazaar's tradeskill_objects.eqg) precede the global actor table.
        load_zone_assets();
        for (const auto& entry : zone_assets_) {
            read = [a = entry.archive](std::string_view file) { return a->read(file); };
            loose_model();
            if (mesh) {
                qualify("object:" + entry.file);
                attachments(stem);
                break;
            }
        }
    }
    if (!mesh && items_) {
        // Dropped items: the equipment archives' IT<n> models. Other names: CDisplay::CreateActor's one actor
        // definition table also holds the GlobalLoad archives' other actors (global_obj.s3d's POKTELE500).
        std::uint32_t n = item_number(base);
        const auto held = n ? items_->item_mesh(n) : nullptr;
        const auto actor = n ? std::nullopt : items_->actor_mesh(base);
        if (const auto* item = actor ? &*actor : held.get()) {
            owned = to_mesh(item->mesh);
            owned->front_ccw = item->eqg; // EQG triangles wind the other way
            mesh = &*owned;
            points = item->points; // an EQG item's .pts and .prt (CharacterLibrary::item_mesh)
            prt_emitters = item->emitters;
            node_emitters = item->mesh.emitters;
            auto lib = items_;
            const auto source = owned->materials.empty() ? nullptr : owned->materials.front().item_archive;
            qualify("characters");
            read = [lib, source](std::string_view file) {
                return lib->read_file(file, source ? *source : std::string_view{});
            };
        }
    }
    if (!mesh) {
        // Models the original loads on demand: Resources/OnDemandResources.txt
        // (tradeskill containers such as IT10804 in tradeskill_objects.eqg).
        load_on_demand_index();
        if (auto it = on_demand_.find(base); it != on_demand_.end()) {
            const auto& file = it->second;
            if (auto a = archive(file.archive)) {
                if (auto data = a->read(file.member)) {
                    decode(*data, file.skinned, base);
                    read = [a](std::string_view name) { return a->read(name); };
                    if (mesh) {
                        qualify("object:" + file.archive);
                        attachments(file.member.substr(0, file.member.rfind('.')));
                    }
                }
            }
        }
    }
}

const WorldObjects::Model* WorldObjects::model_for(const std::string& raw) {
    std::string base = upper(raw);
    if (base.ends_with("_ACTORDEF")) base.resize(base.size() - 9);
    if (auto it = models_.find(base); it != models_.end()) return it->second.get();
    ModelSource source;
    resolve_model(base, source, !renderer_ && !portable_); // (without a renderer, a box's: the geometry alone)
    const auto* mesh = source.mesh;
    const auto collision_hull = source.collision_hull;
    const auto& points = source.points;
    const auto& prt_emitters = source.prt_emitters;
    if (!mesh) {
        log::info("no model for door or object {}", base);
        models_.emplace(base, nullptr);
        return nullptr;
    }
    auto model = std::make_unique<Model>();
    model->shape = game::ObjectShape::from_mesh(*mesh, true);
    if (!collision_hull.empty() && model->shape.records.empty() && !model->shape.pick_proxy.empty()) {
        auto hull = game::ObjectShape::from_hull(collision_hull);
        if (!hull.empty()) model->door_hull = std::make_unique<const game::ObjectShape>(std::move(hull));
    }
    if (!model->shape.empty()) {
        model->door_center = (model->shape.lo + model->shape.hi) * 0.5f;
    } else if (const auto pick = model->shape.pick_triangles(true); !pick.empty()) {
        glm::vec3 lo = pick.front().v0, hi = lo;
        for (const auto& triangle : pick) {
            lo = glm::min(glm::min(lo, triangle.v0), glm::min(triangle.v1, triangle.v2));
            hi = glm::max(glm::max(hi, triangle.v0), glm::max(triangle.v1, triangle.v2));
        }
        model->door_center = (lo + hi) * 0.5f;
    }
    model->plant = assets::is_plant(base, *mesh);
    model->fire = !model->plant && assets::is_fire_object(base, *mesh);
    if (!model->plant && renderer_) {
        // The grass's cover as the zone's own objects give it (assets::append_object_cover): its opaque surfaces,
        // and for a fire everything it draws, for its size.
        assets::cover_triangles(*mesh, nullptr, true, model->cover_surfaces);
        if (model->fire) assets::cover_triangles(*mesh, nullptr, false, model->cover_drawn);
    }
    // Collision and cover keep their CPU data. Only a queue overflow needs to look the mesh up again.
    auto reload = [this, base] {
        ModelSource retry;
        resolve_model(base, retry, true);
        return retry.mesh ? retry.take() : assets::Mesh{};
    };
    // (a box has neither: its models are geometry only, nothing uploaded)
    if (renderer_)
        model->gpu = renderer_->stream_model(source.take(), std::move(source.read), model->shape.radius, std::move(reload));
    else if (portable_)
        model->gpu = portable_->stream_model(source.take(), std::move(source.read), model->shape.radius);
    if (!source.node_emitters.empty()) {
        model->emitters = std::make_unique<assets::CharacterMesh>();
        model->emitters->emitters = std::move(source.node_emitters);
    }
    for (const auto& e : prt_emitters) {
        const assets::ModelPoint* p = assets::find_point(points, e.point);
        if (!p) continue;
        if (!model->emitters) model->emitters = std::make_unique<assets::CharacterMesh>();
        model->emitters->emitters.push_back({0, assets::point_matrix(*p), e, base});
    }
    log::debug("object model {}: {} points, {} of {} emitters placed, radius {:.1f}, solid ({:.1f}, {:.1f}, {:.1f})..({:.1f}, {:.1f}, {:.1f})", base,
               points.size(), model->emitters ? model->emitters->emitters.size() : 0, prt_emitters.size(),
               model->shape.radius, model->shape.lo.x, model->shape.lo.y, model->shape.lo.z, model->shape.hi.x,
               model->shape.hi.y, model->shape.hi.z);
    const Model* out = model.get();
    models_.emplace(base, std::move(model));
    return out;
}

void WorldObjects::load_zone_assets() {
    if (zone_assets_loaded_ || !zone_) return;
    zone_assets_loaded_ = true;
    // StartWorldDisplay loads poknowledge_obj3.eqg by zone id (0xca, the Plane of Knowledge) when the zone is not
    // EQG, before the object archives: the Guild Lobby and Bazaar FACADE doors, PORTARENA and PORTBASE live there.
    if (lower(zone_->name) == "poknowledge" && !assets::is_eqg_zone(game_, zone_->name))
        if (auto a = archive("poknowledge_obj3.eqg")) zone_assets_.push_back({"poknowledge_obj3.eqg", std::move(a)});
    // One archive per line (StartWorldDisplay's "%s_assets.txt"). The EQG ones hold models; the others
    // (potimeb_chr2, ...) are S3D character archives, which the character loader reads.
    auto data = game_.read(lower(zone_->name) + "_assets.txt");
    if (!data) return;
    std::string text(reinterpret_cast<const char*>(data->data()), data->size());
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? text.size() : end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        std::string file = lower(line);
        if (!file.ends_with(".eqg") || file.find('/') != std::string::npos || file.find('\\') != std::string::npos ||
            file.find("..") != std::string::npos)
            continue;
        if (auto a = archive(file)) zone_assets_.push_back({file, std::move(a)});
    }
}

void WorldObjects::load_on_demand_index() {
    if (on_demand_loaded_) return;
    on_demand_loaded_ = true;
    auto data = game_.read("Resources/OnDemandResources.txt");
    if (!data) return;
    std::string text(reinterpret_cast<const char*>(data->data()), data->size());
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // archive^member^name^type
        std::array<std::string, 4> f;
        std::size_t at = 0, n = 0;
        for (; n < 4; ++n) {
            std::size_t caret = line.find('^', at);
            f[n] = line.substr(at, caret == std::string::npos ? std::string::npos : caret - at);
            if (caret == std::string::npos) break;
            at = caret + 1;
        }
        if (n < 3) continue;
        std::string type = upper(f[3]), name = upper(f[2]);
        if ((type != "EQGM" && type != "EQGS") || !name.ends_with("_ACTORDEF")) continue;
        std::string file = lower(f[0]), member = lower(f[1]);
        if (!file.ends_with(".eqg") || file.find('/') != std::string::npos || file.find('\\') != std::string::npos ||
            file.find("..") != std::string::npos)
            continue;
        on_demand_.try_emplace(name.substr(0, name.size() - 9), ObjectFile{file, member, type == "EQGS"});
    }
}

std::shared_ptr<const assets::PfsArchive> WorldObjects::archive(const std::string& file) {
    if (auto it = archives_.find(file); it != archives_.end()) return it->second;
    std::shared_ptr<const assets::PfsArchive> a;
    if (auto path = game_.find(file)) {
        try {
            a = std::make_shared<const assets::PfsArchive>(assets::PfsArchive::open(
                *path, assets::PfsArchive::storage_for(game_, *path), game_.shared_file_cache()));
        } catch (const std::exception& e) {
            log::warn("{}: {}", file, e.what());
        }
    }
    archives_.emplace(file, a);
    return a;
}

bool WorldObjects::place(Placed& p, const glm::mat4& transform, float scale) {
    // Doors and placed items are placed again each update; most have not moved.
    const bool moved = !p.inverted || p.transform != transform;
    if (moved) {
        if (p.solid && p.model) floor_changed_ = true;
        p.transform = transform;
        p.inverse = glm::inverse(transform);
        p.inverted = true;
    }
    p.scale = scale;
    p.center = glm::vec3(transform[3]);
    p.bound = p.model ? p.model->shape.radius * scale : 0.0f;
    return moved;
}

void WorldObjects::update(const net::GameConnection& conn, const game::CollisionMesh* terrain,
                          const HiddenObjectTypes* hidden) {
    // What a list no longer holds goes: each entry found this update is marked with its serial (no seen-sets to
    // build every frame).
    const std::uint32_t serial = ++update_serial_;
    // Doors.
    for (const auto& d : conn.doors()) {
        if (hidden && hidden->hidden(d)) continue; // (/debug_hide: goes as a door the server removed)
        auto [it, fresh] = doors_.try_emplace(d.id);
        PlacedDoor& p = it->second;
        p.seen = serial;
        // SpawnDoor can replace a record without removing its ID from the list first.
        const bool type_changed = fresh || p.type != d.type;
        const bool has_actor = game::door_has_actor(d);
        const bool replace_model = fresh || p.name != d.name || p.has_actor != has_actor;
        const bool visible = !game::door_is_invisible(d);
        const bool floor_switch = game::is_floor_switch(d, conn.zone_id());
        const bool update_visual = replace_model || p.visible != visible;
        const bool update_floor = replace_model || type_changed || p.floor_switch != floor_switch;
        const bool had_visual = update_visual && p.has_visual_surface();
        const bool had_floor = p.model && (p.solid || p.floor_switch);
        if (update_visual && !fresh) note_flora(p);
        if (replace_model) {
            p.name = d.name;
            p.has_actor = has_actor;
            const Model* model = has_actor ? model_for(d.name) : nullptr;
            if (p.model != model) p.emitter_actor = 0;
            p.model = model;
        }
        p.visible = visible;
        // Invisible switches can block. The movement filter depends on the switch type.
        if (type_changed) p.solid = game::door_blocks_movement(d);
        p.floor_switch = floor_switch;
        p.type = d.type;
        // EQSwitch::PostInit: type 0x37 loses mask bit 2 while the byte at 0xddf654 is 0 (taken as 0).
        p.pick_mask = d.type == 0x37 ? 0u : 2u;
        glm::mat4 t = game::door_transform(d);
        const bool moved = place(p, t, d.scale());
        if (update_floor && (had_floor || (p.model && (p.solid || p.floor_switch)))) floor_changed_ = true;
        if (had_visual || ((update_visual || moved) && p.has_visual_surface())) ++visual_generation_;
        if (update_visual) note_flora(p);
    }
    std::erase_if(doors_, [&](const auto& kv) {
        const bool gone = kv.second.seen != serial;
        if (gone) note_flora(kv.second);
        if (gone && kv.second.model && (kv.second.solid || kv.second.floor_switch)) floor_changed_ = true;
        if (gone && kv.second.has_visual_surface()) ++visual_generation_;
        return gone;
    });

    // Ground objects.
    for (const auto& o : conn.ground_objects()) {
        if (hidden && hidden->hidden(o)) continue;
        auto [it, fresh] = objects_.try_emplace(o.drop_id);
        PlacedObject& p = it->second;
        p.seen = serial;
        // An OP_GroundSpawn may replace the record under a drop id without a removal first: another name builds the
        // model again, another position, heading, tilt or size places it again.
        const game::GroundObjectChange change = fresh ? game::GroundObjectChange{true, true}
                                                      : game::ground_object_change(p.source, o);
        if (!change.model && !change.placement) continue;
        if (!fresh) note_flora(p); // where it stood
        if (change.model) {
            // The OP_GroundSpawn handler (@0x4d050f) creates the actor with CreateActor's fallbacks on: a model it
            // lacks shows as IT63 (or RED_BLOB). Every definition in the table is named "..._ACTORDEF", so a long
            // name without that ending finds none.
            std::string def = upper(game::create_actor_definition(o.name));
            const Model* model = def.ends_with("_ACTORDEF") ? model_for(def) : nullptr;
            for (const char* fallback : game::kCreateActorFallbacks)
                if (!model) model = model_for(fallback);
            if (!fresh && p.model != model) p.emitter_actor = 0;
            p.model = model;
            p.solid = false; // items and containers on the ground do not block (an assumption)
        }
        p.source = o;
        glm::mat4 t = game::ground_object_transform(o);
        place(p, t, std::isfinite(o.size) && o.size > 0.0f ? o.size : 1.0f);
        note_flora(p);
    }
    std::erase_if(objects_, [&](const auto& kv) {
        const bool gone = kv.second.seen != serial;
        if (gone) note_flora(kv.second);
        return gone;
    });

    const auto update_scene = [&](auto& actors, std::uint32_t id, const game::GroundObject& source, bool coin,
                                  bool solid) {
        auto [it, fresh] = actors.try_emplace(id);
        auto& p = it->second;
        p.seen = serial;
        const auto change = game::ground_object_change(p.source, source);
        if (!fresh && !change.model && !change.placement) return;
        if (!fresh) note_flora(p);
        const Model* previous = p.model;
        const bool had_visual = !coin && p.has_visual_surface();
        if (fresh || change.model) {
            const Model* model = coin ? placed_model(source.name) : model_for(upper(source.name) + "_ACTORDEF");
            if (p.model != model) {
                p.emitter_actor = 0;
                if (solid) floor_changed_ = true;
            }
            p.model = model;
        }
        p.solid = solid;
        p.source = source;
        auto pose = source;
        if (coin && terrain) {
            if (auto floor = terrain->floor_below(pose.position, 1.0f)) pose.position.z = *floor + 0.5f;
        }
        const bool moved = place(p, game::ground_object_transform(pose), pose.size);
        if (!coin && (moved || previous != p.model) && (had_visual || p.has_visual_surface())) ++visual_generation_;
        note_flora(p);
    };
    for (const auto& [id, actor] : conn.loose_coins()) update_scene(loose_coins_, id, actor, true, false);
    const auto& scene = conn.named_scene_objects();
    for (std::uint32_t i = 0; i < scene.size(); ++i) {
        const auto& object = scene[i];
        const bool solid = !object.name.starts_with("GRASS_") && !game::is_ladder_actor(object.actor.name);
        update_scene(named_scene_, i, object.actor, false, solid);
    }
    const auto remove_missing = [&](auto& actors, bool coin) {
        std::erase_if(actors, [&](const auto& entry) {
            const auto& p = entry.second;
            if (p.seen == serial) return false;
            note_flora(p);
            if (!coin && p.has_visual_surface()) ++visual_generation_;
            if (p.model && p.solid) floor_changed_ = true;
            return true;
        });
    };
    remove_missing(loose_coins_, true);
    remove_missing(named_scene_, false);

    // Placed real estate objects (0x1045 / 0x2a9e, game/placement.h): EQPlacedItem_CreateActor's model by
    // CreateActor's rules with its fallbacks, solid unless +0x98 (and never for NPC items, which are spawns: their
    // creature draws as one; the placed record only names it).
    for (const auto& o : conn.real_estate().placed_items()) {
        // A server update can switch the same key and tag between a prop and a spawn. Retire any old prop
        // through the usual removal path below so returning to a prop also rebuilds its model.
        if (o.npc_item) continue;
        std::uint64_t key = (std::uint64_t{o.re} << 32) | o.item_id;
        auto [it, fresh] = placed_.try_emplace(key);
        Placed& p = it->second;
        p.seen = serial;
        const glm::mat4 placed_at = game::placed_transform(o);
        const bool replace = fresh || placed_tags_[key] != o.tag;
        const bool flora_changed = replace || p.transform != placed_at;
        if (flora_changed && !fresh) note_flora(p); // where it stood
        const Model* previous = p.model;
        const bool had_visual = replace && p.has_visual_surface();
        const bool had_floor = p.model && p.solid;
        if (replace) {
            placed_tags_[key] = o.tag;
            p.model = placed_model(o.tag);
            if (previous != p.model) p.emitter_actor = 0;
        }
        p.solid = game::placed_solid(o);
        if (had_floor != (p.model && p.solid) || (had_floor && previous != p.model)) floor_changed_ = true;
        p.pick_mask = 2;
        // EQPlacedItem_CopyFrom takes a known key's new data without rebuilding the actor; the transform here
        // follows the data (whether the original's actor moves is not traced: docs/unknowns.md).
        const bool moved = place(p, placed_at, std::isfinite(o.scale) && o.scale > 0.0f ? o.scale : 1.0f);
        if ((previous != p.model || moved) && (had_visual || p.has_visual_surface())) ++visual_generation_;
        if (flora_changed) note_flora(p);
    }
    std::erase_if(placed_, [&](const auto& kv) {
        const bool gone = kv.second.seen != serial;
        if (gone) note_flora(kv.second);
        if (gone && kv.second.model && kv.second.solid) floor_changed_ = true;
        if (gone && kv.second.has_visual_surface()) ++visual_generation_;
        return gone;
    });
    if (placed_tags_.size() != placed_.size())
        std::erase_if(placed_tags_, [&](const auto& kv) { return !placed_.contains(kv.first); });
    // The placement ghost (BeginPlacement's copy of the object, actor type 5).
    if (conn.placement().active() && !conn.placement().ghost().npc_item) {
        const net::RePlacedItem& g = conn.placement().ghost();
        if (!ghost_ || ghost_tag_ != g.tag) {
            ghost_ = Placed{};
            ghost_tag_ = g.tag;
            ghost_->model = placed_model(g.tag);
        }
        ghost_->solid = false;
        place(*ghost_, game::placed_transform(g), std::isfinite(g.scale) && g.scale > 0.0f ? g.scale : 1.0f);
    } else {
        ghost_.reset();
    }

    if (floor_changed_) ++floor_generation_;
    floor_changed_ = false;

    prepared_ = false; // an empty list can skip drawing and leave last frame's flag set
    instances_.clear();
    pending_object_emitters_.clear();
    object_actors_.clear();
    object_transforms_.clear();
    // Each keyed for its motion under the temporal upscaler (a door swinging, the placement ghost following the cursor).
    using Objects = render::ObjectRenderer;
    for (auto& [id, p] : doors_)
        if (p.model && p.visible) {
            instances_.push_back({p.model->gpu, p.transform, Objects::make_motion_key(1, id)});
            add_object_emitters(p);
        }
    for (auto& [id, p] : objects_)
        if (p.model) {
            instances_.push_back({p.model->gpu, p.transform, Objects::make_motion_key(2, id)});
            add_object_emitters(p);
        }
    const auto& placement = conn.placement();
    const auto adjusted = (std::uint64_t{placement.ghost().re} << 32) | placement.ghost().item_id;
    for (auto& [id, p] : placed_)
        if (p.model && !(ghost_ && ghost_->model && id == adjusted)) {
            instances_.push_back({p.model->gpu, p.transform, Objects::make_motion_key(3, id)});
            add_object_emitters(p);
        }
    if (ghost_ && ghost_->model) {
        const auto color = placement.code() == 0 ? Objects::PlacementPreview::Allowed : Objects::PlacementPreview::Blocked;
        instances_.push_back({ghost_->model->gpu, ghost_->transform, Objects::make_motion_key(4, adjusted), color});
    }
    const auto draw_scene = [&](auto& actors, std::uint8_t kind) {
        for (auto& [id, p] : actors) {
            if (!p.model) continue;
            instances_.push_back({p.model->gpu, p.transform, Objects::make_motion_key(kind, id)});
            add_object_emitters(p);
        }
    };
    draw_scene(loose_coins_, 5);
    draw_scene(named_scene_, 6);
    // By id for object_transform's search; a vector kept from frame to frame, so the refill allocates nothing.
    std::ranges::sort(object_transforms_, {}, &std::pair<std::uint32_t, glm::mat4>::first);
}

void WorldObjects::note_flora(const Placed& p) {
    if (!p.model || !p.visible || !(p.bound > 0.0f)) return;
    const glm::vec2 c(p.center);
    flora_changes_.emplace_back(c - p.bound, c + p.bound);
}

std::function<bool(const glm::vec3&)> WorldObjects::flora_cover(glm::vec2 lo, glm::vec2 hi) const {
    std::vector<glm::vec3> tris, drawn, surfaces; // 3 a triangle, in the world
    const auto gather = [&](const auto& objects) {
        for (const auto& [id, p] : objects) {
            if (!p.model || !p.visible || p.center.x + p.bound < lo.x || p.center.y + p.bound < lo.y ||
                p.center.x - p.bound > hi.x || p.center.y - p.bound > hi.y)
                continue;
            if (p.model->plant) continue; // the grass grows under a bush
            if (p.flora_model != p.model || p.flora_at != p.transform) {
                drawn.clear();
                surfaces.clear();
                for (const glm::vec3& v : p.model->cover_drawn) drawn.emplace_back(p.transform * glm::vec4(v, 1.0f));
                for (const glm::vec3& v : p.model->cover_surfaces)
                    surfaces.emplace_back(p.transform * glm::vec4(v, 1.0f));
                // A small, low fire (a campfire) covers its footprint; anything else its opaque surfaces.
                p.flora_tris.clear();
                assets::append_object_cover(drawn, surfaces, p.model->fire, p.flora_tris);
                p.flora_model = p.model;
                p.flora_at = p.transform;
            }
            tris.insert(tris.end(), p.flora_tris.begin(), p.flora_tris.end());
        }
    };
    gather(doors_);
    gather(objects_);
    gather(placed_);
    gather(named_scene_);
    if (tris.empty()) return {};
    auto cover = std::make_shared<const assets::ObjectCoverTris>(tris, lo, hi);
    if (cover->empty()) return {};
    return [cover](const glm::vec3& at) { return cover->covered(at); };
}

void WorldObjects::add_object_emitters(Placed& placed) {
    placed.motion_key = instances_.back().motion_key;
    if (!placed.model || !placed.model->emitters) return;
    if (!placed.emitter_actor) {
        // Keep identities distinct from spawns and missiles. Exhausting this process's object namespace omits an
        // effect instead of reusing another still-live owner's key.
        if (next_object_actor_ == kMissileActorBit - 1) return;
        placed.emitter_actor = ++next_object_actor_;
    }
    const MissileActor actor{placed.emitter_actor, placed.model->emitters.get(), instances_.size() - 1};
    if (!renderer_ && !portable_) return; // (a box: no emitters)
    if (drawable(placed.model->gpu)) object_actors_.push_back(actor);
    else pending_object_emitters_.push_back({placed.model->gpu, actor});
    object_transforms_.emplace_back(placed.emitter_actor, placed.transform);
}

bool WorldObjects::object_transform(std::uint32_t id, glm::mat4& world) const {
    auto it = std::ranges::lower_bound(object_transforms_, id, {}, &std::pair<std::uint32_t, glm::mat4>::first);
    if (it == object_transforms_.end() || it->first != id) return false;
    world = it->second;
    return true;
}

const WorldObjects::Model* WorldObjects::placed_model(const std::string& tag) {
    // CDisplay::CreateActor (EQPlacedItem_CreateActor passes the fallbacks on): "_ACTORDEF" for a short tag, IT63,
    // then RED_BLOB.
    std::string def = upper(game::create_actor_definition(tag));
    const Model* m = def.ends_with("_ACTORDEF") ? model_for(def) : nullptr;
    for (const char* fallback : game::kCreateActorFallbacks)
        if (!m) m = model_for(fallback);
    return m;
}

std::optional<WorldObjects::PlacedBounds> WorldObjects::placed_bounds(std::uint32_t re, std::uint32_t item) const {
    auto it = placed_.find((std::uint64_t{re} << 32) | item);
    if (it == placed_.end() || !it->second.model) return std::nullopt;
    const Placed& p = it->second;
    return PlacedBounds{p.center, p.bound, p.model->shape.lo, p.model->shape.hi};
}

std::optional<WorldObjects::PlacedBounds> WorldObjects::ghost_bounds(std::string_view tag) const {
    if (!ghost_ || !ghost_->model || (!tag.empty() && tag != ghost_tag_)) return std::nullopt;
    return PlacedBounds{ghost_->center, ghost_->bound, ghost_->model->shape.lo, ghost_->model->shape.hi};
}

void WorldObjects::set_missiles(const std::vector<game::Missile>& missiles,
                                const std::function<bool(std::uint32_t serial)>& hidden) {
    constexpr float kUnit = 2.0f * std::numbers::pi_v<float> / 512.0f;
    missile_actors_.clear();
    missile_transforms_.clear();
    pending_missile_emitters_.clear();
    for (const game::Missile& m : missiles) {
        if (!m.has_actor || (hidden && hidden(m.serial))) continue;
        const Model* model = model_for(m.packet.model);
        if (!model) model = model_for("IT63");
        if (!model) model = model_for("RED_BLOB");
        if (!model) continue;
        glm::mat4 t = glm::translate(glm::mat4(1.0f), m.actor_position);
        t = glm::rotate(t, m.heading * kUnit, glm::vec3(0, 0, 1));
        t = glm::rotate(t, -m.tilt * kUnit, glm::vec3(0, 1, 0));
        t = glm::scale(t, glm::vec3(m.actor_scale));
        instances_.push_back({model->gpu, t, render::ObjectRenderer::make_motion_key(7, m.serial),
                              render::ObjectRenderer::PlacementPreview::None, true});
        if (model->emitters && renderer_) {
            const std::uint32_t id = kMissileActorBit | m.serial;
            const MissileActor actor{id, model->emitters.get(), instances_.size() - 1};
            if (drawable(model->gpu)) missile_actors_.push_back(actor);
            else pending_missile_emitters_.push_back({model->gpu, actor});
            missile_transforms_[id] = t;
        }
    }
}

bool WorldObjects::missile_transform(std::uint32_t id, glm::mat4& world) const {
    auto it = missile_transforms_.find(id);
    if (it == missile_transforms_.end()) return false;
    world = it->second;
    return true;
}

void WorldObjects::draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                        const game::ViewDistance& view, render::ObjectPhase phase) {
    if (!renderer_) return;
    // Both phases use the same recording lane and the same instance transforms.
    if (phase != render::ObjectPhase::Translucent && !prepared_) prepare(frame, &view_proj);
    renderer_->draw_prepared(frame, view_proj, camera_pos, view, phase);
    prepared_ = false;
}

// Without a renderer (a box), every model counts as drawn.
bool WorldObjects::drawable(int handle) const {
    if (renderer_) return renderer_->drawable(handle);
    return !portable_ || portable_->drawable(handle);
}

std::size_t WorldObjects::visible_pending() const {
    return renderer_ ? renderer_->visible_pending() : portable_ ? portable_->visible_pending() : 0;
}

void WorldObjects::append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_projection,
                          const glm::vec3& eye, double seconds, bool modern) {
    if (!portable_) return;
    using Preview = render::PortableObjects::Preview;
    using Placement = render::ObjectRenderer::PlacementPreview;
    for (const auto& instance : instances_) {
        const auto preview = instance.placement_preview == Placement::Allowed ? Preview::Allowed :
                             instance.placement_preview == Placement::Blocked ? Preview::Blocked : Preview::None;
        portable_->place(instance.model, instance.transform, preview, instance.transient);
    }
    portable_->append(draws, view_projection, eye, seconds, modern);
    publish_emitters();
}

bool WorldObjects::portable_draws_itself() const { return portable_ && portable_->draws_itself(); }

void WorldObjects::set_portable_zone_lights(std::span<const assets::PointLight> zone_lights) {
    if (portable_) portable_->set_zone_lights(zone_lights);
}

std::uint64_t WorldObjects::portable_shadow_signature(const render::Frustum& view, double seconds) const {
    return portable_ ? portable_->shadow_signature(view, seconds) : 0;
}

bool WorldObjects::portable_in_lamp_reach(const glm::vec3& light, float radius) const {
    return portable_ && portable_->in_lamp_reach(light, radius);
}

const render::rhi::Objects* WorldObjects::finish_portable(const render::PortableObjectsScene& scene) {
    return portable_ ? portable_->finish(scene) : nullptr;
}

void WorldObjects::prepared_fires(std::vector<assets::ZoneFire>& out) const {
    if (renderer_) renderer_->prepared_fires(out);
    else if (portable_) portable_->prepared_fires(out);
}

void WorldObjects::publish_emitters() {
    const auto publish = [&](auto& pending, auto& actors) {
        for (const auto& p : pending)
            if (drawable(p.handle)) actors.push_back(p.actor);
        pending.clear();
    };
    publish(pending_missile_emitters_, missile_actors_);
    publish(pending_object_emitters_, object_actors_);
}

void WorldObjects::prepare(const render::FrameInfo& frame, const glm::mat4* view_proj) {
    if (!renderer_) return;
    renderer_->prepare(frame, instances_, view_proj);
    publish_emitters();
    prepared_ = true;
    // An uploaded model can have thousands of copies. Keep only the emitters of copies that
    // got a matrix, including off-camera casters. The ordinary frame needs no extra pass.
    dropped_keys_.clear();
    if (renderer_->stats().dropped) {
        // Input is handled before the next prepare, after update may have reordered the placements.
        for (std::size_t i = 0; i < instances_.size(); ++i)
            if (renderer_->dropped(i)) dropped_keys_.push_back(instances_[i].motion_key);
        std::ranges::sort(dropped_keys_);
        const auto dropped = [&](const MissileActor& a) { return renderer_->dropped(a.input); };
        std::erase_if(object_actors_, dropped);
        std::erase_if(missile_actors_, dropped);
    }
}

void WorldObjects::draw_shadow(const render::FrameInfo& frame, std::uint32_t cascade) {
    if (renderer_) renderer_->draw_shadow(frame, cascade);
}

void WorldObjects::set_brightness(float b) { if (renderer_) renderer_->set_brightness(b); }
void WorldObjects::set_time(double seconds) { if (renderer_) renderer_->set_time(seconds); }
void WorldObjects::set_lighting(const render::SceneLighting& lighting) { if (renderer_) renderer_->set_lighting(lighting); }

bool WorldObjects::line_of_sight(const glm::vec3& a, const glm::vec3& b,
                                 const std::function<bool(const glm::vec3&)>& ignore_hit) const {
    for (const auto& [id, p] : doors_)
        if (p.model && p.solid && p.visible &&
            game::blocks(p.collision_shape(), p.transform, p.inverse, p.scale, a, b, ignore_hit))
            return false; // the line-segment filter (0x100080a0) skips invisible actors
    for (const auto& [id, p] : placed_)
        if (p.model && p.solid && game::blocks(p.model->shape, p.transform, p.inverse, p.scale, a, b, ignore_hit))
            return false;
    for (const auto& [id, p] : named_scene_)
        if (p.model && p.solid && game::blocks(p.model->shape, p.transform, p.inverse, p.scale, a, b, ignore_hit))
            return false;
    return true;
}

std::optional<float> WorldObjects::floor_below(const glm::vec3& at, float step_up) const {
    std::optional<float> best;
    for (const auto& [id, p] : doors_) {
        if (!p.model || !p.solid) continue;
        const auto& shape = p.collision_shape();
        if (glm::length(glm::vec2(p.center) - glm::vec2(at)) > shape.radius * p.scale + 0.5f) continue;
        if (auto z = game::floor_under(shape, p.inverse, at, step_up); z && (!best || *z > *best)) best = z;
    }
    const auto sample = [&](const auto& objects) {
        for (const auto& [id, p] : objects) {
            if (!p.model || !p.solid) continue;
            if (glm::length(glm::vec2(p.center) - glm::vec2(at)) > p.bound + 0.5f) continue;
            if (auto z = game::floor_under(p.model->shape, p.inverse, at, step_up); z && (!best || *z > *best)) best = z;
        }
    };
    sample(placed_);
    sample(named_scene_);
    return best;
}

std::optional<float> WorldObjects::visual_surface_below(const glm::vec3& at) const {
    std::optional<float> best;
    const auto sample = [&](const auto& objects) {
        for (const auto& [id, p] : objects) {
            if (!p.model || !p.visible) continue;
            if (glm::length(glm::vec2(p.center) - glm::vec2(at)) > p.bound + 0.5f) continue;
            if (auto z = game::visual_surface_under(p.model->shape, p.transform, at); z && (!best || *z > *best))
                best = z;
        }
    };
    sample(doors_);
    sample(placed_);
    sample(named_scene_);
    return best;
}

bool WorldObjects::visual_surfaces(const glm::vec2& low,const glm::vec2& high,
                                  const std::function<bool(const game::CollisionTriangle&)>& visit,std::uint32_t& work) const {
    const auto sample=[&](const auto& objects){
        for(const auto& [id,p]:objects){
            if(work==0)return false;
            --work;
            if(!p.model||!p.visible||p.center.x+p.bound<low.x||p.center.y+p.bound<low.y||
               p.center.x-p.bound>high.x||p.center.y-p.bound>high.y)continue;
            for(const auto& tri:p.model->shape.visual){
                if(work==0)return false;
                --work;
                const auto world=game::CollisionTriangle::make(glm::vec3(p.transform*glm::vec4(tri.v0,1)),
                    glm::vec3(p.transform*glm::vec4(tri.v1,1)),glm::vec3(p.transform*glm::vec4(tri.v2,1)),0);
                const auto lo=glm::min(glm::min(glm::vec2(world.v0),glm::vec2(world.v1)),glm::vec2(world.v2));
                const auto hi=glm::max(glm::max(glm::vec2(world.v0),glm::vec2(world.v1)),glm::vec2(world.v2));
                if(world.normal.z>0&&hi.x>=low.x&&hi.y>=low.y&&lo.x<=high.x&&lo.y<=high.y&&!visit(world))return false;
            }
        }
        return true;
    };
    return sample(doors_)&&sample(placed_)&&sample(named_scene_);
}

bool WorldObjects::sweep_sphere(game::SphereSweep& sweep, std::vector<DoorHit>* hits,
                                const std::vector<std::uint8_t>* pass,
                                std::optional<std::uint64_t> ignored_estate_item) const {
    bool hit = false;
    for (const auto& [id, p] : doors_) {
        if (pass && std::find(pass->begin(), pass->end(), id) != pass->end()) continue;
        if (p.model && p.solid && game::sweep_sphere(p.collision_shape(), p.transform, p.inverse, p.scale, sweep)) {
            hit = true;
            if (hits) hits->push_back({id, p.type, sweep.t});
        }
    }
    // An item being adjusted cannot block its own preview.
    for (const auto& [id, p] : placed_)
        if (ignored_estate_item != id && p.model && p.solid &&
            game::sweep_sphere(p.model->shape, p.transform, p.inverse, p.scale, sweep))
            hit = true;
    for (const auto& [id, p] : named_scene_)
        if (p.model && p.solid && game::sweep_sphere(p.model->shape, p.transform, p.inverse, p.scale, sweep)) hit = true;
    return hit;
}

void WorldObjects::sweep_floor_switches(game::SphereSweep& sweep, std::vector<DoorHit>* hits) const {
    for (const auto& [id, p] : doors_)
        if (p.model && p.floor_switch &&
            game::sweep_sphere(p.collision_shape(), p.transform, p.inverse, p.scale, sweep) && hits)
            hits->push_back({id, p.type, sweep.t});
}

bool WorldObjects::trader_stall_at(const glm::vec3& feet) const {
    for (const auto& [id, p] : doors_)
        if (p.model && p.visible && p.floor_switch &&
            game::trader_stall_at_feet(p.type, p.collision_shape(), p.inverse, feet)) return true;
    return false;
}

void WorldObjects::touch_overlap(game::SphereSweep& sweep, std::vector<DoorHit>& hits) const {
    for (const auto& [id, p] : doors_)
        if (p.model && game::switch_acts_on_touch(p.type) &&
            game::sweep_sphere(p.collision_shape(), p.transform, p.inverse, p.scale, sweep))
            hits.push_back({id, p.type, sweep.t});
}

void WorldObjects::pick_actors(std::vector<game::PickActor>& actors, std::vector<PickRef>& refs,
                               bool include_passable) const {
    auto add = [&](const Placed& p, PickSource source, std::uint32_t id) {
        if (!p.model) return;
        // Camera sweeps and movement use collision immediately. Mouse selection follows the visual.
        if (include_passable && !drawable(p.model->gpu)) return;
        // The DLL's actor pick tests a model's passable triangles too, whatever the actor is (passes 1 and 2,
        // docs/mechanics.md "The four passes"); here only for a door or ground object with no solid triangle
        // (docs/unknowns.md).
        const bool is_door = source == PickSource::Door;
        if (include_passable && std::ranges::binary_search(dropped_keys_, p.motion_key)) return;
        const bool allow_proxy = include_passable && picks_passable(source);
        const auto triangles = p.model->shape.pick_triangles(allow_proxy);
        if (triangles.empty()) return;
        game::PickActor a;
        a.mask = p.pick_mask;
        a.invisible = !p.visible;
        a.position = p.center;
        a.bound_center = p.center;
        a.bound_radius = p.bound;
        a.static_mesh = true;
        const Placed* placed = &p;
        a.triangles = [placed, triangles](const game::PickTriangleSink& sink) {
            for (const auto& r : triangles) {
                game::PickTriangle t;
                t.v0 = glm::vec3(placed->transform * glm::vec4(r.v0, 1.0f));
                t.v1 = glm::vec3(placed->transform * glm::vec4(r.v1, 1.0f));
                t.v2 = glm::vec3(placed->transform * glm::vec4(r.v2, 1.0f));
                t.normal = game::normalize_or_zero(glm::cross(t.v0 - t.v1, t.v2 - t.v1));
                t.flags = r.flags;
                sink(t);
            }
        };
        actors.push_back(std::move(a));
        refs.push_back({is_door, id});
    };
    for (const auto& [id, p] : doors_) add(p, PickSource::Door, id);
    for (const auto& [id, p] : objects_) add(p, PickSource::GroundObject, id);
    for (const auto& [id, p] : named_scene_) {
        if (!game::is_ladder_actor(p.source.name)) continue;
        const auto before = refs.size();
        add(p, PickSource::GroundObject, id);
        if (refs.size() > before) refs.back().is_scene_ladder = true;
    }
    for (const auto& [key, p] : placed_) {
        std::size_t before = refs.size();
        add(p, PickSource::Placed, 0);
        if (refs.size() > before) {
            refs.back().is_placed = true;
            refs.back().re = static_cast<std::uint32_t>(key >> 32);
            refs.back().item = static_cast<std::uint32_t>(key & 0xffffffffu);
        }
    }
}

std::optional<std::uint8_t> WorldObjects::nearest_door(const glm::vec3& at, float yaw, float range) const {
    std::optional<std::uint8_t> best;
    float best_d = range;
    glm::vec2 facing(std::cos(yaw), std::sin(yaw));
    for (const auto& [id, p] : doors_) {
        if (!p.model || !p.visible || !drawable(p.model->gpu)) continue;
        glm::vec3 c = p.transform * glm::vec4(p.model->door_center.value_or(glm::vec3(0.0f)), 1.0f);
        glm::vec2 to = glm::vec2(c) - glm::vec2(at);
        float d = glm::length(to);
        if (d > best_d || std::ranges::binary_search(dropped_keys_, p.motion_key)) continue;
        if (d > 1e-3f && glm::dot(to / d, facing) < 0.5f) continue;
        best = id;
        best_d = d;
    }
    return best;
}

std::optional<glm::vec3> WorldObjects::door_center(std::uint8_t id) const {
    auto it = doors_.find(id);
    if (it == doors_.end() || !it->second.model || !it->second.model->door_center) return std::nullopt;
    return glm::vec3(it->second.transform * glm::vec4(*it->second.model->door_center, 1.0f));
}

float WorldObjects::door_radius(std::uint8_t id) const {
    auto it = doors_.find(id);
    return it == doors_.end() ? 0.0f : it->second.bound;
}

std::size_t WorldObjects::modelled_doors() const {
    return static_cast<std::size_t>(std::count_if(doors_.begin(), doors_.end(), [](const auto& kv) { return kv.second.model != nullptr; }));
}

} // namespace hailstone::app
