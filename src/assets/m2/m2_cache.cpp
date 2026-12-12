#include "assets/m2/m2_cache.h"

#include <cmath>
#include <exception>
#include <filesystem>
#include <optional>
#include <system_error>

#include <glm/gtc/constants.hpp>

#include "assets/dbc/dbc.h"
#include "assets/file_ids.h"
#include "assets/m2/m2.h"
#include "assets/mpq/mpq_archive_set.h"

namespace hailstone::assets {

namespace {

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c == '/') c = '\\';
        else if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return out;
}

// A name's folder with its last '\\' ("Creature\\Wolf\\" of "Creature\\Wolf\\Wolf.m2"), or empty.
std::string folder_of(std::string_view name) {
    const auto slash = name.find_last_of("\\/");
    return slash == std::string_view::npos ? std::string() : std::string(name.substr(0, slash + 1));
}

// A name without its folders and extension ("WolfSkin" of "Creature\\Wolf\\WolfSkin.blp").
std::string stem_of(std::string_view name) {
    if (const auto slash = name.find_last_of("\\/"); slash != std::string_view::npos) name.remove_prefix(slash + 1);
    if (const auto dot = name.rfind('.'); dot != std::string_view::npos) name = name.substr(0, dot);
    return std::string(name);
}

// A creature skin as its row names it: a file of the model's folder by its name (CreatureLook::skins).
std::string skin_in_folder(std::string_view model, std::string_view skin) {
    return folder_of(model) + stem_of(skin) + ".blp";
}

// Where an item's model and texture are, by its kind (ItemDbcTables::entry).
std::string item_folder(const ItemDbcEntry& e) {
    return e.inventory_type == 14 ? "Item\\ObjectComponents\\Shield\\" : "Item\\ObjectComponents\\Weapon\\";
}

// The attachment a spell point is (spell_point_of_attachment's other way); a point with none: the feet's.
std::int32_t attachment_of(SpellPoint point) {
    switch (point) {
    case SpellPoint::Head: return 20;
    case SpellPoint::Chest: return 34;
    case SpellPoint::LeftHand: return 21;
    case SpellPoint::RightHand: return 22;
    case SpellPoint::Breath: return 17;
    case SpellPoint::Special1: return 23;
    case SpellPoint::Special2: return 24;
    case SpellPoint::Special3: return 25;
    default: return 19;
    }
}

// SpellVisualRec's field for each kit (m2_spells.cpp SpellDbcTables::visual); the missile has none of its own.
constexpr std::pair<SpellKit, std::uint32_t> kKitFields[] = {
    {SpellKit::Precast, 1}, {SpellKit::Cast, 2},     {SpellKit::Impact, 3},        {SpellKit::State, 4},
    {SpellKit::Channel, 6}, {SpellKit::CasterImpact, 14}, {SpellKit::TargetImpact, 15},
};

} // namespace

void M2Cache::set_loose_folder(const std::filesystem::path& folder) { loose_ = folder; }

bool M2Cache::file(const std::string& name, const std::string& why, const std::string& stored, bool report) {
    if (name.empty()) return false;
    const std::string as = stored.empty() ? name : stored;
    const std::string key = upper(as);
    if (files_.count(key)) return true;
    if (!tried_.insert(key).second) return false;
    std::optional<std::vector<std::byte>> bytes;
    try {
        bytes = archives_.read(name);
    } catch (const std::exception& e) {
        if (report) problems_.push_back(name + ": " + e.what() + " (" + why + ")");
        return false;
    }
    if (!bytes) {
        // A file of the pack's own m2/ folder by its name (a model or texture a block names that is not the game's).
        std::error_code ec;
        const auto slash = name.find_last_of("\\/");
        const std::string base = slash == std::string::npos ? name : name.substr(slash + 1);
        const bool loose = !loose_.empty() && std::filesystem::exists(loose_ / base, ec);
        if (report && !loose) problems_.push_back(name + ": not in the archive folder or the install (" + why + ")");
        return false;
    }
    files_[key] = std::move(*bytes);
    names_[key] = as;
    return true;
}

