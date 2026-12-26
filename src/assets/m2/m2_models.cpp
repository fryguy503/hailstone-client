#include "assets/m2/m2_models.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <system_error>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/dbc/dbc.h"
#include "assets/file_ids.h"
#include "assets/gltf_mesh.h"
#include "assets/m2/m2.h"
#include "assets/m2/override_text.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/pack_kept.h"
#include "assets/texture_overrides.h"
#include "assets/zone_hooks.h"
#include "core/float_chars.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/path_utf8.h"

namespace hailstone::assets {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

// The lines of `text` without comments, numbered from 1, the empty ones left out.
std::vector<std::pair<std::size_t, std::string_view>> lines_of(std::string_view text) {
    std::vector<std::pair<std::size_t, std::string_view>> out;
    std::size_t number = 0;
    while (!text.empty()) {
        ++number;
        const auto end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (const auto hash = line.find('#'); hash != std::string_view::npos) line = line.substr(0, hash);
        line = trim(line);
        if (!line.empty()) out.emplace_back(number, line);
    }
    return out;
}

std::string_view as_text(const std::vector<std::byte>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

// The file of `dir` named `name` in any case, or nullopt.
std::optional<std::filesystem::path> file_in(const std::filesystem::path& dir, std::string_view name) {
    std::error_code ec;
    const std::string want = lower(name);
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec) && lower(path_utf8(it->path().filename())) == want) return it->path();
    return std::nullopt;
}

std::optional<std::filesystem::path> folder_in(const std::filesystem::path& dir, std::string_view name) {
    std::error_code ec;
    const std::string want = lower(name);
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec) && lower(path_utf8(it->path().filename())) == want) return it->path();
    return std::nullopt;
}

std::string base_name(std::string_view name) {
    if (const auto slash = name.find_last_of("\\/"); slash != std::string_view::npos) name.remove_prefix(slash + 1);
    return std::string(name);
}

// The skin of model `m2` (named `name`): the first of m2_skin_names the archives have, or nullopt.
std::optional<std::vector<std::byte>> archive_skin(const MpqArchiveSet& archives, std::string_view name,
                                                   const std::vector<std::byte>& m2) {
    for (const std::string& skin : m2_skin_names(name, m2))
        if (auto bytes = archives.read(skin)) return bytes;
    return std::nullopt;
}

// The same from the files of `dir` (each by its name without folders, in any case).
std::optional<std::vector<std::byte>> loose_skin(const std::filesystem::path& dir, std::string_view name,
                                                 const std::vector<std::byte>& m2) {
    for (const std::string& skin : m2_skin_names(name, m2))
        if (auto path = file_in(dir, base_name(skin))) return read_file(*path);
    return std::nullopt;
}

// A held item's M2 posed on the scene clock (CharacterMesh::PosedBones): its first sequence looping and its global
// sequences on their own, as its batches' material animations run (m2_batch_animation), billboard bones turned to the
// camera. A first sequence kept in an .anim file is not read: it stands at rest.
class M2ItemPoser final : public BonePoser {
public:
    explicit M2ItemPoser(std::shared_ptr<const M2Model> model) : model_(std::move(model)) {}
    std::size_t bone_count() const override { return model_->bones.size(); }
    void pose(std::uint64_t time_ms, const glm::mat4* camera_view, const glm::mat4& placed,
              std::vector<glm::mat4>& out) const override {
        const auto t = static_cast<std::uint32_t>(time_ms & 0xffffffffu); // the clock wraps as the client's does
        std::uint32_t in_sequence = 0;
        if (!model_->sequences.empty()) {
            const std::size_t keyed = m2_keyed_sequence(*model_, 0);
            const std::uint32_t length = keyed < model_->sequences.size() ? model_->sequences[keyed].duration : 0;
            in_sequence = length ? t % length : 0;
        }
        glm::mat3 view(1.0f);
        if (camera_view) view = m2_camera_frame(*camera_view, placed);
        m2_pose(*model_, 0, in_sequence, t, camera_view ? &view : nullptr, out);
    }

private:
    std::shared_ptr<const M2Model> model_;
};

// An M2 and its skin, as bytes, to the static mesh; `where` names it in errors. `replaceable`, when set, is the file
// drawn in every replaceable texture slot.
// `held`: a held item drawn animated (m2_static_mesh's `animate`). When a bone of it moves (m2_still), `bones` gets its
// own bones (ExtraItemModel::bones, `place` left for the caller), so the character renderer poses its moving parts;
// its effect plays only its particles and ribbons.
std::optional<Mesh> mesh_of(const std::vector<std::byte>& m2, const std::optional<std::vector<std::byte>>& skin,
                            const std::string& where, std::string* error, const std::string& replaceable = {},
                            bool held = false, std::shared_ptr<ItemBones>* bones = nullptr) {
    std::string why;
    auto model = read_m2(m2, &why);
    if (!model) {
        if (error) *error = why;
        return std::nullopt;
    }
    if (!skin) {
        if (error) *error = "no skin file (" + m2_skin_names(base_name(where), m2).front() + ")";
        return std::nullopt;
    }
    const auto s = read_m2_skin(*skin, &why);
    if (!s) {
        if (error) *error = why;
        return std::nullopt;
    }
    if (!replaceable.empty())
        for (M2Texture& t : model->textures)
            if (t.type != 0 || t.file.empty()) {
                t.type = 0;
                t.file = replaceable;
            }
    std::vector<std::string> skipped;
    // Its batches' animations, and its bones, sample this copy of the model, its replaceable textures filled in.
    const auto animate = held ? std::make_shared<const M2Model>(*model) : nullptr;
    auto mesh = m2_static_mesh(*model, *s, &skipped, &why, {}, animate);
    if (!mesh) {
        if (error) *error = why;
        return std::nullopt;
    }
    for (const std::string& reason : skipped) log::info("M2 {}: left out {}", where, reason);
    if (mesh->indices.empty()) {
        if (error) *error = "nothing of it is drawn";
        return std::nullopt;
    }
    // Each vertex's bones and weights, in the mesh's order (one a skin vertex, m2_static_mesh's).
    if (held && bones && !m2_still(*model) && mesh->vertices.size() == s->vertices.size()) {
        auto own = std::make_shared<ItemBones>();
        own->poser = std::make_shared<M2ItemPoser>(animate);
        own->bones.reserve(s->vertices.size());
        own->weights.reserve(s->vertices.size());
        for (const std::uint16_t k : s->vertices) {
            if (k >= model->vertices.size()) { // past the model's: m2_static_mesh left its triangles out
                own->bones.push_back({0, 0, 0, 0});
                own->weights.emplace_back(0.0f);
                continue;
            }
            const M2Vertex& v = model->vertices[k];
            own->bones.push_back(v.bone_indices);
            own->weights.emplace_back(v.bone_weights[0] / 255.0f, v.bone_weights[1] / 255.0f,
                                      v.bone_weights[2] / 255.0f, v.bone_weights[3] / 255.0f);
        }
        *bones = std::move(own);
    }
    return mesh;
}

std::optional<Mesh> load_m2_mesh(const std::filesystem::path& path, std::string* error,
                                 const std::string& replaceable = {}) {
    const auto bytes = read_file(path);
    if (!bytes) {
        if (error) *error = "cannot be read";
        return std::nullopt;
    }
    const auto skin = loose_skin(path.parent_path(), path_utf8(path.filename()), *bytes);
    return mesh_of(*bytes, skin, path_utf8(path.filename()), error, replaceable);
}

std::optional<Mesh> load_m2ref_mesh(const std::filesystem::path& path, std::string* error) {
    const auto bytes = read_file(path);
    if (!bytes) {
        if (error) *error = "cannot be read";
        return std::nullopt;
    }
    std::string why;
    const auto ref = parse_m2ref(as_text(*bytes), &why);
    if (!ref) {
        if (error) *error = why;
        return std::nullopt;
    }
    std::optional<Mesh> mesh;
    if (!ref->model.empty()) {
        const auto archives = pack_archives();
        if (!archives) {
            if (error) *error = "names a model in the archive folder, and the pack's m2/assets.txt names none, or its "
                                "archives do not open";
            return std::nullopt;
        }
        // A damaged archive entry throws: this model is refused, the zone's others still read.
        std::optional<std::vector<std::byte>> m2, skin;
        try {
            m2 = archives->read(ref->model);
            if (m2) skin = archive_skin(*archives, ref->model, *m2);
        } catch (const std::exception& e) {
            if (error) *error = e.what();
            return std::nullopt;
        }
        if (!m2) {
            if (error) *error = "the archive folder has no " + ref->model;
            return std::nullopt;
        }
        mesh = mesh_of(*m2, skin, ref->model, error, ref->texture);
    } else {
        mesh = load_m2_mesh(path.parent_path() / ref->file, error, ref->texture);
    }
    if (mesh) place_by_ref(*mesh, *ref);
    return mesh;
}

// The pack's m2/eq_item_model_overrides.txt and m2/item_visuals.txt, read: the blocks by number, and what is worked
// out from them once it is asked for.
struct ItemIndex {
    std::uint64_t generation = 0; // the pack's (TextureOverrides::generation) it was made for
    std::optional<std::filesystem::path> folder;
    std::map<std::uint32_t, EqItemModelOverride> entries;
    std::map<std::int32_t, ItemLook> item_visuals; // item_visuals.txt's [itemdbc <n>] blocks
    float item_scale = kM2ItemToEqScale;            // assets.txt's (PackAssets::item_scale)
    float spell_scale = kM2SpellToEqScale;          // assets.txt's (PackAssets::spell_scale)
    PackAssets assets;                              // assets.txt's archive folder and CASC install

    mutable std::mutex mutex;
    // Each number's look (its itemdbc's, its own keys over it), as asked for.
    mutable std::map<std::uint32_t, std::shared_ptr<const ItemLook>> looks;
    // The models read so far for this pack: each number's mesh, or null when it could not be read (logged once), and
    // its moving parts' bones when it has any.
    mutable std::map<std::uint32_t, std::shared_ptr<const Mesh>> meshes;
    mutable std::map<std::uint32_t, std::shared_ptr<const ItemBones>> bones;
    // The glows worked out so far, by number.
    mutable std::map<std::uint32_t, std::shared_ptr<const std::vector<ItemGlow>>> glows;
    // The archive folder's tables, read when an itemdbc first needs them.
    mutable std::shared_ptr<const ItemDbcTables> tables;
};

std::mutex item_index_mutex;
PackKept<const ItemIndex> item_index_kept;

// Looks tried in game (m2_try_item_look), by their numbers from kFirstTriedItemModel up: kept whatever pack is set.
std::mutex tried_items_mutex;
std::map<std::uint32_t, EqItemModelOverride> tried_items;
std::uint32_t next_tried_item = kFirstTriedItemModel;

// IT<number>'s block: the pack's, else a look tried in game; nullopt for neither.
std::optional<EqItemModelOverride> entry_of(const ItemIndex& index, std::uint32_t number) {
    if (const auto it = index.entries.find(number); it != index.entries.end()) return it->second;
    if (number < kFirstTriedItemModel) return std::nullopt;
    std::lock_guard lock(tried_items_mutex);
    if (const auto it = tried_items.find(number); it != tried_items.end()) return it->second;
    return std::nullopt;
}
bool any_tried_items() {
    std::lock_guard lock(tried_items_mutex);
    return !tried_items.empty();
}

// The index for the pack in use, made again each time the pack is set (TextureOverrides::generation).
std::shared_ptr<const ItemIndex> item_index() {
    const std::uint64_t generation = texture_overrides().generation();
    std::lock_guard lock(item_index_mutex);
    bool back = false;
    if (auto kept = item_index_kept.find(generation, &back)) {
        // The pack before again (TextureOverrides::use_folder): its archives, which set_mpq_folder kept open.
        if (back) set_mpq_folder(kept->assets.mpq, kept->assets.mpq_locale, kept->assets.casc);
        return kept;
    }
    const std::filesystem::path pack = texture_overrides().folder();
    auto index = std::make_shared<ItemIndex>();
    index->generation = generation;

    if (!pack.empty()) {
        index->folder = folder_in(pack, "m2");
        // The folder of before, with its IT<n>.m2ref files: no longer read.
        if (folder_in(pack, "items"))
            log::warn("the texture pack's items/ folder is not read; item models are [model <n>] blocks of "
                      "m2/eq_item_model_overrides.txt (docs/m2-models.md \"Item models\")");
    }
    if (index->folder) {
        if (const auto list = file_in(*index->folder, "eq_item_model_overrides.txt")) {
            if (const auto bytes = read_file(*list)) {
                std::vector<std::string> problems;
                for (EqItemModelOverride& o : parse_eq_item_model_overrides(as_text(*bytes), &problems))
                    index->entries[static_cast<std::uint32_t>(o.number)] = std::move(o);
                for (const std::string& p : problems) log::warn("m2/eq_item_model_overrides.txt: {}", p);
            } else {
                log::warn("m2/eq_item_model_overrides.txt cannot be read");
            }
        }
        if (const auto list = file_in(*index->folder, "item_visuals.txt")) {
            if (const auto bytes = read_file(*list)) {
                std::vector<std::string> problems;
                for (ItemDbcBlock& b : parse_item_visuals(as_text(*bytes), &problems))
                    index->item_visuals[b.itemdbc] = std::move(b.look);
                for (const std::string& p : problems) log::warn("m2/item_visuals.txt: {}", p);
            } else {
                log::warn("m2/item_visuals.txt cannot be read");
            }
        }
        log::info("m2/: {} item models, {} item looks in item_visuals.txt", index->entries.size(),
                  index->item_visuals.size());
    }
    // The pack's archive folder, set for everything that reads the archives (pack_archives).
    PackAssets assets;
    if (index->folder) {
        if (const auto file = file_in(*index->folder, "assets.txt")) {
            if (const auto bytes = read_file(*file)) {
                std::vector<std::string> problems;
                assets = parse_pack_assets(as_text(*bytes), pack, &problems);
                for (const std::string& p : problems) log::warn("m2/assets.txt: {}", p);
            } else {
                log::warn("m2/assets.txt cannot be read");
            }
        }
    }
    if (assets.mpq.empty()) log::info("archive folder: none (the texture pack's m2/assets.txt names no mpq)");
    else log::info("archive folder: {} (the texture pack's m2/assets.txt)", path_utf8(assets.mpq));
    if (!assets.casc.folder.empty())
        log::info("CASC install: {} (the texture pack's m2/assets.txt)", path_utf8(assets.casc.folder));
    set_mpq_folder(assets.mpq, assets.mpq_locale, assets.casc);
    index->assets = assets;
    index->item_scale = assets.item_scale;
    if (assets.item_scale != kM2ItemToEqScale)
        log::info("m2/: item models drawn {} times their size (item_scale)", assets.item_scale);
    index->spell_scale = assets.spell_scale;
    if (assets.spell_scale != kM2SpellToEqScale)
        log::info("m2/: spell looks' models drawn {} times their size (spell_scale)", assets.spell_scale);
    item_index_kept.keep(index);
    return index;
}

// The archive folder's item tables, read once for the pack (none without the folder).
std::shared_ptr<const ItemDbcTables> item_tables(const ItemIndex& index) {
    {
        std::lock_guard lock(index.mutex);
        if (index.tables) return index.tables;
    }
    auto tables = std::make_shared<ItemDbcTables>();
    if (const auto archives = mpq_archives()) { // set by item_index for the pack
        std::vector<std::string> problems;
        *tables = ItemDbcTables::read(*archives, &problems);
        for (const std::string& p : problems) log::warn("itemdbc: {}", p);
    } else {
        log::warn("itemdbc: the archive folder (the pack's m2/assets.txt) is not named or does not open");
    }
    std::lock_guard lock(index.mutex);
    if (!index.tables) index.tables = tables;
    return index.tables;
}