void M2Cache::model(const std::string& name, const std::string& why, const std::string& stored) {
    if (name.empty() || name == "none") return;
    const std::string as = stored.empty() ? name : stored;
    if (files_.count(upper(as)) || tried_.count(upper(as))) return;
    if (!file(name, why, stored)) return;
    ++models_;
    const std::vector<std::byte>& bytes = files_[upper(as)];
    std::string error;
    const auto m = read_m2(bytes, &error, [&](std::uint32_t id) -> std::optional<std::vector<std::byte>> {
        const std::string skel = file_id_name(id, "skel");
        if (!file(skel, why)) return std::nullopt;
        return files_[upper(skel)];
    });
    if (!m) {
        problems_.push_back(name + ": not read as an M2 (" + error + "; " + why + ")");
        return;
    }
    // Its skin: the first that reads, as the client takes it.
    const auto skins = m2_skin_names(name, bytes);
    const auto stored_skins = stored.empty() ? skins : m2_skin_names(as, bytes);
    bool skin = false;
    for (std::size_t i = 0; i < skins.size() && !skin; ++i)
        skin = file(skins[i], why, i < stored_skins.size() && stored_skins[i] != skins[i] ? stored_skins[i] : "",
                    false);
    if (!skin && !skins.empty()) problems_.push_back(name + ": no skin file found (" + why + ")");
    for (const M2Texture& t : m->textures) {
        if (t.type != 0) continue;
        if (!t.file.empty()) file(t.file, why);
        else if (t.file_id) file(file_id_name(t.file_id, "blp"), why);
    }
    for (const M2Sequence& s : m->sequences) {
        if (s.alias() || s.in_model()) continue;
        const std::string anim = m2_anim_name(name, m->anim_files, s);
        const std::string stored_anim = stored.empty() ? anim : m2_anim_name(as, m->anim_files, s);
        file(anim, why, stored_anim != anim ? stored_anim : "");
    }
    for (const M2ParticleEmitter& e : m->particle_emitters) {
        if (!e.geometry_model.empty()) model(m2_file_name(e.geometry_model), why);
        if (!e.recursion_model.empty()) model(m2_file_name(e.recursion_model), why);
    }
}

void M2Cache::add_model(const std::string& name, const std::string& why) { model(m2_file_name(name), why); }

void M2Cache::add_file(const std::string& name, const std::string& why) { file(name, why); }

void M2Cache::add_races(const std::vector<EqRaceModelOverride>& blocks) {
    if (!blocks.empty()) file("DBFilesClient\\AnimationData.dbc", "the creatures' animation names");
    for (const EqRaceModelOverride& b : blocks) {
        const std::string why = "[race " + std::to_string(b.race) + "]";
        std::vector<std::int32_t> rows;
        if (b.creaturedisplay) rows.push_back(b.creaturedisplay);
        for (const auto& [texture, row] : b.textures) rows.push_back(row);
        for (const std::int32_t row : rows) {
            const auto look = creatures_.look(row);
            if (!look) {
                problems_.push_back("CreatureDisplayInfo " + std::to_string(row) + ": no such row, or its model is " +
                                    "missing (" + why + ")");
                continue;
            }
            displays_[row] = *look;
            model(look->model, why);
            for (const std::string& skin : look->skins)
                if (!skin.empty()) file(skin, why, skin_in_folder(look->model, skin));
            if (!b.creature_sounds || look->sound_data <= 0 || creature_sounds_.count(look->sound_data)) continue;
            if (const auto sounds = creatures_.sounds(look->sound_data)) {
                creature_sounds_[look->sound_data] = *sounds;
                for (const auto* list : {&sounds->exertion, &sounds->exertion_critical, &sounds->injury,
                                         &sounds->injury_critical, &sounds->death, &sounds->stand, &sounds->fidget,
                                         &sounds->loop, &sounds->jump_start})
                    for (const SpellSoundFile& f : *list) file(f.file, why);
            }
        }
        for (const std::string& skin : b.skins)
            if (!skin.empty()) file(skin, why);
        for (const auto& [kind, files] : b.sounds)
            for (const SpellSoundFile& f : files) file(f.file, why);
    }
}

void M2Cache::item_look_files(const ItemLook& look, const std::string& why) {
    if (!look.m2model.empty()) model(m2_file_name(look.m2model), why);
    if (!look.m2texture.empty()) file(look.m2texture, why);
    for (const ItemGlowSlot& g : look.effects)
        if (!g.m2model.empty()) model(m2_file_name(g.m2model), why);
}