// The file `name` in m2/: by its name in any case, else a path under it; nullopt for none.
std::optional<std::filesystem::path> loose_item_file(const std::string& name,
                                                     const std::optional<std::filesystem::path>& folder) {
    if (!folder) return std::nullopt;
    if (auto path = file_in(*folder, name)) return path;
    const std::u8string utf8(name.begin(), name.end());
    std::filesystem::path relative(utf8);
    if (relative.is_absolute() || relative.has_root_name()) return std::nullopt;
    std::error_code ec;
    if (std::filesystem::is_regular_file(*folder / relative, ec)) return *folder / relative;
    return std::nullopt;
}

// Whether item_m2 would find the M2 `name`: in the archive folder (or its CASC install), else in m2/.
bool item_model_held(const std::string& name, const std::optional<std::filesystem::path>& folder) {
    if (const auto archives = mpq_archives()) {
        try {
            if (archives->source(name) || archives->in_casc(name)) return true;
        } catch (const std::exception&) {
            return true; // there, but damaged: item_m2 says so when it reads it
        }
    }
    return loose_item_file(name, folder).has_value();
}

// IT<number>'s look: its block's itemdbc's (item_visuals.txt's block, else the archive folder's tables), its own keys
// over it; null when the pack has no block for it.
std::shared_ptr<const ItemLook> item_look_of(const ItemIndex& index, std::uint32_t number) {
    const auto block = entry_of(index, number);
    if (!block) return nullptr;
    {
        std::lock_guard lock(index.mutex);
        if (const auto l = index.looks.find(number); l != index.looks.end()) return l->second;
    }
    const EqItemModelOverride& o = *block;
    ItemLook base;
    if (o.itemdbc != 0) {
        const auto v = index.item_visuals.find(o.itemdbc);
        const ItemLook* listed = v == index.item_visuals.end() ? nullptr : &v->second;
        bool fell_back = false;
        if (auto found = itemdbc_base_look(
                listed, [&] { return item_tables(index)->entry(o.itemdbc); },
                [&](const std::string& name) { return item_model_held(name, index.folder); }, &fell_back)) {
            base = std::move(*found);
            if (fell_back)
                log::info("m2/item_visuals.txt: [itemdbc {}]: {} is in neither the archive folder nor m2/; the "
                          "archive folder's own row is drawn ({})",
                          o.itemdbc, listed->m2model, base.m2model);
        } else {
            log::warn("m2/eq_item_model_overrides.txt: [model {}]: itemdbc {} is neither in item_visuals.txt nor a "
                      "held item of the archive folder's Item.dbc",
                      number, o.itemdbc);
        }
    }
    auto look = std::make_shared<const ItemLook>(merge_looks(std::move(base), o.look));
    if (look->m2model.empty() && number >= kFirstExtraItemModel)
        log::warn("m2/eq_item_model_overrides.txt: [model {}]: no model", number);
    std::lock_guard lock(index.mutex);
    return index.looks.try_emplace(number, std::move(look)).first->second;
}

// An item's M2 and its skin: the bytes, and the name to give it in messages.
struct ItemM2 {
    std::vector<std::byte> m2;
    std::optional<std::vector<std::byte>> skin;
    std::string where;
};

// The M2 `name`: a name in the archive folder, else a file in m2/ by its name in any case, else a path under it;
// nullopt with `error` set when there is none.
std::optional<ItemM2> item_m2(const std::string& name, const std::optional<std::filesystem::path>& folder,
                              std::string* error) {
    if (const auto archives = mpq_archives()) {
        std::optional<std::vector<std::byte>> m2;
        try {
            m2 = archives->read(name);
        } catch (const std::exception& e) {
            log::warn("m2/eq_item_model_overrides.txt: {}: {}", name, e.what());
        }
        if (m2) {
            auto skin = archive_skin(*archives, name, *m2);
            return ItemM2{std::move(*m2), std::move(skin), name};
        }
    }
    const std::optional<std::filesystem::path> path = loose_item_file(name, folder);
    if (!path) {
        if (error) *error = "neither the archive folder nor m2/ has " + name;
        return std::nullopt;
    }
    auto bytes = read_file(*path);
    if (!bytes) {
        if (error) *error = path_utf8(path->filename()) + " cannot be read";
        return std::nullopt;
    }
    auto skin = loose_skin(path->parent_path(), path_utf8(path->filename()), *bytes);
    return ItemM2{std::move(*bytes), std::move(skin), path_utf8(path->filename())};
}

// How `o` places its model: scale, roll, tilt, turn, then the offset. `item_scale`: the M2 items' size over EQ's
// (kM2ItemToEqScale, or the pack's item_scale) for a model drawn as an M2, times the block's own; 1 for the game's own
// model (a block that only puts glows on it).
M2Ref placement_of(const EqItemModelOverride& o, float item_scale = 1.0f) {
    M2Ref place;
    place.scale = o.scale * item_scale;
    place.turn = o.turn;
    place.roll = o.roll;
    place.tilt = o.tilt;
    place.offset = o.offset;
    return place;
}

glm::mat4 placement_matrix(const M2Ref& ref) {
    return glm::translate(glm::mat4(1.0f), ref.offset) *
           glm::rotate(glm::mat4(1.0f), glm::radians(ref.turn), glm::vec3(0.0f, 0.0f, 1.0f)) *
           glm::rotate(glm::mat4(1.0f), glm::radians(ref.tilt), glm::vec3(0.0f, 1.0f, 0.0f)) *
           glm::rotate(glm::mat4(1.0f), glm::radians(ref.roll), glm::vec3(1.0f, 0.0f, 0.0f)) *
           glm::scale(glm::mat4(1.0f), glm::vec3(ref.scale));
}

// The mesh of IT<number>, read once for the pack; null when the pack has none for it or it does not read.
std::shared_ptr<const Mesh> item_mesh_of(std::uint32_t number) {
    const auto index = item_index();
    const auto look = item_look_of(*index, number);
    if (!look || look->m2model.empty()) return nullptr;
    {
        std::lock_guard lock(index->mutex);
        if (const auto m = index->meshes.find(number); m != index->meshes.end()) return m->second;
    }
    // Read outside the lock: two threads may both read it, and the first one kept is used. A damaged archive entry
    // throws; that too is kept as none, so it is not read and logged again at each lookup.
    std::string why;
    std::shared_ptr<const Mesh> made;
    std::shared_ptr<ItemBones> bones;
    try {
        if (auto m2 = item_m2(look->m2model, index->folder, &why))
            if (auto mesh = mesh_of(m2->m2, m2->skin, m2->where, &why, look->m2texture,
                                    look->own_effects.value_or(true), &bones)) {
                const M2Ref place = placement_of(*entry_of(*index, number), index->item_scale);
                place_by_ref(*mesh, place);
                if (bones) bones->place = placement_matrix(place);
                mesh->name = "IT" + std::to_string(number);
                made = std::make_shared<const Mesh>(std::move(*mesh));
            }
    } catch (const std::exception& e) {
        why = e.what();
        bones.reset();
    }
    std::lock_guard lock(index->mutex);
    if (made && bones) index->bones.try_emplace(number, std::move(bones));
    const auto [slot, fresh] = index->meshes.try_emplace(number, made);
    if (fresh && !made) log::warn("m2/eq_item_model_overrides.txt: [model {}]: {}", number, why);
    return slot->second;
}

// The glows of IT<number> (ItemModelSource::glows), worked out once for the pack: its look's effect slots, and its
// M2's own particles and ribbons. On an M2 a slot is at the model's attachment of that number, and left out when the
// model has none (CM2Model::AttachToParent does not attach it); on the game's own model, which has no attachments, at
// its origin (Hailstone's: the game draws no such glow). Each is placed with the model (scale, turns, offset) and
// scaled with it. The M2's own particles and ribbons, unless own_effects = no, are one more, placed and turned exactly
// as its mesh is; its moving parts are posed with the character holding it (ExtraItemModel::bones, docs/m2-models.md
// "Item models").
std::shared_ptr<const std::vector<ItemGlow>> item_glows_of(std::uint32_t number) {
    static const auto none = std::make_shared<const std::vector<ItemGlow>>();
    const auto index = item_index();
    const auto look = item_look_of(*index, number);
    if (!look) return none;
    const bool any = std::any_of(look->effects.begin(), look->effects.end(), [](const ItemGlowSlot& e) {
        return !e.m2model.empty() && lower(e.m2model) != "none";
    });
    const bool own_parts = !look->m2model.empty() && look->own_effects.value_or(true);
    if (!any && !own_parts) return none;
    {
        std::lock_guard lock(index->mutex);
        if (const auto g = index->glows.find(number); g != index->glows.end()) return g->second;
    }
    // The item's own M2, for its attachments and its moving parts.
    std::optional<M2Model> model;
    if (!look->m2model.empty()) {
        std::string why;
        try {
            if (auto m2 = item_m2(look->m2model, index->folder, &why)) {
                model = read_m2(m2->m2, &why);
            }
        } catch (const std::exception& e) { // a damaged archive entry: no glows, kept as such below
            model.reset();
            why = e.what();
        }
        if (!model) log::warn("m2/eq_item_model_overrides.txt: [model {}]: no glows: {}", number, why);
    }
    const M2Ref place =
        placement_of(*entry_of(*index, number), look->m2model.empty() ? 1.0f : index->item_scale);
    const glm::mat4 placed = placement_matrix(place);
    auto glows = std::make_shared<std::vector<ItemGlow>>();
    // Its particles and ribbons: its moving parts are posed with the character that holds it (ExtraItemModel::bones).
    if (own_parts && model && (!model->particle_emitters.empty() || !model->ribbons.empty())) {
        ItemGlow g;
        g.model = m2_file_name(look->m2model);
        g.own = true;
        g.position = place.offset;
        g.turn = glm::mat3(placement_matrix(M2Ref{.turn = place.turn, .roll = place.roll, .tilt = place.tilt}));
        g.scale = place.scale;
        glows->push_back(std::move(g));
    }
    for (std::size_t i = 0; i < 5; ++i) {
        const ItemGlowSlot& slot = look->effects[i];
        if (slot.m2model.empty() || lower(slot.m2model) == "none") continue;
        glm::vec3 at{0.0f};
        if (!look->m2model.empty()) {
            const M2Attachment* a = model ? m2_attachment(*model, static_cast<std::uint32_t>(i)) : nullptr;
            if (!a) {
                if (model)
                    log::info("m2/eq_item_model_overrides.txt: [model {}]: {} has no attachment {}; its glow {} is "
                              "left out",
                              number, look->m2model, i, slot.m2model);
                continue;
            }
            // The static mesh is the model's vertices as stored (its bones at rest), so the point is too.
            at = a->position;
        }
        ItemGlow g;
        g.model = m2_file_name(slot.m2model);
        g.position = glm::vec3(placed * glm::vec4(at, 1.0f));
        g.scale = slot.scale.value_or(1.0f) * place.scale;
        glows->push_back(std::move(g));
    }
    std::lock_guard lock(index->mutex);
    return index->glows.try_emplace(number, std::move(glows)).first->second;
}

// The look keys an eq_item_model_overrides.txt or item_visuals.txt block may give, into `look`: true when `k` is
// one (`bad` says why its value does not read), false for another key.
bool read_look_key(const OverrideKey& k, ItemLook& look, const std::function<void(const std::string&)>& bad) {
    const std::string& key = k.key;
    if (key == "m2model") {
        look.m2model = k.value;
    } else if (key == "m2texture") {
        look.m2texture = k.value;
    } else if (key == "kind") {
        const std::string v = lower(k.value);
        if (v == "other") look.kind = HeldKind::Other;
        else if (v == "blade") look.kind = HeldKind::Blade;
        else if (v == "shield") look.kind = HeldKind::Shield;
        else if (v == "whip") look.kind = HeldKind::Whip;
        else bad("not other, blade, shield or whip");
    } else if (key == "own_effects") {
        const auto v = override_yes_no(k.value);
        if (!v) bad("not yes or no");
        else look.own_effects = *v;
    } else if (key.size() == 7 + 8 && key.starts_with("effect") && key[6] >= '0' && key[6] <= '4' &&
               key.substr(7) == "_m2model") {
        if (k.value.empty()) bad("no model (a name, or none)");
        else look.effects[static_cast<std::size_t>(key[6] - '0')].m2model = k.value;
    } else if (key.size() == 7 + 6 && key.starts_with("effect") && key[6] >= '0' && key[6] <= '4' &&
               key.substr(7) == "_scale") {
        const auto v = override_float(k.value);
        if (!v || *v <= 0.0f) bad("not a positive number");
        else look.effects[static_cast<std::size_t>(key[6] - '0')].scale = *v;
    } else {
        return false;
    }
    return true;
}

// A held item's swing sounds by its Item.dbc subclass, Hailstone's (the game's rules key on EQ model numbers): the
// edged and pointed weapons (axes, polearms, swords, fist weapons, daggers, spears) as blades, the rest as other.
HeldKind kind_of(std::uint32_t inventory_type, std::uint32_t subclass) {
    if (inventory_type == 14) return HeldKind::Shield; // INVTYPE_SHIELD
    switch (subclass) {
    case 0: case 1: case 6: case 7: case 8: case 13: case 15: case 17: return HeldKind::Blade;
    default: return HeldKind::Other;
    }
}

// Held: INVTYPE_WEAPON (13), SHIELD (14), RANGED (15), 2HWEAPON (17), WEAPONMAINHAND (21), WEAPONOFFHAND (22),
// HOLDABLE (23), THROWN (25), RANGEDRIGHT (26).
bool held_inventory_type(std::uint32_t t) {
    return t == 13 || t == 14 || t == 15 || t == 17 || t == 21 || t == 22 || t == 23 || t == 25 || t == 26;
}

const char* kind_name(HeldKind k) {
    switch (k) {
    case HeldKind::Other: return "other";
    case HeldKind::Blade: return "blade";
    case HeldKind::Shield: return "shield";
    case HeldKind::Whip: return "whip";
    default: return "";
    }
}

} // namespace

std::optional<M2Ref> parse_m2ref(std::string_view text, std::string* error) {
    M2Ref ref;
    auto fail = [&](std::size_t line, const std::string& why) -> std::optional<M2Ref> {
        if (error) *error = "line " + std::to_string(line) + ": " + why;
        return std::nullopt;
    };
    for (const auto& [number, line] : lines_of(text)) {
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) return fail(number, "not key = value");
        const std::string key = lower(trim(line.substr(0, eq)));
        const std::string_view value = trim(line.substr(eq + 1));
        if (key == "model") {
            ref.model = std::string(value);
        } else if (key == "file") {
            const std::u8string utf8(value.begin(), value.end());
            ref.file = std::filesystem::path(utf8);
            if (ref.file.is_absolute() || ref.file.has_root_name())
                return fail(number, "file must be relative to the .m2ref");
        } else if (key == "scale") {
            const auto v = finite_float_from_text<float>(value);
            if (!v || *v <= 0.0f) return fail(number, "scale is not a positive number");
            ref.scale = *v;
        } else if (key == "texture") {
            ref.texture = std::string(value);
        } else if (key == "turn" || key == "roll" || key == "tilt") {
            const auto v = finite_float_from_text<float>(value);
            if (!v) return fail(number, key + " is not a number");
            (key == "turn" ? ref.turn : key == "roll" ? ref.roll : ref.tilt) = *v;
        } else if (key == "offset") {
            std::string_view rest = value;
            for (int i = 0; i < 3; ++i) {
                rest = trim(rest);
                const auto end = std::min(rest.find_first_of(" \t"), rest.size());
                const auto v = finite_float_from_text<float>(rest.substr(0, end));
                if (!v) return fail(number, "offset is not three numbers");
                ref.offset[i] = *v;
                rest.remove_prefix(end);
            }
            if (!trim(rest).empty()) return fail(number, "offset is not three numbers");
        } else if (key == "kind") {
            const std::string k = lower(value);
            if (k == "other") ref.kind = HeldKind::Other;
            else if (k == "blade") ref.kind = HeldKind::Blade;
            else if (k == "shield") ref.kind = HeldKind::Shield;
            else if (k == "whip") ref.kind = HeldKind::Whip;
            else return fail(number, "kind is not other, blade, shield or whip");
        } else {
            return fail(number, "unknown key " + key);
        }
    }
    if (ref.model.empty() == ref.file.empty()) {
        if (error) *error = "needs one of model = (a name in the archive folder) or file = (an .m2 beside it)";
        return std::nullopt;
    }
    return ref;
}