void M2Cache::add_items(const std::vector<EqItemModelOverride>& blocks, const std::vector<ItemDbcBlock>& item_visuals) {
    std::map<std::int32_t, const ItemDbcBlock*> visuals;
    for (const ItemDbcBlock& v : item_visuals) visuals[v.itemdbc] = &v;
    for (const EqItemModelOverride& b : blocks) {
        const std::string why = "[model " + std::to_string(b.number) + "]";
        if (b.itemdbc) {
            const auto v = visuals.find(b.itemdbc);
            if (const auto e = items_.entry(b.itemdbc)) {
                item_rows_[b.itemdbc] = *e;
                // Kept where the made ItemDisplayInfo row says: the kind's folder, by name.
                const std::string folder = item_folder(*e);
                model(e->look.m2model, why, folder + stem_of(e->look.m2model) + ".m2");
                if (!e->look.m2texture.empty())
                    file(e->look.m2texture, why, folder + stem_of(e->look.m2texture) + ".blp");
                for (const ItemGlowSlot& g : e->look.effects) model(g.m2model, why);
            } else if (v == visuals.end()) {
                problems_.push_back("Item " + std::to_string(b.itemdbc) + ": no such row, or not held (" + why + ")");
            }
            if (v != visuals.end()) item_look_files(v->second->look, why);
        }
        item_look_files(b.look, why);
    }
}

void M2Cache::look_files(const SpellVisualLook& look, const std::string& why) {
    for (const SpellKitLook& k : look.kits) {
        for (const SpellModel& m : k.models) model(m2_file_name(m.m2model), why);
        for (const SpellSoundFile& s : k.sound) file(s.file, why);
    }
}

void M2Cache::add_spells(const SpellOverrides& blocks, const std::map<std::int32_t, SpellVisualLook>& spell_visuals) {
    auto add = [&](const std::map<std::int32_t, SpellOverride>& from, const char* kind) {
        for (const auto& [number, o] : from) {
            const std::string why = "[" + std::string(kind) + " " + std::to_string(number) + "]";
            std::set<std::int32_t> looks;
            for (const SpellStageOverride& s : o.stages) {
                switch (s.source) {
                case SpellStageSource::M2Model: model(m2_file_name(s.m2model), why); break;
                case SpellStageSource::SpellVisual: looks.insert(s.number); break;
                case SpellStageSource::SpellDbc: {
                    const std::int32_t look = spells_.visual_of_spell(s.number);
                    if (look == 0) {
                        problems_.push_back("Spell " + std::to_string(s.number) + ": no such row, or it has no look (" +
                                            why + ")");
                        break;
                    }
                    spell_rows_[s.number] = look;
                    looks.insert(look);
                    break;
                }
                default: break;
                }
            }
            for (const std::int32_t id : looks) {
                SpellVisualLook base;
                const auto own = spell_visuals.find(id);
                if (const auto look = spells_.visual(id)) {
                    visuals_[id] = *look;
                    look_files(*look, why);
                    base = *look;
                } else if (own == spell_visuals.end()) {
                    problems_.push_back("SpellVisual " + std::to_string(id) + ": no such row (" + why + ")");
                    continue;
                }
                if (own != spell_visuals.end()) {
                    look_files(own->second, why);
                    base = own->second;
                }
                look_files(apply_spell_look_keys(base, o.look_keys), why);
            }
        }
    };
    add(blocks.spells, "spell");
    add(blocks.effects, "effect");
    if (!spell_rows_.empty())
        for (const SpellDbcRow& r : spells_.spells())
            if (spell_rows_.count(r.id)) spell_names_[r.id] = std::string(r.name);
}