std::vector<EqItemModelOverride> parse_eq_item_model_overrides(std::string_view text,
                                                               std::vector<std::string>* problems) {
    std::vector<EqItemModelOverride> out;
    auto problem = [&](std::size_t line, const std::string& why) {
        if (problems) problems->push_back("line " + std::to_string(line) + ": " + why);
    };
    for (const OverrideBlock& block : parse_override_blocks(text, problems)) {
        const std::string name = "[" + block.kind + " " + std::to_string(block.number) + "]";
        if (block.kind != "model") {
            problem(block.line, name + " is not a [model <n>] block; skipped");
            continue;
        }
        EqItemModelOverride o;
        o.number = block.number;
        bool ok = true;
        for (const OverrideKey& k : block.keys) {
            const auto bad = [&](const std::string& why) {
                problem(k.line, name + " " + k.key + ": " + why + "; the block is left out");
                ok = false;
            };
            const std::string& key = k.key;
            if (read_look_key(k, o.look, bad)) {
            } else if (key == "itemdbc") {
                const auto v = override_number(k.value);
                if (!v) bad("not a number from 1 to 2147483647");
                else o.itemdbc = *v;
            } else if (key == "scale") {
                const auto v = override_float(k.value);
                if (!v || *v <= 0.0f) bad("not a positive number");
                else o.scale = *v;
            } else if (key == "turn" || key == "roll" || key == "tilt") {
                const auto v = override_float(k.value);
                if (!v) bad("not a number");
                else (key == "turn" ? o.turn : key == "roll" ? o.roll : o.tilt) = *v;
            } else if (key == "offset") {
                const auto v = override_vec3(k.value);
                if (!v) bad("not three numbers (x y z)");
                else o.offset = *v;
            } else {
                problem(k.line, name + ": unknown key " + key + "; skipped");
            }
        }
        if (!ok) continue;
        if (o.look.m2model.empty() && o.itemdbc == 0 &&
            static_cast<std::uint32_t>(o.number) >= kFirstExtraItemModel) {
            problem(block.line, name + ": from " + std::to_string(kFirstExtraItemModel) +
                                    " up a model needs m2model or itemdbc; the block is left out");
            continue;
        }
        out.push_back(std::move(o));
    }
    return out;
}

std::vector<ItemDbcBlock> parse_item_visuals(std::string_view text, std::vector<std::string>* problems) {
    std::vector<ItemDbcBlock> out;
    auto problem = [&](std::size_t line, const std::string& why) {
        if (problems) problems->push_back("line " + std::to_string(line) + ": " + why);
    };
    for (const OverrideBlock& block : parse_override_blocks(text, problems)) {
        const std::string name = "[" + block.kind + " " + std::to_string(block.number) + "]";
        if (block.kind != "itemdbc") {
            problem(block.line, name + " is not an [itemdbc <n>] block; skipped");
            continue;
        }
        ItemDbcBlock b;
        b.itemdbc = block.number;
        bool ok = true;
        for (const OverrideKey& k : block.keys) {
            const auto bad = [&](const std::string& why) {
                problem(k.line, name + " " + k.key + ": " + why + "; the block is left out");
                ok = false;
            };
            if (!read_look_key(k, b.look, bad)) problem(k.line, name + ": unknown key " + k.key + "; skipped");
        }
        if (ok) out.push_back(std::move(b));
    }
    return out;
}

ItemLook merge_looks(ItemLook base, const ItemLook& own) {
    if (!own.m2model.empty()) base.m2model = own.m2model;
    if (!own.m2texture.empty()) base.m2texture = own.m2texture;
    if (own.kind != HeldKind::Default) base.kind = own.kind;
    if (own.own_effects) base.own_effects = own.own_effects;
    for (std::size_t i = 0; i < own.effects.size(); ++i) {
        if (!own.effects[i].m2model.empty()) base.effects[i].m2model = own.effects[i].m2model;
        if (own.effects[i].scale) base.effects[i].scale = own.effects[i].scale;
    }
    return base;
}

std::optional<ItemLook> itemdbc_base_look(const ItemLook* listed,
                                          const std::function<std::optional<ItemDbcEntry>()>& tabled,
                                          const std::function<bool(const std::string&)>& held, bool* fell_back) {
    if (fell_back) *fell_back = false;
    if (listed && (listed->m2model.empty() || held(listed->m2model))) return *listed;
    if (auto entry = tabled()) {
        if (fell_back) *fell_back = listed != nullptr;
        return std::move(entry->look);
    }
    if (listed) return *listed; // drawn as before: item_m2 says the model is missing
    return std::nullopt;
}

ItemDbcTables ItemDbcTables::read(const MpqArchiveSet& archives, std::vector<std::string>* problems,
                                  const std::filesystem::path& definitions) {
    ItemDbcTables t;
    std::vector<std::string> dbc_problems;
    std::vector<std::string>* const all = problems;
    problems = &dbc_problems;
    auto table = [&](const char* name) -> std::optional<DbcTable> {
        std::optional<std::vector<std::byte>> bytes;
        std::string why = "not in the archive folder";
        try {
            bytes = archives.read(name);
        } catch (const std::exception& e) {
            why = e.what();
        }
        std::optional<DbcTable> out;
        if (bytes) out = read_dbc(*bytes, &why);
        if (!out && problems) problems->push_back(std::string(name) + ": " + why);
        return out;
    };
    t.items_ = table("DBFilesClient\\Item.dbc");
    if (!t.items_) {
        // Cataclysm and Mists of Pandaria keep it as a WDB2 .db2 in the archives, its columns Item.dbc's.
        dbc_problems.clear();
        t.items_ = table("DBFilesClient\\Item.db2");
    }
    t.displays_ = table("DBFilesClient\\ItemDisplayInfo.dbc");
    t.visuals_ = table("DBFilesClient\\ItemVisuals.dbc");
    t.effects_ = table("DBFilesClient\\ItemVisualEffects.dbc");
    problems = all;
    if (t.items_ && t.displays_) {
        if (problems) problems->insert(problems->end(), dbc_problems.begin(), dbc_problems.end());
        return t;
    }

    // A CASC install's DB2 tables, their columns by name.
    std::vector<std::string> db2_problems;
    auto db2 = [&](std::string_view name) {
        std::string why;
        auto out = Db2NamedTable::read(archives, name, definitions, &why);
        if (!out) db2_problems.push_back(why);
        return out;
    };
    t.items2_ = db2("Item");
    t.modified2_ = db2("ItemModifiedAppearance");
    t.appearances2_ = db2("ItemAppearance");
    t.displays2_ = db2("ItemDisplayInfo");
    t.model_files2_ = db2("ModelFileData");
    t.texture_files2_ = db2("TextureFileData");
    t.visuals2_ = db2("ItemVisuals");
    if (t.items2_ && t.modified2_ && t.appearances2_ && t.displays2_ && t.model_files2_) {
        t.modified2_->index_by(t.modified2_->column("ItemID"));
        t.model_files2_->index_by(t.model_files2_->column("ModelResourcesID"));
        if (t.texture_files2_) t.texture_files2_->index_by(t.texture_files2_->column("MaterialResourcesID"));
        if (problems) problems->insert(problems->end(), db2_problems.begin(), db2_problems.end());
        return t;
    }
    t.items2_.reset();
    if (problems) {
        problems->insert(problems->end(), dbc_problems.begin(), dbc_problems.end());
        problems->insert(problems->end(), db2_problems.begin(), db2_problems.end());
    }
    return t;
}

std::optional<ItemDbcEntry> ItemDbcTables::entry_db2(std::int32_t itemdbc) const {
    const auto row = items2_->row_of(static_cast<std::uint32_t>(itemdbc));
    if (!row) return std::nullopt;
    ItemDbcEntry e;
    e.itemdbc = itemdbc;
    e.item_class = items2_->u32(*row, items2_->column("ClassID"));
    e.subclass = items2_->u32(*row, items2_->column("SubclassID"));
    e.inventory_type = items2_->u32(*row, items2_->column("InventoryType"));
    if (!held_inventory_type(e.inventory_type)) return std::nullopt;
    // Its default appearance: the one of modifier 0, else the first by order (docs/unknowns.md "A CASC install's
    // creature, item and spell looks").
    const Db2Column* modifier = modified2_->column("ItemAppearanceModifierID");
    const Db2Column* order = modified2_->column("OrderIndex");
    auto better = [&](std::uint32_t a, std::uint32_t b) {
        const bool a0 = modified2_->u32(a, modifier) == 0, b0 = modified2_->u32(b, modifier) == 0;
        if (a0 != b0) return a0;
        return modified2_->u32(a, order) < modified2_->u32(b, order);
    };
    std::optional<std::uint32_t> chosen;
    const Db2Column* item = modified2_->column("ItemID");
    for (const std::uint32_t m : modified2_->rows_with(item, static_cast<std::uint32_t>(itemdbc)))
        if (!chosen || better(m, *chosen)) chosen = m;
    if (!chosen) return std::nullopt;
    const auto arow = appearances2_->row_of(modified2_->u32(*chosen, modified2_->column("ItemAppearanceID")));
    if (!arow) return std::nullopt;
    e.display = appearances2_->i32(*arow, appearances2_->column("ItemDisplayInfoID"));
    const auto drow = displays2_->row_of(static_cast<std::uint32_t>(e.display));
    if (!drow) return std::nullopt;
    // A model resource's file, and a material resource's: the first row of the resource (a weapon has one).
    auto first_file = [](const Db2NamedTable* files, const char* resource, std::uint32_t id) -> std::uint32_t {
        if (!files || id == 0) return 0;
        const auto& rows = files->rows_with(files->column(resource), id);
        return rows.empty() ? 0 : files->id(rows.front());
    };
    const std::uint32_t model = first_file(&*model_files2_, "ModelResourcesID",
                                           displays2_->u32(*drow, displays2_->column("ModelResourcesID"), 0));
    if (model == 0) return std::nullopt;
    e.model_name = file_id_name(model, "m2");
    e.look.m2model = e.model_name;
    if (const std::uint32_t texture =
            first_file(texture_files2_ ? &*texture_files2_ : nullptr, "MaterialResourcesID",
                       displays2_->u32(*drow, displays2_->column("ModelMaterialResourcesID"), 0)))
        e.look.m2texture = file_id_name(texture, "blp");
    e.look.kind = kind_of(e.inventory_type, e.subclass);
    e.item_visual = displays2_->i32(*drow, displays2_->column("ItemVisual"));
    if (e.item_visual != 0 && visuals2_)
        if (const auto vrow = visuals2_->row_of(static_cast<std::uint32_t>(e.item_visual)))
            for (std::uint32_t i = 0; i < 5; ++i)
                if (const std::uint32_t file = visuals2_->u32(*vrow, visuals2_->column("ModelFileID"), i))
                    e.look.effects[i].m2model = file_id_name(file, "m2");
    return e;
}

std::optional<ItemDbcEntry> ItemDbcTables::entry(std::int32_t itemdbc) const {
    if (items2_) return entry_db2(itemdbc);
    if (!items_ || !displays_) return std::nullopt;
    const auto row = items_->row_of(itemdbc);
    if (!row) return std::nullopt;
    // ItemRec: id, class, subclass, sound override subclass, material, display, inventory type, sheathe type.
    ItemDbcEntry e;
    e.itemdbc = itemdbc;
    e.item_class = items_->u32(*row, 1);
    e.subclass = items_->u32(*row, 2);
    e.display = items_->i32(*row, 5);
    e.inventory_type = items_->u32(*row, 6);
    if (!held_inventory_type(e.inventory_type)) return std::nullopt;
    const auto drow = displays_->row_of(e.display);
    if (!drow) return std::nullopt;
    // ItemDisplayInfoRec: id, model names (2), model textures (2), ..., item visual, particle colour: the last two
    // (fields 23 and 24 of 25 to 4.3.4; 24 and 25 of 26 in Mists of Pandaria, a ninth texture before them).
    e.model_name = std::string(displays_->string(*drow, 1));
    if (e.model_name.empty()) return std::nullopt;
    const std::string texture(displays_->string(*drow, 3));
    e.item_visual = displays_->fields() >= 25 ? displays_->i32(*drow, displays_->fields() - 2) : 0;
    const std::string folder =
        e.inventory_type == 14 ? "Item\\ObjectComponents\\Shield\\" : "Item\\ObjectComponents\\Weapon\\";
    e.look.m2model = m2_file_name(folder + e.model_name);
    if (!texture.empty()) e.look.m2texture = folder + texture + ".blp";
    e.look.kind = kind_of(e.inventory_type, e.subclass);
    // ItemVisualsRec: id, the 5 slots' ItemVisualEffects ids; ItemVisualEffectsRec: id, the model's name.
    if (e.item_visual != 0 && visuals_ && effects_)
        if (const auto vrow = visuals_->row_of(e.item_visual))
            for (std::uint32_t i = 0; i < 5; ++i)
                if (const auto erow = effects_->row_of(visuals_->i32(*vrow, 1 + i)))
                    if (const auto model = effects_->string(*erow, 1); !model.empty())
                        e.look.effects[i].m2model = m2_file_name(model);
    return e;
}

std::vector<ItemDbcEntry> ItemDbcTables::held_entries() const {
    std::vector<ItemDbcEntry> out;
    if (items2_) {
        for (std::uint32_t row = 0; row < items2_->rows(); ++row)
            if (auto e = entry_db2(static_cast<std::int32_t>(items2_->id(row)))) out.push_back(std::move(*e));
    } else if (items_) {
        for (std::uint32_t row = 0; row < items_->rows(); ++row)
            if (auto e = entry(items_->i32(row, 0))) out.push_back(std::move(*e));
    }
    std::sort(out.begin(), out.end(), [](const ItemDbcEntry& a, const ItemDbcEntry& b) { return a.itemdbc < b.itemdbc; });
    out.erase(std::unique(out.begin(), out.end(),
                          [](const ItemDbcEntry& a, const ItemDbcEntry& b) { return a.itemdbc == b.itemdbc; }),
              out.end());
    return out;
}

void read_attachment_points(const MpqArchiveSet& archives, std::vector<ItemDbcEntry>& entries) {
    std::map<std::string, std::optional<std::vector<std::uint32_t>>> read;
    for (ItemDbcEntry& e : entries) {
        auto it = read.find(e.look.m2model);
        if (it == read.end()) {
            std::optional<std::vector<std::uint32_t>> points;
            std::optional<std::vector<std::byte>> bytes;
            try {
                bytes = archives.read(e.look.m2model);
            } catch (const std::exception& ex) {
                log::warn("{}: {}", e.look.m2model, ex.what());
            }
            if (bytes) {
                if (const auto model = read_m2(*bytes)) {
                    points.emplace();
                    // The ids an effect slot is put on (CCharacterComponent::ComponentUtilAddItemVisual).
                    for (std::uint32_t id = 0; id < 5; ++id)
                        if (m2_attachment(*model, id)) points->push_back(id);
                }
            }
            it = read.emplace(e.look.m2model, std::move(points)).first;
        }
        e.attachment_points = it->second;
        e.model_missing = !it->second;
    }
}