std::vector<MpqFileToWrite> M2Cache::files() const {
    std::vector<MpqFileToWrite> out;
    for (const auto& [key, bytes] : files_) out.push_back({names_.at(key), bytes});
    auto table = [&](const char* name, const DbcWriter& t) {
        out.push_back({std::string("DBFilesClient\\") + name + ".dbc", t.bytes()});
    };

    // SoundEntries, the creatures' and the spells': id, ..., files (3-12), weights (13-22), folder (23).
    DbcWriter sounds(30);
    auto sound = [&](const std::vector<SpellSoundFile>& files) -> std::uint32_t {
        if (files.empty()) return 0;
        const std::uint32_t r = sounds.add_row();
        sounds.set_u32(r, 0, r + 1);
        for (std::uint32_t i = 0; i < files.size() && i < 10; ++i) {
            sounds.set_string(r, 3 + i, files[i].file);
            sounds.set_i32(r, 13 + i, files[i].weight);
        }
        return r + 1;
    };

    if (!displays_.empty()) {
        // CreatureDisplayInfo: id, model, sound data (2), ..., scale (4), skins (6-8), ..., geosets (14);
        // CreatureModelData: id, ..., model name (2), ..., scale (4). The scale is the row's and its model's together,
        // the model's 1. CreatureSoundData: id, exertion (1), its critical (2), injury (3), its critical (4), death
        // (6), stand (8), fidgets (14, as one), loop (24), jump start (26).
        DbcWriter displays(16), models(28), sound_data(38), geosets(4);
        for (const auto& [id, s] : creature_sounds_) {
            const std::uint32_t r = sound_data.add_row();
            sound_data.set_i32(r, 0, id);
            sound_data.set_u32(r, 1, sound(s.exertion));
            sound_data.set_u32(r, 2, sound(s.exertion_critical));
            sound_data.set_u32(r, 3, sound(s.injury));
            sound_data.set_u32(r, 4, sound(s.injury_critical));
            sound_data.set_u32(r, 6, sound(s.death));
            sound_data.set_u32(r, 8, sound(s.stand));
            sound_data.set_u32(r, 14, sound(s.fidget));
            sound_data.set_u32(r, 24, sound(s.loop));
            sound_data.set_u32(r, 26, sound(s.jump_start));
        }
        std::map<std::string, std::uint32_t> model_ids;
        for (const auto& [id, look] : displays_) {
            auto it = model_ids.find(look.model);
            if (it == model_ids.end()) {
                const std::uint32_t row = models.add_row();
                it = model_ids.emplace(look.model, row + 1).first;
                models.set_u32(row, 0, row + 1);
                models.set_string(row, 2, look.model);
                models.set_f32(row, 4, 1.0f);
            }
            const std::uint32_t row = displays.add_row();
            displays.set_i32(row, 0, id);
            displays.set_u32(row, 1, it->second);
            displays.set_f32(row, 4, look.scale);
            for (std::uint32_t i = 0; i < 3; ++i)
                if (!look.skins[i].empty()) displays.set_string(row, 6 + i, stem_of(look.skins[i]));
            displays.set_u32(row, 14, look.geosets);
            // A CASC install's row picks its geosets in a table of their own, which 3.3.5's CreatureDisplayInfo has no
            // room for: written as that table's rows (id, display, geoset index, value), read back beside the pair.
            for (const std::uint16_t g : look.geoset_ids) {
                const std::uint32_t r = geosets.add_row();
                geosets.set_u32(r, 0, r + 1);
                geosets.set_i32(r, 1, id);
                geosets.set_u32(r, 2, g / 100u - 1u);
                geosets.set_u32(r, 3, g % 100u);
            }
            if (creature_sounds_.count(look.sound_data)) displays.set_i32(row, 2, look.sound_data);
        }
        table("CreatureDisplayInfo", displays);
        table("CreatureModelData", models);
        if (sound_data.rows()) table("CreatureSoundData", sound_data);
        if (geosets.rows()) table("CreatureDisplayInfoGeosetData", geosets);
    }

    if (!item_rows_.empty()) {
        // Item: id, class, subclass, ..., display (5), inventory type (6); ItemDisplayInfo: id, model (1), texture
        // (3), ..., item visual (23); ItemVisuals: id, the 5 slots' ItemVisualEffects; ItemVisualEffects: id, model.
        DbcWriter items(8), displays(25), visuals(6), effects(2);
        std::set<std::int32_t> display_done;
        for (const auto& [id, e] : item_rows_) {
            const std::uint32_t row = items.add_row();
            items.set_i32(row, 0, id);
            items.set_u32(row, 1, e.item_class);
            items.set_u32(row, 2, e.subclass);
            items.set_i32(row, 5, e.display);
            items.set_u32(row, 6, e.inventory_type);
            if (!display_done.insert(e.display).second) continue;
            const std::uint32_t d = displays.add_row();
            displays.set_i32(d, 0, e.display);
            displays.set_string(d, 1, stem_of(e.look.m2model) + ".m2");
            if (!e.look.m2texture.empty()) displays.set_string(d, 3, stem_of(e.look.m2texture));
            bool glows = false;
            for (const ItemGlowSlot& g : e.look.effects) glows = glows || !g.m2model.empty();
            if (!glows) continue;
            const std::uint32_t v = visuals.add_row();
            displays.set_u32(d, 23, v + 1);
            visuals.set_u32(v, 0, v + 1);
            for (std::uint32_t i = 0; i < 5; ++i) {
                if (e.look.effects[i].m2model.empty()) continue;
                const std::uint32_t r = effects.add_row();
                effects.set_u32(r, 0, r + 1);
                effects.set_string(r, 1, e.look.effects[i].m2model);
                visuals.set_u32(v, 1 + i, r + 1);
            }
        }
        table("Item", items);
        table("ItemDisplayInfo", displays);
        table("ItemVisuals", visuals);
        table("ItemVisualEffects", effects);
    }

    if (!visuals_.empty() || !spell_rows_.empty()) {
        // Spell: id, ..., look (131), ..., name (136); SpellVisual: id, its kits by kind (kKitFields), missile model
        // (8), missile sound (11); SpellVisualKit: id, its effects at the points (3-14), sound (15);
        // SpellVisualEffectName: id, ..., file (2), ..., scale (4); SpellVisualKitModelAttach: id, kit, effect,
        // attachment, offset (4-6), yaw, pitch, roll; SoundEntries: id, ..., files (3-12), weights (13-22), folder.
        DbcWriter spells(234), visuals(32), kits(38), names(7), attaches(10);
        std::map<std::pair<std::string, float>, std::uint32_t> name_ids;
        auto effect = [&](const SpellModel& m) {
            const auto key = std::pair{m.m2model, m.scale};
            auto it = name_ids.find(key);
            if (it == name_ids.end()) {
                const std::uint32_t r = names.add_row();
                names.set_u32(r, 0, r + 1);
                names.set_string(r, 2, m.m2model);
                names.set_f32(r, 4, m.scale);
                it = name_ids.emplace(key, r + 1).first;
            }
            return it->second;
        };
        for (const auto& [id, look] : visuals_) {
            const std::uint32_t v = visuals.add_row();
            visuals.set_i32(v, 0, id);
            for (const auto& [which, field] : kKitFields) {
                const SpellKitLook& k = look.kit(which);
                if (k.empty()) continue;
                const std::uint32_t kit = kits.add_row();
                kits.set_u32(kit, 0, kit + 1);
                visuals.set_u32(v, field, kit + 1);
                for (const SpellModel& m : k.models) {
                    if (m.attach < 0) {
                        kits.set_u32(kit, 3 + static_cast<std::uint32_t>(m.point), effect(m));
                        continue;
                    }
                    const std::uint32_t a = attaches.add_row();
                    attaches.set_u32(a, 0, a + 1);
                    attaches.set_u32(a, 1, kit + 1);
                    attaches.set_u32(a, 2, effect(m));
                    attaches.set_i32(a, 3, attachment_of(m.point));
                    for (std::uint32_t i = 0; i < 3; ++i) attaches.set_f32(a, 4 + i, m.offset[static_cast<int>(i)]);
                    attaches.set_f32(a, 7, m.turn * glm::pi<float>() / 180.0f);
                }
                kits.set_u32(kit, 15, sound(k.sound));
            }
            const SpellKitLook& missile = look.kit(SpellKit::Missile);
            if (!missile.models.empty()) visuals.set_u32(v, 8, effect(missile.models.front()));
            visuals.set_u32(v, 11, sound(missile.sound));
        }
        for (const auto& [id, look] : spell_rows_) {
            const std::uint32_t r = spells.add_row();
            spells.set_i32(r, 0, id);
            spells.set_i32(r, 131, look);
            if (const auto name = spell_names_.find(id); name != spell_names_.end())
                spells.set_string(r, 136, name->second);
        }
        table("Spell", spells);
        table("SpellVisual", visuals);
        table("SpellVisualKit", kits);
        table("SpellVisualEffectName", names);
        table("SpellVisualKitModelAttach", attaches);
    }
    // With the spell tables even when empty: their reader names a missing one as a problem.
    if (sounds.rows() || !visuals_.empty() || !spell_rows_.empty()) table("SoundEntries", sounds);
    return out;
}

} // namespace hailstone::assets