std::string write_item_visuals(const std::vector<ItemDbcEntry>& entries) {
    std::string out =
        "# item_visuals.txt: what Item.dbc's weapons and shields look like, by Item.dbc id, written by m2items from\n"
        "# the archive folder. eq_item_model_overrides.txt's itemdbc = <n> reads [itemdbc <n>] here (else the\n"
        "# archive folder's tables). Edit a block to change that look. A full example with every key, commented out:\n"
        "#\n"
        "# [itemdbc 19019]           # the Item.dbc id\n"
        "# m2model   = Item\\ObjectComponents\\Weapon\\Sword_1H_Example.m2\n"
        "#                           # the M2: a name in the archive folder, else a file in m2/\n"
        "# m2texture = Item\\ObjectComponents\\Weapon\\Sword_1H_Example.blp\n"
        "#                           # the texture on the M2\n"
        "# kind      = blade         # how it's held: blade, shield, whip or other\n"
        "# effect0_m2model = Spells\\Example_Glow.m2\n"
        "#                           # a glow at attachment point 0 (0-4), or none: that slot left empty\n"
        "# effect0_scale   = 1.0     # its size (default 1)\n"
        "#\n"
        "# A block's \"attachment points\" comment lists the model's points 0-4: an effect slot whose point the model\n"
        "# does not have is not drawn.\n";
    for (const ItemDbcEntry& e : entries) {
        std::string stem = base_name(e.model_name);
        if (const auto dot = stem.find_last_of('.'); dot != std::string::npos) stem.resize(dot);
        out += "\n[itemdbc " + std::to_string(e.itemdbc) + "]\n";
        out += "# " + stem + " (display " + std::to_string(e.display) + ", class " + std::to_string(e.item_class) +
               " subclass " + std::to_string(e.subclass) + ", inventory type " + std::to_string(e.inventory_type);
        if (e.item_visual != 0) out += ", item visual " + std::to_string(e.item_visual);
        out += ")\n";
        if (e.attachment_points) {
            out += "# attachment points:";
            if (e.attachment_points->empty()) out += " none";
            for (std::size_t i = 0; i < e.attachment_points->size(); ++i)
                out += (i == 0 ? " " : ", ") + std::to_string((*e.attachment_points)[i]);
            out += "\n";
        } else if (e.model_missing) {
            out += "# attachment points: unknown, the model is not in the archive folder\n";
        }
        out += "m2model   = " + e.look.m2model + "\n";
        if (!e.look.m2texture.empty()) out += "m2texture = " + e.look.m2texture + "\n";
        if (e.look.kind != HeldKind::Default) out += std::string("kind      = ") + kind_name(e.look.kind) + "\n";
        for (std::size_t i = 0; i < e.look.effects.size(); ++i)
            if (!e.look.effects[i].m2model.empty())
                out += "effect" + std::to_string(i) + "_m2model = " + e.look.effects[i].m2model + "\n";
    }
    return out;
}

PackAssets parse_pack_assets(std::string_view text, const std::filesystem::path& pack,
                             std::vector<std::string>* problems) {
    PackAssets out;
    for (const auto& [number, line] : lines_of(text)) {
        auto problem = [&, n = number](const std::string& why) {
            if (problems) problems->push_back("line " + std::to_string(n) + ": " + why);
        };
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) {
            problem("not key = value");
            continue;
        }
        const std::string key = lower(trim(line.substr(0, eq)));
        const std::string_view value = trim(line.substr(eq + 1));
        if (key == "mpq") {
            if (value.empty()) {
                problem("mpq names no folder");
                continue;
            }
            const std::filesystem::path folder{std::u8string(value.begin(), value.end())};
            out.mpq = folder.is_absolute() ? folder : pack / folder;
        } else if (key == "mpq_locale") {
            out.mpq_locale = std::string(value);
        } else if (key == "casc") {
            if (value.empty()) {
                problem("casc names no folder");
                continue;
            }
            const std::filesystem::path folder{std::u8string(value.begin(), value.end())};
            out.casc.folder = folder.is_absolute() ? folder : pack / folder;
        } else if (key == "casc_product") {
            out.casc.product = std::string(value);
        } else if (key == "item_scale") {
            const auto v = finite_float_from_text<float>(value);
            if (v && *v > 0.0f) out.item_scale = *v;
            else problem("item_scale is a number above 0");
        } else if (key == "spell_scale") {
            const auto v = finite_float_from_text<float>(value);
            if (v && *v > 0.0f) out.spell_scale = *v;
            else problem("spell_scale is a number above 0");
        } else {
            problem("'" + key + "' is not a key here (mpq, mpq_locale, casc, casc_product, item_scale, spell_scale)");
        }
    }
    return out;
}

std::shared_ptr<const MpqArchiveSet> pack_archives() {
    item_index(); // sets the pack's folder when the pack has changed
    return mpq_archives();
}

float pack_spell_scale() { return item_index()->spell_scale; }

std::vector<AddedObject> parse_placements(std::string_view text, std::vector<std::string>* problems) {
    std::vector<AddedObject> out;
    for (const auto& [number, line] : lines_of(text)) {
        std::vector<std::string_view> words;
        for (std::size_t at = 0; at < line.size();) {
            while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) ++at;
            std::size_t end = at;
            while (end < line.size() && line[end] != ' ' && line[end] != '\t') ++end;
            if (end > at) words.push_back(line.substr(at, end - at));
            at = end;
        }
        auto problem = [&, n = number](const std::string& why) {
            if (problems) problems->push_back("line " + std::to_string(n) + ": " + why);
        };
        if (words.size() < 4 || words.size() > 6) {
            problem("expected <model file> <x> <y> <z> [turn [scale]]");
            continue;
        }
        AddedObject o;
        o.file = std::string(words[0]);
        bool ok = true;
        float values[5] = {0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        for (std::size_t i = 1; i < words.size(); ++i) {
            const auto v = finite_float_from_text<float>(words[i]);
            if (!v) {
                problem("'" + std::string(words[i]) + "' is not a number");
                ok = false;
                break;
            }
            values[i - 1] = *v;
        }
        if (!ok) continue;
        if (values[4] <= 0.0f) {
            problem("scale is not a positive number");
            continue;
        }
        o.position = {values[0], values[1], values[2]};
        o.turn = values[3];
        o.scale = values[4];
        out.push_back(o);
    }
    return out;
}

void scale_and_turn(Mesh& mesh, float scale, float turn_degrees) {
    if (scale == 1.0f && turn_degrees == 0.0f) return;
    const glm::mat4 turn = glm::rotate(glm::mat4(1.0f), glm::radians(turn_degrees), glm::vec3(0.0f, 0.0f, 1.0f));
    const glm::mat3 normals(turn);
    for (Vertex& v : mesh.vertices) {
        v.position = glm::vec3(turn * glm::vec4(v.position * scale, 1.0f));
        v.normal = normals * v.normal;
    }
}

void place_by_ref(Mesh& mesh, const M2Ref& ref) {
    if (ref.scale == 1.0f && ref.roll == 0.0f && ref.tilt == 0.0f && ref.turn == 0.0f && ref.offset == glm::vec3(0.0f))
        return;
    const glm::mat4 turns = glm::rotate(glm::mat4(1.0f), glm::radians(ref.turn), glm::vec3(0.0f, 0.0f, 1.0f)) *
                            glm::rotate(glm::mat4(1.0f), glm::radians(ref.tilt), glm::vec3(0.0f, 1.0f, 0.0f)) *
                            glm::rotate(glm::mat4(1.0f), glm::radians(ref.roll), glm::vec3(1.0f, 0.0f, 0.0f));
    const glm::mat3 normals(turns);
    for (Vertex& v : mesh.vertices) {
        v.position = glm::vec3(turns * glm::vec4(v.position * ref.scale, 1.0f)) + ref.offset;
        v.normal = normals * v.normal;
    }
}

std::optional<ExtraItemModel> m2_item_model(std::uint32_t number) {
    const auto mesh = item_mesh_of(number);
    if (!mesh) return std::nullopt;
    ExtraItemModel out{*mesh, nullptr};
    const auto index = item_index();
    std::lock_guard lock(index->mutex);
    if (const auto b = index->bones.find(number); b != index->bones.end()) out.bones = b->second;
    return out;
}

bool m2_has_item_model(std::uint32_t number) { return item_mesh_of(number) != nullptr; }

std::vector<ItemGlow> m2_item_glows(std::uint32_t number) { return *item_glows_of(number); }

// An item texture not found, said once a name with where it was looked for: the character renderer's own warning
// says only "not found".
void item_texture_missed(std::string_view name, const std::string& why) {
    static std::mutex mutex;
    static std::set<std::string> said;
    std::lock_guard lock(mutex);
    if (said.insert(lower(name)).second) log::warn("item texture {}: {}", name, why);
}

std::optional<std::vector<std::byte>> m2_item_file(std::string_view name) {
    if (!lower(name).ends_with(".blp")) return std::nullopt;
    const auto index = item_index();
    if (index->entries.empty() && !any_tried_items()) {
        const std::filesystem::path pack = texture_overrides().folder();
        const std::string in_use = pack.empty() ? "none: display.texture_folder is empty" : path_utf8(pack);
        item_texture_missed(name, "the texture pack in use (" + in_use +
                                      ") has no item models in m2/eq_item_model_overrides.txt");
        return std::nullopt;
    }
    std::string why;
    if (const auto archives = mpq_archives()) {
        try {
            if (auto bytes = archives->read(name)) {
                log::debug("item texture {}: {} bytes from the archive folder", name, bytes->size());
                return bytes;
            }
            why = "not in the archive folder (" + std::to_string(archives->archives().size()) + " archives in " +
                  path_utf8(archives->data_folder()) +
                  (archives->casc() ? ", nor the CASC install " + path_utf8(archives->casc()->folder()) : "") + ")";
        } catch (const std::exception& e) {
            why = std::string("the archive folder's copy cannot be read: ") + e.what();
        }
    } else {
        why = "no archive folder (the pack's m2/assets.txt names none, or its archives did not open)";
    }
    if (index->folder) {
        if (auto path = file_in(*index->folder, base_name(name))) {
            if (auto bytes = read_file(*path)) {
                log::debug("item texture {}: {} bytes from {}", name, bytes->size(), path_utf8(*path));
                return bytes;
            }
            why += ", and " + path_utf8(*path) + " cannot be read";
        } else {
            why += ", nor in " + path_utf8(*index->folder);
        }
    } else {
        why += "; the texture pack has no m2/ folder";
    }
    item_texture_missed(name, why);
    return std::nullopt;
}

std::uint32_t m2_try_item_look(std::string_view keys, std::string* why) {
    // The keys as a block of a number of the tried range, read as the file's are.
    std::uint32_t number = 0;
    {
        std::lock_guard lock(tried_items_mutex);
        if (next_tried_item < kFirstTriedItemModel) {
            if (why) *why = "no numbers left for tried looks";
            return 0;
        }
        number = next_tried_item;
    }
    std::vector<std::string> problems;
    const std::string text = "[model " + std::to_string(number) + "]\n" + std::string(keys) + "\n";
    auto blocks = parse_eq_item_model_overrides(text, &problems);
    if (!problems.empty() || blocks.size() != 1) {
        if (why) *why = problems.empty() ? "nothing to draw" : problems.front();
        return 0;
    }
    {
        std::lock_guard lock(tried_items_mutex);
        if (number != next_tried_item) { // another try took it meanwhile
            number = next_tried_item;
            blocks[0].number = static_cast<std::int32_t>(number);
        }
        tried_items.emplace(number, std::move(blocks[0]));
        ++next_tried_item;
    }
    // Read now, so a look that does not draw says so (item_mesh_of logs the reason).
    if (!item_mesh_of(number)) {
        if (why) *why = "its model did not read (the log says why)";
        return 0;
    }
    return number;
}

HeldKind m2_held_kind(std::uint32_t number) {
    if (number < 1) return HeldKind::Default;
    const auto index = item_index();
    const auto look = item_look_of(*index, number);
    return look ? look->kind : HeldKind::Default;
}

std::optional<LoadedModel> load_m2_file(const std::filesystem::path& path, std::string* error) {
    auto mesh = load_m2_mesh(path, error);
    if (!mesh) return std::nullopt;
    return LoadedModel{std::move(*mesh), 0};
}

std::optional<LoadedModel> load_m2ref_file(const std::filesystem::path& path, std::string* error) {
    auto mesh = load_m2ref_mesh(path, error);
    if (!mesh) return std::nullopt;
    return LoadedModel{std::move(*mesh), 0};
}

void m2_zone_hook(Zone& zone) {
    const std::filesystem::path pack = texture_overrides().folder();
    std::optional<std::filesystem::path> folder;
    if (!pack.empty())
        if (auto models = folder_in(pack, "models")) folder = folder_in(*models, zone.name);

    // placements.txt: each model file once, drawn at each of its places.
    std::size_t added = 0;
    if (folder)
        if (auto list = file_in(*folder, "placements.txt"))
            if (const auto bytes = read_file(*list)) {
                std::vector<std::string> problems;
                const auto objects = parse_placements(as_text(*bytes), &problems);
                std::map<std::string, std::string> keys; // model file (lower case) -> actor name, or empty: not loaded
                for (const AddedObject& o : objects) {
                    const std::string file = lower(o.file);
                    auto [slot, fresh] = keys.try_emplace(file);
                    if (fresh) {
                        std::string why = "not in the folder";
                        std::optional<Mesh> mesh;
                        if (auto path = file_in(*folder, o.file)) {
                            if (file.ends_with(".m2")) {
                                mesh = load_m2_mesh(*path, &why);
                            } else if (file.ends_with(".m2ref")) {
                                mesh = load_m2ref_mesh(*path, &why);
                            } else if (file.ends_with(".glb")) {
                                if (const auto glb_bytes = read_file(*path))
                                    if (auto glb = read_glb(*glb_bytes, &why)) mesh = std::move(glb->mesh);
                            } else {
                                why = "not an .m2, .m2ref or .glb file";
                            }
                        }
                        if (!mesh) {
                            problems.push_back(o.file + ": " + why);
                            continue;
                        }
                        // Drawn only: the zone's mesh of this name is empty, so nothing collides with it.
                        slot->second = "HAILSTONE_ADDED:" + file;
                        mesh->name = slot->second;
                        zone.objects[slot->second] = Mesh{};
                        zone.draw_objects[slot->second] = std::move(*mesh);
                    }
                    if (slot->second.empty()) continue;
                    Placement p;
                    p.actor = slot->second;
                    p.transform = glm::translate(glm::mat4(1.0f), o.position) *
                                  glm::rotate(glm::mat4(1.0f), glm::radians(o.turn), glm::vec3(0.0f, 0.0f, 1.0f)) *
                                  glm::scale(glm::mat4(1.0f), glm::vec3(o.scale));
                    zone.placements.push_back(std::move(p));
                    ++added;
                }
                for (const std::string& p : problems) log::warn("{}: placements.txt: {}", zone.name, p);
            }

    // The BLP textures the drawn objects name, from the archive folder, else beside the models.
    std::size_t given = 0, missing = 0;
    std::shared_ptr<const MpqArchiveSet> archives;
    bool asked = false;
    std::set<std::string> looked; // each name once
    for (const auto& [actor, mesh] : zone.draw_objects)
        for (const Material& m : mesh.materials)
            for (const std::string& frame : m.frames) {
                const std::string key = lower(frame);
                if (!key.ends_with(".blp") || zone.generated_files.contains(key) || !looked.insert(key).second)
                    continue;
                if (!asked) {
                    archives = pack_archives();
                    asked = true;
                }
                std::optional<std::vector<std::byte>> bytes;
                if (archives) {
                    try {
                        bytes = archives->read(frame);
                    } catch (const std::exception& e) {
                        log::warn("{}: texture {}: {}", zone.name, frame, e.what());
                    }
                }
                if (!bytes && folder)
                    if (auto path = file_in(*folder, base_name(frame))) bytes = read_file(*path);
                if (!bytes) {
                    ++missing; // the renderer looks in the zone's archives and the pack, as for any texture
                    continue;
                }
                zone.generated_files[key] = std::move(*bytes);
                ++given;
            }
    if (added || given || missing)
        log::info("{}: {} objects added from placements.txt; {} M2 textures given, {} not found", zone.name, added,
                  given, missing);
}

bool register_m2_models() {
    static const bool registered =
        register_model_loader(".m2", load_m2_file) && register_model_loader(".m2ref", load_m2ref_file) &&
        register_zone_hook(m2_zone_hook) &&
        register_item_model_source(
            ItemModelSource{m2_item_model, m2_item_file, m2_held_kind, m2_has_item_model, m2_item_glows,
                            m2_try_item_look});

    return registered;
}

} // namespace hailstone::assets
