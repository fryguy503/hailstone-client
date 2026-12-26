#include "assets/m2/m2_creatures.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <system_error>
#include <tuple>

#include "assets/actor_model_hooks.h"
#include "assets/eqg_character.h"
#include "assets/file_ids.h"
#include "assets/m2/m2_models.h"
#include "assets/m2/override_text.h"
#include "assets/mpq/mpq_archive_set.h"
#include "assets/pack_kept.h"
#include "assets/texture_overrides.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/path_utf8.h"

namespace hailstone::assets {

namespace {

// The first of `names` the archives have, or nullopt.
std::optional<std::vector<std::byte>> first_read(const MpqArchiveSet& archives, const std::vector<std::string>& names) {
    for (const std::string& name : names)
        if (auto bytes = archives.read(name)) return bytes;
    return std::nullopt;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

// A scale from a table: 1 when it is not a positive finite number.
float table_scale(float v) { return std::isfinite(v) && v > 0.0f ? v : 1.0f; }

// The default animations (docs/research/m2-characters.md "Animations"), by EQ's sequence tags. Tags left out (the
// sheathing ones, the climb, the instruments and a few socials) take EQ's own fallbacks.
constexpr CreatureAnimation kCreatureAnimations[] = {
    {"STND", "Stand"},           {"STDA", "ReadyUnarmed"},      {"WALK", "Walk"},
    {"BWLK", "Walkbackwards"},   {"NRUN", "Run"},               {"TURN", "ShuffleRight"},
    {"LTRN", "ShuffleLeft"},     {"KNEL", "KneelLoop"},         {"NSIT", "SitGround"},
    {"SIDL", "SitGround"},       {"STNG", "SitGroundDown"},     {"STDG", "SitGroundUp"},
    {"CRCH", "StealthStand"},    {"CWLK", "StealthWalk"},       {"JMPA", "JumpStart"},
    {"JMPU", "Jump"},            {"FALL", "Fall"},              {"TWTR", "SwimIdle"},
    {"SWIM", "Swim"},            {"STUN", "Stun"},              {"SLPR", "Attack1H"},
    {"BLPR", "Attack1H"},        {"CATK", "Attack1H"},          {"STPR", "Attack1HPierce"},
    {"BSTB", "Attack1HPierce"},  {"SLSC", "AttackOff"},         {"BLSC", "AttackOff"},
    {"STSC", "AttackOff"},       {"SATK", "AttackOff"},         {"SL2H", "Attack2H"},
    {"BL2H", "Attack2HL"},       {"ST2H", "Attack2HL"},         {"TOSS", "AttackThrown"},
    {"BASH", "ShieldBash"},      {"PATK", "AttackUnarmed"},     {"WATK", "AttackUnarmed"},
    {"MHA1", "AttackUnarmed"},   {"MHA2", "AttackUnarmedOff"},  {"BATK", "AttackBow"},
    {"KICK", "Kick"},            {"RKCK", "Kick"},              {"MKCK", "Kick"},
    {"FLCH", "CombatWound"},     {"SPAS", "CombatWound"},       {"MSHT", "CombatCritical"},
    {"CRMP", "Death"},           {"DODG", "Dodge"},             {"PRRY", "Parry1H"},
    {"RPST", "ShieldBlock"},     {"GCST", "SpellCastOmni"},     {"DCST", "SpellCastDirected"},
    {"MCST", "SpellCastArea"},   {"GAPO", "SpellCastOmni"},     {"NBOW", "EmoteBow"},
    {"SLTE", "EmoteSalute"},     {"WAVE", "EmoteWave"},         {"HNOD", "EmoteYes"},
    {"CLAP", "EmoteApplaud"},    {"NPNT", "EmotePoint"},        {"LAGH", "EmoteLaugh"},
    {"HLGH", "EmoteLaugh"},      {"TRIU", "EmoteCheer"},        {"RAIS", "EmoteCheer"},
    {"NGTV", "EmoteNo"},         {"PRAY", "EmoteKneel"},        {"SKNL", "EmoteKneel"},
    {"BLSH", "EmoteShy"},        {"CRNG", "EmoteCry"},          {"DNCE", "EmoteDance"},
    {"KBEG", "EmoteBeg"},        {"SHRG", "EmoteTalk"},         {"AGNY", "EmoteTalk"},
    {"DOVR", "EmoteTalk"},       {"BORD", "EmoteTalk"},         {"COGH", "EmoteTalk"},
    {"HSHK", "EmoteTalk"},       {"STRE", "EmoteTalk"},         {"SHVR", "EmoteTalk"},
    {"IMPT", "EmoteTalk"},       {"HIPS", "EmoteTalk"},         {"SMLE", "EmoteTalk"},
    {"TILT", "EmoteTalk"},
};

// AnimationData ids the last resort names (SequenceFallbackById's default).
constexpr std::uint32_t kAnimStand = 0, kAnimClosed = 147;

// Whether `model` has a sequence of animation `id`.
bool has_sequence(const M2Model& model, std::uint32_t id) {
    return std::any_of(model.sequences.begin(), model.sequences.end(),
                       [&](const M2Sequence& s) { return s.id == id; });
}

// The sequence of `id` and `variation`, else its first.
std::optional<std::size_t> sequence_of(const M2Model& model, std::uint32_t id, std::uint16_t variation) {
    std::optional<std::size_t> first;
    for (std::size_t i = 0; i < model.sequences.size(); ++i) {
        if (model.sequences[i].id != id) continue;
        if (model.sequences[i].variation == variation) return i;
        if (!first) first = i;
    }
    return first;
}

// EQ's classic code -> its sequence tag ("C05" -> "SLPR"), as eqg_character::classic_aliases names them.
const std::map<std::string, std::string, std::less<>>& classic_tags() {
    static const auto tags = [] {
        std::map<std::string, std::string, std::less<>> out;
        for (const auto& [code, track] : eqg_character::classic_aliases([](std::string_view) { return true; }))
            out.emplace(code, track.substr(0, 4));
        return out;
    }();
    return tags;
}

// An animation key's tag: a tag of EQ's sequence table, or a classic code that has one; empty for neither.
std::string animation_tag(std::string_view key) {
    const std::string k = upper(key);
    if (k.size() == 4 && eqg_character::is_track_name(k + "_BA_1")) return k;
    if (const auto it = classic_tags().find(k); it != classic_tags().end()) return it->second;
    return {};
}

// The 32 bit sampling clock a global sequence keeps, at `ms` into a clip (global sequences follow the clip's time).
std::uint32_t clip_clock(std::uint32_t ms) { return ms; }

// Bone `b`'s local pose in sequence `sequence` at `time`, scaled by `k`: T(k(pivot + t)) R S T(-k pivot) as a
// BonePose, whose translation is k (pivot + t - R(S pivot)).
BonePose bone_pose(const M2Model& model, const M2Bone& b, std::size_t sequence, std::uint32_t time, float k) {
    const glm::vec3 t = m2_sample(b.translation, model, sequence, time, clip_clock(time), glm::vec3(0.0f));
    glm::quat r = m2_sample(b.rotation, model, sequence, time, clip_clock(time), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    const glm::vec3 s = m2_sample(b.scale, model, sequence, time, clip_clock(time), glm::vec3(1.0f));
    const float len = glm::length(r);
    r = std::isfinite(len) && len > 0.0f ? r / len : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    BonePose p;
    p.rotation = r;
    p.scale = s;
    p.translation = k * (b.pivot + t - r * (s * b.pivot));
    return p;
}

// A live bone's loop (LiveBone::Loop): `track` sampled over its global sequence's loop, each value through
// `convert`. False, leaving `out` empty, for a track not on a global sequence or one that does not move in it.
constexpr std::uint32_t kLiveStepMs = 33, kMaxLiveSamples = 2048;
template <class T, class Convert>
bool global_loop(const M2Model& model, const M2Track<T>& track, T rest, LiveBone::Loop<T>& out, Convert convert) {
    if (track.global_sequence < 0 || static_cast<std::size_t>(track.global_sequence) >= model.global_loops.size())
        return false;
    const bool moves = std::any_of(track.sequences.begin(), track.sequences.end(), [](const auto& k) {
        return k.loaded && k.times.size() > 1;
    });
    const std::uint32_t loop = model.global_loops[static_cast<std::size_t>(track.global_sequence)];
    if (!moves || loop == 0) return false;
    out.loop_ms = loop;
    out.step_ms = std::max(kLiveStepMs, (loop + kMaxLiveSamples - 1) / kMaxLiveSamples);
    for (std::uint32_t ms = 0; ms < loop; ms += out.step_ms)
        out.values.push_back(convert(m2_sample(track, model, 0, 0, ms, rest)));
    return true;
}

// A live bone's loop at `ms` of the scene's clock: between its two samples around it, the last running to the first.
glm::vec3 mix_value(const glm::vec3& a, const glm::vec3& b, float f) { return glm::mix(a, b, f); }
glm::quat mix_value(const glm::quat& a, const glm::quat& b, float f) { return glm::normalize(glm::slerp(a, b, f)); }
template <class T>
T loop_value(const LiveBone::Loop<T>& loop, std::uint32_t ms) {
    const std::uint32_t at = ms % loop.loop_ms;
    const std::size_t i = std::min<std::size_t>(at / loop.step_ms, loop.values.size() - 1);
    const std::uint32_t from = static_cast<std::uint32_t>(i) * loop.step_ms;
    const std::uint32_t span = std::min(loop.step_ms, loop.loop_ms - from);
    const float f = span ? static_cast<float>(at - from) / static_cast<float>(span) : 0.0f;
    return mix_value(loop.values[i], loop.values[(i + 1) % loop.values.size()], std::clamp(f, 0.0f, 1.0f));
}

// A batch's colour, alpha and texture transform in `sequence` at `ms`, its global sequences at 0.
struct PartLook {
    glm::vec4 color{1.0f};
    glm::mat3 uv{1.0f};
};
PartLook part_look(const M2Model& model, const M2Skin::Batch& batch, std::size_t sequence, std::uint32_t ms) {
    return PartLook{m2_batch_color(model, batch, sequence, ms, 0),
                    m2_batch_uv_transform(model, batch, sequence, ms, 0)};
}
// Whether two looks draw the same: each value within the alpha cut (kM2UnseenAlpha) of the other's.
bool same_look(const PartLook& a, const PartLook& b) {
    for (int i = 0; i < 4; ++i)
        if (std::abs(a.color[i] - b.color[i]) > kM2UnseenAlpha) return false;
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            if (std::abs(a.uv[c][r] - b.uv[c][r]) > kM2UnseenAlpha) return false;
    return true;
}

glm::mat4 pose_matrix(const BonePose& p) {
    glm::mat4 m = glm::mat4_cast(p.rotation);
    m[0] *= p.scale.x;
    m[1] *= p.scale.y;
    m[2] *= p.scale.z;
    m[3] = glm::vec4(p.translation, 1.0f);
    return m;
}

// M2 key bones (M2Bone::key_bone) read here: the lower spine, the waist, the head and the root.
constexpr std::int32_t kKeySpineLow = 4, kKeyWaist = 5, kKeyHead = 6, kKeyRoot = 26;

// The bones' parents, with a parent past the list, the bone itself, or one closing a loop made a root; and the order
// parents first.
void bone_tree(const M2Model& model, std::vector<std::int32_t>& parents, std::vector<std::uint32_t>& order) {
    const std::size_t n = model.bones.size();
    parents.assign(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        const std::int16_t p = model.bones[i].parent;
        if (p >= 0 && static_cast<std::size_t>(p) < n && static_cast<std::size_t>(p) != i) parents[i] = p;
    }
    // A loop's bone that reaches itself is cut from its parent.
    for (std::size_t i = 0; i < n; ++i) {
        std::int32_t at = parents[i];
        for (std::size_t steps = 0; at >= 0 && steps <= n; ++steps) {
            if (static_cast<std::size_t>(at) == i) {
                parents[i] = -1;
                break;
            }
            at = parents[static_cast<std::size_t>(at)];
        }
    }
    std::vector<std::vector<std::uint32_t>> children(n);
    order.clear();
    for (std::size_t i = 0; i < n; ++i) {
        if (parents[i] < 0) order.push_back(static_cast<std::uint32_t>(i));
        else children[static_cast<std::size_t>(parents[i])].push_back(static_cast<std::uint32_t>(i));
    }
    for (std::size_t k = 0; k < order.size(); ++k)
        for (std::uint32_t c : children[order[k]]) order.push_back(c);
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Tables

AnimationTable AnimationTable::from(const DbcTable& table) {
    AnimationTable out;
    for (std::uint32_t r = 0; r < table.rows(); ++r)
        out.add(AnimationRow{table.u32(r, 0), std::string(table.string(r, 1)), table.u32(r, 4), table.u32(r, 5)});
    return out;
}

void AnimationTable::add(AnimationRow row) {
    if (!row.name.empty()) by_name_.insert_or_assign(lower(row.name), row.id); // a newer client's rows have none
    const std::uint32_t id = row.id;
    rows_.insert_or_assign(id, std::move(row));
}

const AnimationRow* AnimationTable::row(std::uint32_t id) const {
    const auto it = rows_.find(id);
    return it == rows_.end() ? nullptr : &it->second;
}

std::optional<std::uint32_t> AnimationTable::id_of(std::string_view name) const {
    const auto it = by_name_.find(lower(name));
    if (it == by_name_.end()) return std::nullopt;
    return it->second;
}

CreatureDbcTables CreatureDbcTables::read(const MpqArchiveSet& archives, std::vector<std::string>* problems,
                                          const std::filesystem::path& definitions) {
    std::vector<std::string> dbc_problems; // the two looks' tables', kept when their DB2 pair is not there either
    auto table = [&](std::string_view name, std::uint32_t fields) -> std::optional<DbcTable> {
        const std::string file = "DBFilesClient\\" + std::string(name) + ".dbc";
        std::optional<std::vector<std::byte>> bytes;
        try {
            bytes = archives.read(file);
        } catch (const std::exception& e) {
            if (problems) problems->push_back(file + ": " + e.what());
            return std::nullopt;
        }
        if (!bytes) {
            if (problems) problems->push_back(file + " is not in the archive folder");
            return std::nullopt;
        }
        std::string why;
        auto t = read_dbc(*bytes, &why);
        if (!t) {
            if (problems) problems->push_back(file + ": " + why);
            return std::nullopt;
        }
        if (t->fields() < fields) {
            if (problems)
                problems->push_back(file + ": " + std::to_string(t->fields()) + " fields, not the " +
                                    std::to_string(fields) + " read");
            return std::nullopt;
        }
        return t;
    };
    std::vector<std::string>* const all = problems;
    // AnimationData: the archive folder's, with its names; else a CASC install's, with ids and fallbacks alone (a
    // newer client's has no names: eq_race_model_mappings.txt gives EQ's animations their ids).
    std::vector<std::string> animation_problems;
    problems = &animation_problems;
    auto animations = table("AnimationData", 8);
    problems = all;
    std::optional<AnimationTable> animations2;
    if (!animations) {
        if (const auto t = Db2NamedTable::read(archives, "AnimationData", definitions)) {
            animations2.emplace();
            for (std::uint32_t r = 0; r < t->rows(); ++r)
                animations2->add(AnimationRow{t->id(r), {}, 0, t->u32(r, t->column("Fallback"))});
        } else if (problems) {
            problems->insert(problems->end(), animation_problems.begin(), animation_problems.end());
        }
    }
    problems = &dbc_problems;
    auto displays = table("CreatureDisplayInfo", 16);
    auto models = table("CreatureModelData", 28);
    problems = all;
    if (displays && models) {
        CreatureDbcTables out = from(std::move(displays), std::move(models), std::move(animations));
        if (animations2) out.animations_ = std::move(*animations2);
        // The creatures' sounds: without them a race block's `sounds = creature` gives none (not a problem here).
        std::vector<std::string> quiet;
        problems = &quiet;
        out.sound_data_ = table("CreatureSoundData", 38);
        out.sound_entries_ = table("SoundEntries", 30);
        // A pack's cache made from a CASC install: its rows' geosets, which a 3.3.5 CreatureDisplayInfo cannot hold
        // (id, display, geoset index, value: the DB2 table's columns; docs/formats/dbc.md).
        if (const auto g = table("CreatureDisplayInfoGeosetData", 4))
            for (std::uint32_t r = 0; r < g->rows(); ++r)
                out.dbc_geosets_[g->i32(r, 1)].emplace_back(g->u32(r, 2), g->u32(r, 3));
        return out;
    }

    // A CASC install's DB2 pair, its columns by name.
    std::string why_displays, why_models;
    auto displays2 = Db2NamedTable::read(archives, "CreatureDisplayInfo", definitions, &why_displays);
    auto models2 = Db2NamedTable::read(archives, "CreatureModelData", definitions, &why_models);
    CreatureDbcTables out = from(std::nullopt, std::nullopt, std::move(animations));
    if (animations2) out.animations_ = std::move(*animations2);
    if (displays2 && models2) {
        out.displays2_ = std::move(displays2);
        out.models2_ = std::move(models2);
        // Since the 8.x clients a row's geosets are rows of their own (CreatureGeosetData was CreatureDisplayInfo's
        // column before). An older install has no such table, which is no problem: every variant shows, as there.
        out.geosets2_ = Db2NamedTable::read(archives, "CreatureDisplayInfoGeosetData", definitions);
        if (out.geosets2_) out.geosets2_->index_by(out.geosets2_->column("CreatureDisplayInfoID"));
        out.sound_data2_ = Db2NamedTable::read(archives, "CreatureSoundData", definitions);
        out.sound_kit_entries2_ = Db2NamedTable::read(archives, "SoundKitEntry", definitions);
        if (out.sound_kit_entries2_) out.sound_kit_entries2_->index_by(out.sound_kit_entries2_->column("SoundKitID"));
        return out;
    }
    if (problems) {
        problems->insert(problems->end(), dbc_problems.begin(), dbc_problems.end());
        if (!displays2) problems->push_back(why_displays);
        if (!models2) problems->push_back(why_models);
    }
    return out;
}

CreatureDbcTables CreatureDbcTables::from(std::optional<DbcTable> displays, std::optional<DbcTable> models,
                                          std::optional<DbcTable> animations) {
    CreatureDbcTables out;
    out.displays_ = std::move(displays);
    out.models_ = std::move(models);
    if (animations) out.animations_ = AnimationTable::from(*animations);
    return out;
}

std::optional<CreatureLook> CreatureDbcTables::look_db2(std::int32_t display) const {
    const auto row = displays2_->row_of(static_cast<std::uint32_t>(display));
    if (!row) return std::nullopt;
    const auto model_row = models2_->row_of(displays2_->u32(*row, displays2_->column("ModelID")));
    if (!model_row) return std::nullopt;
    const std::uint32_t file = models2_->u32(*model_row, models2_->column("FileDataID"));
    if (file == 0) return std::nullopt;
    CreatureLook look;
    look.display = display;
    look.model = file_id_name(file, "m2");
    // A row names its skins by number, not by a name in the model's folder.
    const Db2Column* skins = displays2_->column("TextureVariationFileDataID");
    for (std::uint32_t i = 0; i < 3; ++i)
        if (const std::uint32_t skin = displays2_->u32(*row, skins, i)) look.skins[i] = file_id_name(skin, "blp");
    look.scale = table_scale(displays2_->f32(*row, displays2_->column("CreatureModelScale"))) *
                 table_scale(models2_->f32(*model_row, models2_->column("ModelScale")));
    look.sound_data = displays2_->i32(*row, displays2_->column("SoundID"));
    if (look.sound_data <= 0) look.sound_data = models2_->i32(*model_row, models2_->column("SoundID"));
    look.extended = displays2_->i32(*row, displays2_->column("ExtendedDisplayInfoID"));
    if (geosets2_) {
        const Db2NamedTable& g = *geosets2_;
        const Db2Column* index = g.column("GeosetIndex");
        const Db2Column* value = g.column("GeosetValue");
        std::vector<std::pair<std::uint32_t, std::uint32_t>> pairs;
        for (const std::uint32_t r : g.rows_with(g.column("CreatureDisplayInfoID"), static_cast<std::uint32_t>(display)))
            pairs.emplace_back(g.u32(r, index), g.u32(r, value));
        look.geoset_ids = geoset_ids_of(pairs);
    }
    return look;
}

std::optional<CreatureSounds> CreatureDbcTables::sounds(std::int32_t id) const {
    if (id <= 0) return std::nullopt;
    CreatureSounds out;
    out.id = id;
    if (displays2_) {
        if (!sound_data2_ || !sound_kit_entries2_) return std::nullopt;
        const Db2NamedTable& d = *sound_data2_;
        const auto row = d.row_of(static_cast<std::uint32_t>(id));
        if (!row) return std::nullopt;
        auto kit = [&](const char* column, std::uint32_t index = 0) {
            return sound_kit_files(*sound_kit_entries2_, d.u32(*row, d.column(column), index));
        };
        out.exertion = kit("SoundExertionID");
        out.exertion_critical = kit("SoundExertionCriticalID");
        out.injury = kit("SoundInjuryID");
        out.injury_critical = kit("SoundInjuryCriticalID");
        out.death = kit("SoundDeathID");
        out.stand = kit("SoundStandID");
        for (std::uint32_t i = 0; i < 5; ++i)
            for (SpellSoundFile& f : kit("SoundFidget", i)) out.fidget.push_back(std::move(f));
        out.loop = kit("LoopSoundID");
        out.jump_start = kit("SoundJumpStartID");
        return out;
    }
    if (!sound_data_ || !sound_entries_) return std::nullopt;
    const auto row = sound_data_->row_of(id);
    if (!row) return std::nullopt;
    // CreatureSoundDataRec: id, exertion (1), exertion critical (2), injury (3), injury critical (4), crushing blow,
    // death (6), stun, stand (8), footstep, aggro, wing flap, wing glide, alert, fidget[5] (14-18), custom attack[4],
    // NPC sound, loop (24), impact type, jump start (26), ...
    auto entry = [&](std::uint32_t field) { return sound_entry_files(*sound_entries_, sound_data_->i32(*row, field)); };
    out.exertion = entry(1);
    out.exertion_critical = entry(2);
    out.injury = entry(3);
    out.injury_critical = entry(4);
    out.death = entry(6);
    out.stand = entry(8);
    for (std::uint32_t i = 0; i < 5; ++i)
        for (SpellSoundFile& f : entry(14 + i)) out.fidget.push_back(std::move(f));
    out.loop = entry(24);
    out.jump_start = entry(26);
    return out;
}

std::array<std::optional<std::vector<SpellSoundFile>>, kRaceSoundKinds>
race_sound_table(const EqRaceModelOverride& block, const std::optional<CreatureSounds>& creature) {
    std::array<std::optional<std::vector<SpellSoundFile>>, kRaceSoundKinds> out;
    if (block.creature_sounds && creature) {
        const auto kinds = eq_kind_sounds(*creature);
        for (std::size_t k = 0; k < kRaceSoundKinds; ++k) out[k] = kinds[k]; // empty: silent
    }
    for (const auto& [kind, files] : block.sounds)
        if (kind < kRaceSoundKinds) out[kind] = files;
    for (const std::size_t kind : block.eq_sounds)
        if (kind < kRaceSoundKinds) out[kind].reset();
    return out;
}

std::array<std::vector<SpellSoundFile>, kRaceSoundKinds> eq_kind_sounds(const CreatureSounds& s) {
    std::array<std::vector<SpellSoundFile>, kRaceSoundKinds> out;
    auto set = [&](std::string_view kind, const std::vector<SpellSoundFile>& first,
                   const std::vector<SpellSoundFile>& else_ = {}) {
        out[*race_sound_kind(kind)] = first.empty() ? else_ : first;
    };
    set("loop", s.loop);
    set("idle1", s.stand, s.fidget);
    set("idle2", s.fidget, s.stand);
    set("jump", s.jump_start);
    for (const char* hit : {"hit1", "hit2", "hit3", "hit4"}) set(hit, s.injury);
    set("gasp1", s.injury_critical, s.injury);
    set("gasp2", s.injury_critical, s.injury);
    set("death", s.death);
    set("attack1", s.exertion);
    set("attack2", s.exertion);
    set("attack3", s.exertion_critical, s.exertion);
    return out;
}

std::optional<CreatureLook> CreatureDbcTables::look(std::int32_t display) const {
    if (displays2_ && models2_) return look_db2(display);
    if (!displays_ || !models_) return std::nullopt;
    const auto row = displays_->row_of(display);
    if (!row) return std::nullopt;
    const auto model_row = models_->row_of(displays_->i32(*row, 1));
    if (!model_row) return std::nullopt;
    CreatureLook look;
    look.display = display;
    look.model = m2_file_name(models_->string(*model_row, 2));
    if (look.model.empty()) return std::nullopt;
    // ReplaceMonsterSkin: each variation is a file of the model's own folder.
    const auto slash = look.model.find_last_of('\\');
    const std::string folder = slash == std::string::npos ? std::string() : look.model.substr(0, slash + 1);
    for (std::uint32_t i = 0; i < 3; ++i) {
        const std::string_view skin = displays_->string(*row, 6 + i);
        if (!skin.empty()) look.skins[i] = folder + std::string(skin) + ".blp";
    }
    look.geosets = displays_->u32(*row, 14);
    look.scale = table_scale(displays_->f32(*row, 4)) * table_scale(models_->f32(*model_row, 4));
    // CreatureDisplayInfoRec m_soundID, else CreatureModelDataRec m_soundID (13): most rows give none of their own.
    look.sound_data = displays_->i32(*row, 2);
    if (look.sound_data <= 0) look.sound_data = models_->i32(*model_row, 13);
    look.extended = displays_->i32(*row, 3); // CreatureDisplayInfoRec m_extendedDisplayInfoID
    if (const auto g = dbc_geosets_.find(display); g != dbc_geosets_.end()) look.geoset_ids = geoset_ids_of(g->second);
    return look;
}

std::vector<std::uint16_t> geoset_ids_of(std::span<const std::pair<std::uint32_t, std::uint32_t>> pairs) {
    std::vector<std::uint16_t> ids;
    for (const auto& [index, value] : pairs)
        if (index < 600 && value < 100) ids.push_back(static_cast<std::uint16_t>((index + 1) * 100 + value));
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

bool character_npc(const CreatureLook& look) {
    if (look.extended > 0) return true;
    const std::string model = lower(look.model);
    return model.starts_with("character\\") || model.starts_with("character/");
}

std::vector<CreatureLook> without_character_npcs(std::vector<CreatureLook> rows) {
    std::set<std::string> dressed; // the models named by number some row dresses, lower case
    for (const CreatureLook& l : rows)
        if (character_npc(l) && lower(l.model).starts_with("fileid\\")) dressed.insert(lower(l.model));
    std::erase_if(rows, [&](const CreatureLook& l) { return character_npc(l) || dressed.contains(lower(l.model)); });
    return rows;
}

std::vector<CreatureLook> CreatureDbcTables::looks() const {
    std::vector<CreatureLook> out;
    if (displays2_ && models2_) {
        for (std::uint32_t r = 0; r < displays2_->rows(); ++r)
            if (auto l = look_db2(static_cast<std::int32_t>(displays2_->id(r)))) out.push_back(std::move(*l));
    } else if (displays_) {
        for (std::uint32_t r = 0; r < displays_->rows(); ++r)
            if (auto l = look(displays_->i32(r, 0))) out.push_back(std::move(*l));
    }
    std::sort(out.begin(), out.end(),
              [](const CreatureLook& a, const CreatureLook& b) { return a.display < b.display; });
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Sequences and animations

std::optional<SequenceChoice> m2_choose_sequence(const M2Model& model, std::uint32_t id, std::uint16_t variation,
                                                 const AnimationTable& animations) {
    if (model.sequences.empty()) return std::nullopt;
    auto choice = [&](std::uint32_t found, int mode, bool last_resort) -> std::optional<SequenceChoice> {
        const auto i = sequence_of(model, found, found == id ? variation : std::uint16_t{0});
        if (!i) return std::nullopt;
        return SequenceChoice{*i, found, mode, found != id, last_resort};
    };
    if (has_sequence(model, id)) return choice(id, 0, false);
    std::uint32_t default_id = model.sequences.front().id;
    if (has_sequence(model, kAnimStand)) default_id = kAnimStand;
    else if (has_sequence(model, kAnimClosed)) default_id = kAnimClosed;
    // The walk: each row's fallback until the model has one; a row missing, seen before, or naming itself ends it at
    // the last resort. A row of flag 0x10 turns the direction about, one of 0x20 stops it (SequenceFallbackById).
    std::set<std::uint32_t> seen;
    int direction = 1, reversals = 0;
    for (std::uint32_t at = id;;) {
        const AnimationRow* row = animations.row(at);
        if (!row || !seen.insert(at).second || row->fallback == at) return choice(default_id, 0, true);
        if (row->flags & 0x10) {
            reversals += direction;
            direction = -direction;
        }
        if (row->flags & 0x20) {
            reversals += direction;
            direction = 0;
        }
        at = row->fallback;
        if (has_sequence(model, at)) {
            const int mode = direction > 0 ? 0 : direction < 0 ? 1 : (reversals > 0 ? 3 : 2);
            return choice(at, mode, false);
        }
    }
}

std::span<const CreatureAnimation> creature_animations() { return kCreatureAnimations; }

bool m2_locomotion_animation(std::uint32_t id) {
    switch (id) {
    case 4: case 5: case 11: case 12: case 13: case 37: case 38: case 39: case 42: case 43: case 44: case 45:
    case 119: case 135: case 143: case 187: case 223:
        return true;
    default:
        return false;
    }
}

std::string creature_code(std::int32_t display, float scale, const std::array<CreatureGrip, 3>& grips,
                          const std::array<std::string, 3>& skins, float held_scale) {
    std::string code = "M2C" + std::to_string(display);
    if (scale != 1.0f) {
        char s[32];
        std::snprintf(s, sizeof s, "S%g", static_cast<double>(scale));
        code += s;
    }
    code += hand_grips_code(grips);
    if (skins != std::array<std::string, 3>{}) {
        // The names hashed (FNV-1a), as the grips are: the same skins the same code on every run.
        std::uint32_t hash = 2166136261u;
        for (const std::string& s : skins) {
            for (const char ch : s) hash = (hash ^ static_cast<unsigned char>(ch)) * 16777619u;
            hash = (hash ^ 0xffu) * 16777619u; // between the names
        }
        code += "K" + std::to_string(hash);
    }
    if (held_scale != 1.0f) {
        char s[32];
        std::snprintf(s, sizeof s, "H%g", static_cast<double>(held_scale));
        code += s;
    }
    return code;
}

namespace {

// A grip key's value: a turn, a tilt and a roll in degrees, then perhaps an offset of three numbers.
std::optional<CreatureGrip> parse_grip(std::string_view text) {
    std::vector<float> numbers;
    std::string_view rest = trim(text);
    while (!rest.empty()) {
        const auto end = std::min(rest.find_first_of(" \t"), rest.size());
        const auto v = override_float(rest.substr(0, end));
        if (!v) return std::nullopt;
        numbers.push_back(*v);
        rest = trim(rest.substr(end));
    }
    if (numbers.size() != 3 && numbers.size() != 6) return std::nullopt;
    CreatureGrip g{numbers[0], numbers[1], numbers[2], glm::vec3(0.0f)};
    if (numbers.size() == 6) g.offset = glm::vec3(numbers[3], numbers[4], numbers[5]);
    return g;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// The conversion

CharacterModel m2_creature_model(M2Model model, const M2Skin& skin, const AnimationTable& animations,
                                 const CreatureConversion& how, std::vector<std::string>* notes) {
    auto note = [&](std::string why) {
        if (notes) notes->push_back(std::move(why));
    };
    const float k = std::isfinite(how.scale) && how.scale > 0.0f ? how.scale : 1.0f;

    // ReplaceMonsterSkin: the row's skins in replaceable textures 11, 12 and 13.
    for (M2Texture& t : model.textures)
        if (t.type >= 11 && t.type <= 13 && !how.skins[t.type - 11].empty()) {
            t.file = how.skins[t.type - 11];
            t.type = 0;
        }

    // The animations EQ's tags ask for, and the sequences they play; their .anim files read.
    struct Wanted {
        std::string tag;
        SequenceChoice choice;
    };
    std::vector<Wanted> wanted;
    {
        std::map<std::string, AnimationChoice, std::less<>> all;
        for (const CreatureAnimation& a : kCreatureAnimations)
            all.emplace(std::string(a.tag), AnimationChoice{std::string(a.name), 0});
        for (const auto& [tag, c] : how.animations) all.insert_or_assign(tag, c);
        for (const auto& [tag, c] : all) {
            // A list's entries in order: the first the model has a sequence of; else the first's fallbacks.
            std::vector<const AnimationChoice*> entries{&c};
            for (const AnimationChoice& t : c.then) entries.push_back(&t);
            std::optional<std::uint32_t> id;
            std::uint16_t variation = 0;
            std::optional<SequenceChoice> chosen;
            for (const AnimationChoice* e : entries) {
                const auto this_id = e->id ? e->id : animations.id_of(e->name);
                if (!this_id) {
                    note(tag + ": no animation named " + e->name);
                    continue;
                }
                if (!id) {
                    id = this_id;
                    variation = e->variation;
                }
                const auto exact = m2_choose_sequence(model, *this_id, e->variation, animations);
                if (exact && !exact->fell_back) {
                    chosen = exact;
                    break;
                }
            }
            if (!id) continue;
            if (!chosen) chosen = m2_choose_sequence(model, *id, variation, animations);
            // A walk that ends at the last resort is left to EQ's own fallbacks, which end at the stand too.
            if (!chosen || (chosen->last_resort && tag != "STND")) continue;
            wanted.push_back(Wanted{tag, *chosen});
        }
    }
    for (const Wanted& w : wanted) {
        const std::size_t keyed = m2_keyed_sequence(model, w.choice.index);
        if (keyed >= model.sequences.size() || model.sequences[keyed].in_model() || !how.read_anim) continue;
        if (const auto bytes = how.read_anim(model.sequences[keyed])) {
            std::string why;
            if (!read_m2_anim(model, keyed, *bytes, &why)) note("sequence " + std::to_string(keyed) + ": " + why);
        }
    }

    // The mesh: the batches the row's geosets show (ApplyMonsterGeosets: a group's four bits not 0 show that
    // variant of the group alone), each with its colour, transparency and texture motion.
    auto shown = [&](std::uint16_t id) {
        const std::uint32_t group = id / 100;
        // A newer client's row: the variants it picks, its other groups' parts hidden; the ungrouped parts (0 to 99)
        // always.
        if (!how.geoset_ids.empty())
            return group == 0 || std::binary_search(how.geoset_ids.begin(), how.geoset_ids.end(), id);
        if (group < 1 || group > 8) return true;
        const std::uint32_t pick = (how.geosets >> ((group - 1) * 4)) & 0xF;
        return pick == 0 || id == group * 100 + pick;
    };
    // Batch alpha. The reference client animates each batch's colour alpha and transparency weight on the sequence
    // the model plays (CM2Model::AnimateMT @0x0082F0F0, M2AnimateTrack @0x0082B340) and, each frame, skips a batch
    // whose alpha (the model's times both) is under 0.0001 (CM2Scene::Animate @0x00821A20; GetNumGeometryBatches
    // @0x00827A90 counts the same). Here a part's material animation plays the stand's keys for every spawn of the
    // model, and each clip that changes a part's colour, alpha or texture motion names it (AnimationClip::part_looks,
    // below), which a spawn playing the clip draws on the clip's sequence (render/actor_renderer.cpp prepare): the
    // DreadLord's bats and the fire elemental's falling bracers show at their deaths. A batch seen in none of the clips
    // kept is left out.
    std::vector<bool> unseen(skin.batches.size(), false);
    std::size_t material_sequence = 0;
    const auto stand = std::find_if(wanted.begin(), wanted.end(), [](const Wanted& w) { return w.tag == "STND"; });
    if (stand != wanted.end()) material_sequence = stand->choice.index;
    if (!wanted.empty()) {
        std::set<std::size_t> kept;
        for (const Wanted& w : wanted) kept.insert(w.choice.index);
        std::size_t hidden = 0;
        for (std::size_t bi = 0; bi < skin.batches.size(); ++bi) {
            unseen[bi] = std::none_of(kept.begin(), kept.end(),
                                      [&](std::size_t q) { return m2_batch_seen(model, skin.batches[bi], q); });
            if (unseen[bi]) ++hidden;
        }
        if (hidden) note(std::to_string(hidden) + " batches seen in none of its animations left out");
    }

    std::vector<std::string> skipped;
    std::string why;
    const auto shared = std::make_shared<const M2Model>(model);
    auto mesh = m2_static_mesh(
        model, skin, &skipped, &why,
        [&](std::size_t bi) {
            const M2Skin::Batch& b = skin.batches[bi];
            return unseen[bi] || (b.section < skin.sections.size() && !shown(skin.sections[b.section].id));
        },
        shared, material_sequence);
    if (!mesh) throw std::runtime_error(why);
    for (std::string& s : skipped) note("left out " + s);
    if (mesh->indices.empty()) throw std::runtime_error("nothing of it is drawn");

    CharacterModel m;
    m.code = how.code;
    m.source = model.name;
    m.eqg = true; // bind-space vertices, EQG winding (M2Mesh::front_ccw), EQG held-item and bone-group rules

    // Bones: the model's, then still ones for the points and for vertices no bone moves.
    const std::size_t n = model.bones.size();
    bone_tree(model, m.parents, m.order);
    if (m2_head_look_bones(model, m.key_neck, m.key_head)) {
        m.key_neck_at = model.bones[static_cast<std::size_t>(m.key_neck)].pivot * k;
        m.key_head_at = model.bones[static_cast<std::size_t>(m.key_head)].pivot * k;
    }
    for (std::size_t i = 0; i < n; ++i) m.bone_names.push_back("CHEST_M2_" + std::to_string(i));
    struct Extra {
        std::int32_t parent;
        glm::vec3 at; // model units, rest
    };
    std::vector<Extra> extras;
    auto add_bone = [&](std::string name, std::int32_t parent, glm::vec3 at) {
        m.bone_names.push_back(std::move(name));
        m.parents.push_back(parent);
        extras.push_back(Extra{parent, at});
        return static_cast<int>(m.bone_names.size() - 1);
    };
    // Vertices no bone moves stay where they are, on a root of their own.
    int still = -1;
    auto still_bone = [&] {
        if (still < 0) still = add_bone("CHEST_M2_STILL", -1, glm::vec3(0.0f));
        return still;
    };
    // An attachment's point: a still child of its bone at its place, the model's base without one.
    auto point_bone = [&](std::string name, std::uint32_t attachment) -> int {
        const M2Attachment* a = m2_attachment(model, attachment);
        if (!a || a->bone >= n) return -1;
        return add_bone(std::move(name), static_cast<std::int32_t>(a->bone), a->position);
    };
    // The hands, in their grips (hand_grip_pose, in the rest pose below). A model without a held-item hand point
    // (attachments 1 and 2; many creatures have none) holds EQ's items at its spell hand point instead (22 right, 21
    // left), so they are drawn rather than left out. A guess at where the hand holds, not a rule of the original:
    // docs/unknowns.md. A shield without point 0 goes to the left hand, as EQG dressing already does
    // (character_dress.cpp).
    struct Hand {
        const char* name;
        std::uint32_t attachment;
        std::uint32_t fallback; // 0: none
    };
    const Hand hands[] = {{"ARMR_WEAP", 1, 22}, {"ARML_WEAP", 2, 21}, {"ARML_SHLD", 0, 0}};
    std::vector<std::string> fell_back;
    for (std::size_t i = 0; i < 3; ++i) {
        m.grip_bones[i] = point_bone(hands[i].name, hands[i].attachment);
        if (m.grip_bones[i] < 0 && hands[i].fallback) {
            m.grip_bones[i] = point_bone(hands[i].name, hands[i].fallback);
            if (m.grip_bones[i] >= 0) fell_back.push_back(std::to_string(hands[i].fallback));
        }
        if (m.grip_bones[i] >= 0) m.grip_places[i] = extras.back().at * k;
    }
    if (!fell_back.empty())
        note("no held-item hand point; EQ's items at spell hand point" + std::string(fell_back.size() > 1 ? "s " : " ") +
             fell_back.front() + (fell_back.size() > 1 ? " and " + fell_back.back() : std::string()));
    m.grips = how.grips;
    m.held_scale = std::isfinite(how.held_scale) && how.held_scale > 0.0f ? how.held_scale : 1.0f;
    m.name_bone = point_bone("HEAD_NAME", 18);
    const std::pair<const char*, std::uint32_t> spell_points[] = {
        {"SPELLPOINT_DEFAULT", 19}, {"SPELLPOINT_CHEST", 34}, {"SPELLPOINT_HEAD", 20},
        {"SPELLPOINT_LHAND", 21},   {"SPELLPOINT_RHAND", 22}, {"SPELLPOINT_MOUTH", 17},
    };
    for (const auto& [point, attachment] : spell_points) {
        const std::string bone = std::string("CHEST_M2_") + (point + 11); // "CHEST_M2_HEAD"
        int b = point_bone(bone, attachment);
        if (b < 0 && attachment == 19) b = add_bone(bone, -1, glm::vec3(0.0f)); // the feet: the model's origin
        if (b >= 0) m.points.push_back(ModelPoint{point, bone, glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f)});
    }

    // Vertices, from the skin's in the mesh's order.
    m.vertices.reserve(skin.vertices.size());
    for (std::uint16_t index : skin.vertices) {
        if (index >= model.vertices.size()) { // past the model's: m2_static_mesh left its triangles out
            SkinnedVertex s;
            s.bones = {static_cast<std::uint16_t>(still_bone()), 0, 0, 0};
            s.weights = {1.0f, 0.0f, 0.0f, 0.0f};
            m.vertices.push_back(s);
            continue;
        }
        const M2Vertex& v = model.vertices[index];
        SkinnedVertex s;
        s.position = v.position * k;
        s.normal = v.normal;
        s.uv = v.uv[0];
        s.uv2 = v.uv[1];
        float total = 0.0f;
        std::size_t used = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            if (v.bone_weights[i] == 0 || v.bone_indices[i] >= n) continue;
            s.bones[used] = v.bone_indices[i];
            s.weights[static_cast<glm::length_t>(used)] = static_cast<float>(v.bone_weights[i]);
            total += static_cast<float>(v.bone_weights[i]);
            ++used;
        }
        if (used == 0) {
            s.bones = {static_cast<std::uint16_t>(still_bone()), 0, 0, 0};
            s.weights = {1.0f, 0.0f, 0.0f, 0.0f};
        } else {
            for (std::size_t i = used; i < 4; ++i) s.weights[static_cast<glm::length_t>(i)] = 0.0f;
            s.weights /= total;
        }
        m.vertices.push_back(s);
    }
    m.indices = std::move(mesh->indices);
    m.parts = std::move(mesh->parts);
    m.materials = std::move(mesh->materials);

    // The extra bones join the order after their parents.
    for (std::size_t e = 0; e < extras.size(); ++e) m.order.push_back(static_cast<std::uint32_t>(n + e));
    const std::size_t bones = m.bone_names.size();
    m.inverse_bind.assign(bones, glm::mat4(1.0f));

    // The rest pose: every bone at rest (the vertices as stored), the extra ones at their places.
    AnimationClip rest;
    rest.tracks.resize(bones);
    for (std::size_t i = 0; i < n; ++i) rest.tracks[i] = AnimationTrack{BonePose{}};
    for (std::size_t e = 0; e < extras.size(); ++e) {
        BonePose p;
        p.translation = extras[e].at * k;
        rest.tracks[n + e] = AnimationTrack{p};
    }
    for (std::size_t i = 0; i < 3; ++i)
        if (m.grip_bones[i] >= 0)
            rest.tracks[static_cast<std::size_t>(m.grip_bones[i])] =
                AnimationTrack{hand_grip_pose(m.grip_places[i], m.grips[i])};

    // Each animated part's look (colour, alpha, texture transform) through the stand, its global sequences held: its
    // one look when it holds still, else nullopt (every other clip then plays the part's own, as the stand's keys and
    // a clip's need not line up). Global sequences run on the scene's clock whatever the clip, so they change nothing.
    std::map<std::pair<const MaterialAnimation*, const M2Skin::Batch*>, std::optional<PartLook>> stand_looks;
    for (const Material& mat : m.materials) {
        const M2Skin::Batch* batch = mat.animation ? m2_animation_batch(*mat.animation) : nullptr;
        if (!batch) continue;
        const std::uint32_t length =
            material_sequence < model.sequences.size()
                ? model.sequences[m2_keyed_sequence(model, material_sequence)].duration
                : 0;
        const PartLook first = part_look(model, *batch, material_sequence, 0);
        bool holds = true;
        for (std::uint32_t t = 0; holds; t = std::min(t + 33, length)) {
            holds = same_look(part_look(model, *batch, material_sequence, t), first);
            if (t >= length) break;
        }
        stand_looks.emplace(std::make_pair(mat.animation.get(), batch),
                            holds ? std::optional<PartLook>(first) : std::nullopt);
    }

    // Clips: each wanted sequence sampled every 33 ms and at its end, once however many tags play it.
    constexpr std::uint32_t kStepMs = 33;
    std::map<std::pair<std::size_t, int>, std::string> made; // (sequence, mode) -> the first clip made of it
    std::size_t poses = 0;
    for (const Wanted& w : wanted) {
        const std::string name = w.tag + "_BA_1";
        const int mode = w.choice.mode == 1 ? 1 : 0; // 2 and 3 (held) are played forward: docs/unknowns.md
        const auto key = std::make_pair(w.choice.index, mode);
        if (const auto it = made.find(key); it != made.end()) {
            m.clips.emplace(name, m.clips.at(it->second));
            continue;
        }
        const std::size_t keyed = m2_keyed_sequence(model, w.choice.index);
        if (keyed >= model.sequences.size()) continue;
        const M2Sequence& seq = model.sequences[w.choice.index];
        if (!model.sequences[keyed].in_model()) {
            const bool loaded = std::any_of(model.bones.begin(), model.bones.end(), [&](const M2Bone& b) {
                return keyed < b.rotation.sequences.size() && b.rotation.sequences[keyed].loaded;
            });
            if (!loaded && !model.bones.empty()) {
                note(w.tag + ": its sequence's .anim file was not read");
                continue;
            }
        }
        std::uint32_t duration = seq.duration ? seq.duration : model.sequences[keyed].duration;
        duration = std::min(duration, (eqg_character::kMaxClipFrames - 1) * kStepMs);
        std::vector<std::uint32_t> times;
        for (std::uint32_t ms = 0; ms < duration; ms += kStepMs) times.push_back(ms);
        times.push_back(duration);
        if (n * times.size() > eqg_character::kMaxModelPoses - poses) {
            note(w.tag + ": left out, the model's clips are past " + std::to_string(eqg_character::kMaxModelPoses) +
                 " poses");
            continue;
        }
        poses += n * times.size();
        AnimationClip a;
        a.frame_ms = kStepMs;
        a.frame_count = static_cast<std::uint32_t>(times.size());
        a.duration_ms = duration;
        a.frame_times_ms = times;
        a.source_sequence = static_cast<std::int32_t>(w.choice.index);
        a.source_backwards = mode == 1;
        if (m2_locomotion_animation(seq.id) && std::isfinite(seq.move_speed) && seq.move_speed != 0.0f)
            a.move_speed = std::fabs(seq.move_speed) * how.scale;
        a.blend_ms = static_cast<std::int32_t>(std::min<std::uint32_t>(seq.blend_time, 60000));
        // The parts whose look differs from the stand's in it, played on its sequence by the spawns playing it. The
        // stand itself plays on every spawn's shared records (the material animation's own).
        if (key != std::make_pair(material_sequence, 0)) {
            for (const auto& [anim, stand_look] : stand_looks) {
                bool differs = !stand_look;
                for (std::size_t f = 0; f < times.size() && !differs; ++f)
                    differs = !same_look(part_look(model, *anim.second, w.choice.index, times[f]), *stand_look);
                if (differs) a.part_looks.push_back(ClipPartLook{anim.first});
            }
        }
        a.tracks = rest.tracks;
        for (std::size_t i = 0; i < n; ++i) {
            std::vector<BonePose> keys;
            keys.reserve(times.size());
            for (std::uint32_t ms : times)
                keys.push_back(bone_pose(model, model.bones[i], w.choice.index, mode == 1 ? duration - ms : ms, k));
            a.tracks[i] = AnimationTrack(BoneFrames(std::move(keys)));
        }
        made.emplace(key, name);
        m.clips.emplace(name, std::move(a));
    }
    m.clips.emplace("", std::move(rest));
    // Bones that move apart from the clip: on a global sequence's clock, or turned to the camera.
    for (std::size_t i = 0; i < n; ++i) {
        const M2Bone& b = model.bones[i];
        LiveBone live;
        live.bone = static_cast<std::uint32_t>(i);
        live.billboard = b.flags & 0x78;
        live.pivot = b.pivot * k;
        bool any = live.billboard != 0;
        any |= global_loop(model, b.translation, glm::vec3(0.0f), live.translation,
                           [k](const glm::vec3& t) { return t * k; });
        any |= global_loop(model, b.rotation, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), live.rotation, [](glm::quat r) {
            const float len = glm::length(r);
            return std::isfinite(len) && len > 0.0f ? r / len : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        });
        any |= global_loop(model, b.scale, glm::vec3(1.0f), live.scale, [](const glm::vec3& s) { return s; });
        if (any) m.live_bones.push_back(std::move(live));
    }
    // Its own particle emitters and ribbons, run on the spawn's bones (app::ActorGlows, game/m2_effects.h).
    if (!how.file.empty() && (!model.particle_emitters.empty() || !model.ribbons.empty())) {
        MeshGlow glow;
        glow.model = how.file;
        glow.scale = k;
        glow.spawn_bones = true;
        m.glows.push_back(std::move(glow));
    }
    m.clip_aliases = eqg_character::classic_aliases([&](std::string_view t) { return m.clips.contains(t); });

    glm::vec3 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
    for (const SkinnedVertex& v : m.vertices) {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    m.bounds_min = lo;
    m.bounds_max = hi;
    m.compact_animations();
    return m;
}

bool m2_head_look_bones(const M2Model& model, std::int32_t& neck, std::int32_t& head) {
    neck = head = -1;
    std::vector<std::int32_t> parents;
    std::vector<std::uint32_t> order;
    bone_tree(model, parents, order);
    const auto key = [&](std::int32_t b) { return b >= 0 ? model.bones[static_cast<std::size_t>(b)].key_bone : -1; };
    const auto body = [&](std::int32_t b) {
        const std::int32_t k = key(b);
        return k == kKeyRoot || k == kKeySpineLow || k == kKeyWaist;
    };
    std::int32_t h = -1;
    for (std::size_t b = 0; b < model.bones.size() && h < 0; ++b)
        if (model.bones[b].key_bone == kKeyHead) h = static_cast<std::int32_t>(b);
    if (h < 0) return false;
    const std::int32_t n = parents[static_cast<std::size_t>(h)];
    if (n < 0 || body(n)) return false;
    // The bone the neck hangs from: the body when it is a root itself (no parent) or one of the body's key bones.
    const std::int32_t below = parents[static_cast<std::size_t>(n)];
    if (below < 0 || body(below) || parents[static_cast<std::size_t>(below)] < 0) return false;
    neck = n;
    head = h;
    return true;
}

void m2_creature_compose(const CharacterModel& model, std::span<BonePose> local, std::uint32_t global_ms,
                         const glm::mat3* view, std::vector<glm::mat4>& world) {
    // A global sequence's channels over the clip's: the clip's own translation is taken back out of its pose
    // (T = pivot + t - R(S pivot)), and the pose made again with the loop's values.
    for (const LiveBone& live : model.live_bones) {
        if (live.bone >= local.size()) continue;
        if (live.translation.values.empty() && live.rotation.values.empty() && live.scale.values.empty()) continue;
        BonePose& p = local[live.bone];
        glm::vec3 t = p.translation - live.pivot + p.rotation * (p.scale * live.pivot);
        if (!live.translation.values.empty()) t = loop_value(live.translation, global_ms);
        if (!live.rotation.values.empty()) p.rotation = loop_value(live.rotation, global_ms);
        if (!live.scale.values.empty()) p.scale = loop_value(live.scale, global_ms);
        p.translation = live.pivot + t - p.rotation * (p.scale * live.pivot);
    }
    // Composed parents first, a billboard turned once its parent is placed, so its children follow it (m2_pose).
    world.assign(model.parents.size(), glm::mat4(1.0f));
    for (const std::uint32_t b : model.order) {
        if (b >= world.size()) continue;
        const glm::mat4 m = b < local.size() ? pose_matrix(local[b]) : glm::mat4(1.0f);
        const std::int32_t parent = model.parents[b];
        glm::mat4 w = parent < 0 ? m : world[static_cast<std::size_t>(parent)] * m;
        if (view && b < local.size()) {
            const auto it = std::lower_bound(model.live_bones.begin(), model.live_bones.end(), b,
                                             [](const LiveBone& l, std::uint32_t bone) { return l.bone < bone; });
            if (it != model.live_bones.end() && it->bone == b && it->billboard)
                w = m2_billboarded(w, glm::mat3_cast(local[b].rotation), it->billboard, it->pivot, *view);
        }
        world[b] = w;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// eq_race_model_overrides.txt

namespace {

std::optional<AnimationChoice> parse_one_animation_choice(std::string_view value, std::string* why) {
    auto fail = [&](const char* what) -> std::optional<AnimationChoice> {
        if (why) *why = what;
        return std::nullopt;
    };
    const std::string_view v = trim(value);
    AnimationChoice c;
    const auto space = v.find_first_of(" \t");
    c.name = std::string(v.substr(0, space));
    if (c.name.empty()) return fail("an animation's name or id");
    if (std::all_of(c.name.begin(), c.name.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) {
        std::uint32_t id = 0;
        const auto [end, ec] = std::from_chars(c.name.data(), c.name.data() + c.name.size(), id);
        if (ec != std::errc{} || end != c.name.data() + c.name.size()) return fail("an animation id past 32 bits");
        c.id = id;
    }
    if (space != std::string_view::npos) {
        const std::string_view rest = trim(v.substr(space));
        const auto variation = override_number(rest);
        if (rest == "0") c.variation = 0;
        else if (variation && *variation <= 65535) c.variation = static_cast<std::uint16_t>(*variation);
        else return fail("an animation's name or id and its variation (0 to 65535)");
    }
    return c;
}

} // namespace

std::optional<AnimationChoice> parse_animation_choice(std::string_view value, std::string* why) {
    // "<name or id> [variation]", or a list of them: "0, 12345, Stand 2".
    std::optional<AnimationChoice> first;
    while (true) {
        const auto comma = value.find(',');
        auto c = parse_one_animation_choice(value.substr(0, comma), why);
        if (!c) return std::nullopt;
        if (!first) first = std::move(*c);
        else first->then.push_back(std::move(*c));
        if (comma == std::string_view::npos) break;
        value.remove_prefix(comma + 1);
    }
    return first;
}

std::map<std::string, AnimationChoice, std::less<>> parse_eq_animation_mappings(std::string_view text,
                                                                                 std::vector<std::string>* problems) {
    std::map<std::string, AnimationChoice, std::less<>> out;
    auto problem = [&](std::size_t line, const std::string& why) {
        if (problems) problems->push_back("line " + std::to_string(line) + ": " + why);
    };
    bool in_block = false;
    std::size_t number = 0;
    while (!text.empty()) {
        const auto nl = text.find('\n');
        std::string_view line = text.substr(0, nl);
        text.remove_prefix(nl == std::string_view::npos ? text.size() : nl + 1);
        ++number;
        if (const auto hash = line.find('#'); hash != std::string_view::npos) line = line.substr(0, hash);
        line = trim(line);
        if (line.empty()) continue;
        if (line.front() == '[') {
            in_block = lower(line) == "[m2 animation mapping]";
            if (!in_block) problem(number, std::string(line) + " is not a block of this file ([m2 animation mapping])");
            continue;
        }
        if (!in_block) {
            problem(number, "a line before the [m2 animation mapping] header");
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) {
            problem(number, "not tag = animation");
            continue;
        }
        const std::string key(trim(line.substr(0, eq)));
        const std::string tag = animation_tag(key);
        if (tag.empty()) {
            problem(number, key + " is not an EQ animation tag (STND, CRMP, NRUN ...) or classic code");
            continue;
        }
        std::string why;
        if (auto c = parse_animation_choice(line.substr(eq + 1), &why)) out.insert_or_assign(tag, std::move(*c));
        else problem(number, key + ": " + why);
    }
    return out;
}

std::string write_eq_animation_mappings(const AnimationTable& animations) {
    std::string out =
        "# eq_race_model_mappings.txt: which M2 animation (an AnimationData id) each of EQ's animations plays, for\n"
        "# every creature of the pack; written by m2races from the archive folder's AnimationData. Edit freely: a\n"
        "# tag's id (or name), and perhaps a variation after it (STND = 0 2), or a list tried left to right, the first\n"
        "# the model has playing (STND = 0, 12345). A race block's own animation keys win over these; a tag not here\n"
        "# plays its AnimationData name (docs/m2-models.md \"Animation mappings\").\n"
        "\n[m2 animation mapping]\n";
    for (const CreatureAnimation& a : kCreatureAnimations) {
        out += "# " + std::string(a.name) + "\n";
        if (const auto id = animations.id_of(a.name)) out += std::string(a.tag) + " = " + std::to_string(*id) + "\n";
        else out += "# " + std::string(a.tag) + " =        (the archive folder's AnimationData has no " +
                    std::string(a.name) + ")\n";
    }
    return out;
}

std::vector<EqRaceModelOverride> parse_eq_race_model_overrides(std::string_view text,
                                                               std::vector<std::string>* problems) {
    auto problem = [&](std::size_t line, const std::string& why) {
        if (problems) problems->push_back("line " + std::to_string(line) + ": " + why);
    };
    std::vector<EqRaceModelOverride> out;
    for (const OverrideBlock& b : parse_override_blocks(text, problems)) {
        if (b.kind != "race") {
            problem(b.line, "[" + b.kind + " " + std::to_string(b.number) + "] is not a block of this file ([race n])");
            continue;
        }
        if (b.number > 65535) {
            problem(b.line, "[race " + std::to_string(b.number) + "]: a race is 1 to 65535");
            continue;
        }
        EqRaceModelOverride o;
        o.race = static_cast<std::uint32_t>(b.number);
        // grip for every hand point, each point's own key over it whatever their order.
        std::optional<CreatureGrip> all_grips;
        std::array<std::optional<CreatureGrip>, 3> grips;
        for (const OverrideKey& k : b.keys) {
            auto bad = [&](const std::string& what) { problem(k.line, k.key + ": " + what); };
            if (k.key == "creaturedisplay") {
                if (auto v = override_number(k.value)) o.creaturedisplay = *v;
                else bad("a CreatureDisplayInfo row, 1 or more");
            } else if (k.key.starts_with("texture") && k.key.size() > 7) {
                const std::string_view digits = std::string_view(k.key).substr(7);
                std::uint32_t t = 0;
                const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), t);
                const auto v = override_number(k.value);
                if (ec != std::errc{} || end != digits.data() + digits.size() || t > 254)
                    bad("an EQ body texture is texture0 to texture254");
                else if (!v) bad("a CreatureDisplayInfo row, 1 or more");
                else o.textures[static_cast<std::uint8_t>(t)] = *v;
            } else if (k.key == "scale") {
                const auto v = override_float(k.value);
                if (v && *v > 0.0f) o.scale = *v;
                else bad("a number above 0");
            } else if (k.key == "held_scale") {
                const auto v = override_float(k.value);
                if (v && *v > 0.0f) o.held_scale = *v;
                else bad("a number above 0");
            } else if (k.key == "skin1" || k.key == "skin2" || k.key == "skin3") {
                const std::string_view v = trim(k.value);
                if (v.empty()) bad("a texture file (Creature\\Wolf\\WolfSkin.blp, fileid\\123.blp)");
                else o.skins[static_cast<std::size_t>(k.key[4] - '1')] = std::string(v);
            } else if (k.key == "grip" || k.key == "grip_right" || k.key == "grip_left" || k.key == "grip_shield") {
                const auto g = parse_grip(k.value);
                if (!g) bad("a turn, a tilt and a roll in degrees, and perhaps an offset (x y z)");
                else if (k.key == "grip") all_grips = *g;
                else grips[k.key == "grip_right" ? kGripRight : k.key == "grip_left" ? kGripLeft : kGripShield] = *g;
            } else if (k.key == "like") {
                const auto v = override_number(k.value);
                if (v && *v <= 65535) o.like = static_cast<std::uint32_t>(*v);
                else bad("an EQ race, 1 to 65535");
            } else if (k.key == "sounds") {
                const std::string v = lower(trim(k.value));
                if (v == "creature") o.creature_sounds = true;
                else if (v == "eq") o.creature_sounds = false;
                else bad("creature (its row's creature sounds) or eq (EQ's own)");
            } else if (k.key.starts_with("sound_")) {
                const auto kind = race_sound_kind(std::string_view(k.key).substr(6));
                const std::string_view v = trim(k.value);
                if (!kind) {
                    bad("not a sound kind (sound_death, sound_hit1, sound_idle1 ...: docs/m2-models.md)");
                } else if (lower(v) == "none") {
                    o.eq_sounds.erase(*kind);
                    o.sounds[*kind] = {};
                } else if (lower(v) == "eq") {
                    o.sounds.erase(*kind);
                    o.eq_sounds.insert(*kind);
                } else {
                    auto files = parse_spell_sound(v);
                    if (!files || files->empty()) {
                        bad("a sound file, a list of files and weights (a.wav 50, b.wav 50), none or eq");
                    } else {
                        o.eq_sounds.erase(*kind);
                        o.sounds[*kind] = std::move(*files);
                    }
                }
            } else if (k.key == "name") {
                o.name = k.value;
            } else if (k.key == "name_plural") {
                o.name_plural = k.value;
            } else if (const std::string tag = animation_tag(k.key); !tag.empty()) {
                std::string why;
                if (auto c = parse_animation_choice(k.value, &why)) o.animations.insert_or_assign(tag, std::move(*c));
                else bad(why);
            } else {
                problem(k.line, k.key + " is not a key of a [race n] block");
            }
        }
        for (std::size_t i = 0; i < grips.size(); ++i)
            o.grips[i] = grips[i] ? *grips[i] : all_grips.value_or(CreatureGrip{});
        if (!o.creaturedisplay && o.textures.empty() && !o.like) {
            problem(b.line, "[race " + std::to_string(o.race) + "] gives no creaturedisplay, texture<n> or like");
            continue;
        }
        out.push_back(std::move(o));
    }
    return out;
}

std::string eq_race_model_overrides_template() {
    return R"(# m2/eq_race_model_overrides.txt: EQ races drawn as creatures of the archive folder, and new races.
# Written by m2races when the pack had none; edit it freely (docs/m2-models.md "Creature models").
#
# A [race <n>] block a race. Its keys:
#   creaturedisplay = <n>       the look of CreatureDisplayInfo row n (race_visuals.txt lists them): its model,
#                               skins, geosets and scale
#   texture<t> = <n>            the look for EQ body texture t (0 to 254), in place of creaturedisplay's
#   scale = <factor>            over EQ's own size for the spawn (1 when not given)
#   held_scale = <factor>       EQ's weapons and shields in its hands this many times the size the creature's
#                               scale gives them, for a model whose hands dwarf them (1 when not given)
#   skin1, skin2, skin3 = <file>
#                               the texture file for the creature's skin 1, 2 or 3 in place of the row's (a row
#                               whose skins its own client composes, such as a newer player race's, names none)
#   sounds = creature           the row's creature sounds (its injury, death, exertion, idle and loop sounds) in
#                               place of EQ's for the race (eq, or not given: EQ's own)
#   sound_<kind> = <file> [weight], ...
#                               one EQ sound kind's files (death, hit1, attack1, idle1, loop ...: the list in
#                               docs/m2-models.md "Creature sounds"), over the creature's or EQ's; none: silent
#   <EQ animation> = <name> [v] which animation of the model (an AnimationData name or id, and which variation)
#                               plays for an EQ animation, by its tag (STND, WALK, NRUN, SLPR ...) or its classic
#                               code (P01, L01, L02, C05 ...); the defaults are docs/m2-models.md's table
#   grip_right = <turn> <tilt> <roll> [<x> <y> <z>]
#                               how an EQ weapon sits in the right hand: degrees about the hand point's up, left and
#                               forward axes (in that order, as an item's turn, tilt and roll), and moved x y z
#                               first; grip_left and grip_shield the same for the left hand and a shield, and grip
#                               all three (a point's own key wins). EQ's items are made for EQ's hands: try turns
#                               of 90 on a creature holding a weapon with /debug_m2_creature_grip, which prints
#                               the lines to put here
#
# A new race: a number RoF2's race table has no row for (10000 and up keeps clear of EQ's). The server sends it as
# an NPC's `model` (or #feature race); it borrows an EQ race's rules:
#   like = <race>               required: the EQ race whose rules it takes (size, sounds, animation choice ...)
#   name = <text>               its name, where the game's strings have none for the number
#   name_plural = <text>
# like and name are ignored for a race RoF2 has: its block changes its look alone.
#
# [race 42]                     # wolves
# creaturedisplay = 165       # a timber wolf
# texture1 = 161              # a coyote for EQ texture 1
# STDA = ReadyUnarmed
# grip = 0 90 0               # weapons turned a quarter about the hands' left axis
#
# [race 12000]                  # a new race
# like = 42
# name = Dire Panther
# name_plural = Dire Panthers
# creaturedisplay = 1234
# scale = 1.2
)";
}

// ---------------------------------------------------------------------------------------------------------------------
// The pack's races

namespace {

// The pack's m2/eq_race_model_overrides.txt, read: the blocks by race, and the models made from them as asked for.
struct RaceIndex {
    std::uint64_t generation = 0;
    std::map<std::uint32_t, EqRaceModelOverride> entries;
    std::filesystem::path folder; // the pack's m2/, for sound files of its own
    // m2/eq_race_model_mappings.txt: every creature's animation by EQ tag, under its race block's own keys.
    std::map<std::string, AnimationChoice, std::less<>> mappings;
    // A race's sounds by EQ kind (nullopt: EQ's own), made once; each sound file's bytes, read once (null: not read).
    using RaceSounds = std::array<std::optional<std::vector<SpellSoundFile>>, kRaceSoundKinds>;
    mutable std::map<std::uint32_t, std::shared_ptr<const RaceSounds>> sounds;
    mutable std::map<std::string, std::shared_ptr<const std::vector<std::byte>>> sound_files;

    mutable std::mutex mutex;
    mutable std::shared_ptr<const CreatureDbcTables> tables;
    // (race, CreatureDisplayInfo row, EQ model code, the model's own code) -> its model, or null with why when it could
    // not be made (logged once). The model's code (creature_code) names every key of the block that changes the model
    // made, so a change tried (/debug_m2_creature_change's scale, skins or held=) is made anew, not taken from here.
    struct Made {
        std::shared_ptr<const CharacterModel> model;
        std::string why;
    };
    mutable std::map<std::tuple<std::uint32_t, std::int32_t, std::string, std::string>, Made, std::less<>> models;
};

std::mutex race_index_mutex;
PackKept<const RaceIndex> race_index_kept;

std::shared_ptr<const RaceIndex> race_index() {
    const std::uint64_t generation = texture_overrides().generation();
    std::lock_guard lock(race_index_mutex);
    if (auto kept = race_index_kept.find(generation)) return kept;
    auto index = std::make_shared<RaceIndex>();
    index->generation = generation;
    const std::filesystem::path pack = texture_overrides().folder();
    std::error_code ec;
    if (!pack.empty()) {
        for (std::filesystem::directory_iterator it(pack, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_directory(ec) || lower(path_utf8(it->path().filename())) != "m2") continue;
            for (std::filesystem::directory_iterator f(it->path(), ec); !ec && f != end; f.increment(ec)) {
                if (lower(path_utf8(f->path().filename())) != "eq_race_model_mappings.txt") continue;
                if (const auto bytes = read_file(f->path())) {
                    std::vector<std::string> problems;
                    const std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
                    index->mappings = parse_eq_animation_mappings(text, &problems);
                    for (const std::string& p : problems) log::warn("m2/eq_race_model_mappings.txt: {}", p);
                    log::info("m2/: {} animations in eq_race_model_mappings.txt", index->mappings.size());
                } else {
                    log::warn("m2/eq_race_model_mappings.txt cannot be read");
                }
                break;
            }
            for (std::filesystem::directory_iterator f(it->path(), ec); !ec && f != end; f.increment(ec)) {
                if (lower(path_utf8(f->path().filename())) != "eq_race_model_overrides.txt") continue;
                const auto bytes = read_file(f->path());
                if (!bytes) {
                    log::warn("m2/eq_race_model_overrides.txt cannot be read");
                    break;
                }
                index->folder = it->path();
                std::vector<std::string> problems;
                const std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
                for (EqRaceModelOverride& o : parse_eq_race_model_overrides(text, &problems))
                    index->entries[o.race] = std::move(o);
                for (const std::string& p : problems) log::warn("m2/eq_race_model_overrides.txt: {}", p);
                log::info("m2/: {} races in eq_race_model_overrides.txt", index->entries.size());
                break;
            }
            break;
        }
    }
    race_index_kept.keep(index);
    return index;
}

std::shared_ptr<const CreatureDbcTables> creature_tables(const RaceIndex& index) {
    {
        std::lock_guard lock(index.mutex);
        if (index.tables) return index.tables;
    }
    auto tables = std::make_shared<CreatureDbcTables>();
    if (const auto archives = pack_archives()) {
        std::vector<std::string> problems;
        *tables = CreatureDbcTables::read(*archives, &problems);
        for (const std::string& p : problems) log::warn("creaturedisplay: {}", p);
    } else {
        log::warn("creaturedisplay: the archive folder (the pack's m2/assets.txt) is not named or does not open");
    }
    std::lock_guard lock(index.mutex);
    if (!index.tables) index.tables = tables;
    return index.tables;
}

// Race `race`'s model of CreatureDisplayInfo row `display`, made once for the pack; null with the reason in `why_out`
// when it cannot be made.
std::shared_ptr<const CharacterModel> race_model_of(const RaceIndex& index, const EqRaceModelOverride& o,
                                                    std::int32_t display, std::string_view eq_code,
                                                    std::string* why_out = nullptr) {
    const std::string code = creature_code(display, o.scale, o.grips, o.skins, o.held_scale);
    const auto key = std::make_tuple(o.race, display, std::string(eq_code), code);
    {
        std::lock_guard lock(index.mutex);
        if (const auto it = index.models.find(key); it != index.models.end()) {
            if (why_out) *why_out = it->second.why;
            return it->second.model;
        }
    }
    // Made outside the lock: two threads may both make it, and the first one kept is used.
    std::string why;
    std::shared_ptr<const CharacterModel> made;
    try {
        const auto tables = creature_tables(index);
        const auto archives = pack_archives();
        const auto look = tables->look(display);
        if (!look) {
            why = "creaturedisplay " + std::to_string(display) + " is not a row of the archive folder's "
                  "CreatureDisplayInfo with a model";
        } else if (!archives) {
            why = "no archive folder";
        } else if (const auto m2 = archives->read(look->model); !m2) {
            why = look->model + " is not in the archive folder";
        } else if (const auto skin_bytes = first_read(*archives, m2_skin_names(look->model, *m2)); !skin_bytes) {
            why = m2_skin_names(look->model, *m2).front() + " is not in the archive folder";
        } else {
            // A model on a shared skeleton (a player race's) takes it from the archive folder too.
            auto model = read_m2(*m2, &why, [&](std::uint32_t id) { return archives->read(file_id_name(id, "skel")); });
            auto skin = model ? read_m2_skin(*skin_bytes, &why) : std::nullopt;
            if (model && skin) {
                CreatureConversion how;
                how.code = code;
                how.scale = kM2ToEqScale * look->scale * o.scale;
                how.held_scale = look->scale * o.scale * o.held_scale;
                how.geosets = look->geosets;
                how.geoset_ids = look->geoset_ids;
                // The block's skins over the row's.
                for (std::size_t i = 0; i < how.skins.size(); ++i)
                    how.skins[i] = o.skins[i].empty() ? look->skins[i] : o.skins[i];
                // The pack's mappings, then the block's own choices over them.
                how.animations = index.mappings;
                for (const auto& [tag, c] : o.animations) how.animations.insert_or_assign(tag, c);
                how.grips = o.grips;
                const std::string name = look->model;
                how.file = name;
                // A chunked model's .anim files by number: kept apart, the model being moved below.
                const std::vector<M2AnimFile> anim_files = model->anim_files;
                how.read_anim = [&](const M2Sequence& s) { return archives->read(m2_anim_name(name, anim_files, s)); };
                std::vector<std::string> notes;
                auto m = m2_creature_model(std::move(*model), *skin, tables->animations(), how, &notes);
                m.root_offset_code = std::string(eq_code);
                m.look = display;
                m.look_scale = o.scale;
                m.look_held_scale = o.held_scale;
                m.look_skins = o.skins;
                for (const std::string& n : notes) log::info("race {}: {}: {}", o.race, look->model, n);
                log::info("race {}: {} (creaturedisplay {}): {} clips", o.race, look->model, display, m.clips.size());
                made = std::make_shared<const CharacterModel>(std::move(m));
            }
        }
    } catch (const std::exception& e) {
        why = e.what();
    }
    std::lock_guard lock(index.mutex);
    const auto [slot, fresh] = index.models.try_emplace(key, RaceIndex::Made{made, made ? std::string() : why});
    if (fresh && !made) log::warn("m2/eq_race_model_overrides.txt: [race {}]: {}", o.race, why);
    if (why_out) *why_out = slot->second.why;
    return slot->second.model;
}

} // namespace

bool m2_has_race_model(std::uint32_t race) {
    const auto index = race_index();
    const auto it = index->entries.find(race);
    return it != index->entries.end() && (it->second.creaturedisplay || !it->second.textures.empty());
}

std::shared_ptr<const CharacterModel> m2_race_model(std::uint32_t race, std::uint8_t /*gender*/,
                                                    std::uint8_t texture, std::string_view eq_code) {
    const auto index = race_index();
    const auto it = index->entries.find(race);
    if (it == index->entries.end()) return nullptr;
    const EqRaceModelOverride& o = it->second;
    std::int32_t display = o.creaturedisplay;
    if (const auto t = o.textures.find(texture); t != o.textures.end()) display = t->second;
    if (!display) return nullptr;
    return race_model_of(*index, o, display, eq_code);
}

std::optional<std::vector<std::byte>> m2_race_file(std::string_view name) {
    // Any BLP of the archive folder: a race's block's skins, or a look tried with /debug_m2_creature_change.
    if (!lower(name).ends_with(".blp")) return std::nullopt;
    const auto archives = pack_archives();
    if (!archives) return std::nullopt;
    try {
        return archives->read(name);
    } catch (const std::exception& e) {
        log::warn("creature texture {}: {}", name, e.what());
        return std::nullopt;
    }
}

std::uint32_t m2_race_like(std::uint32_t race) {
    const auto index = race_index();
    const auto it = index->entries.find(race);
    return it == index->entries.end() ? 0 : it->second.like;
}

std::string m2_race_name(std::uint32_t race, bool plural) {
    const auto index = race_index();
    const auto it = index->entries.find(race);
    if (it == index->entries.end()) return {};
    return plural && !it->second.name_plural.empty() ? it->second.name_plural : it->second.name;
}

std::shared_ptr<const CharacterModel> m2_creature_look(std::int32_t display, const ActorLookTry& how,
                                                       std::uint32_t race, std::string_view eq_code, std::string* why) {
    const auto index = race_index();
    // The race's block's animation choices, if it has one; this row, scale and the skins given in place of its own.
    EqRaceModelOverride o;
    if (const auto it = index->entries.find(race); it != index->entries.end()) o = it->second;
    o.race = race;
    o.creaturedisplay = display;
    o.scale = std::isfinite(how.scale) && how.scale > 0.0f ? how.scale : 1.0f;
    o.held_scale = std::isfinite(how.held_scale) && how.held_scale > 0.0f ? how.held_scale : 1.0f;
    for (std::size_t i = 0; i < o.skins.size(); ++i)
        if (!how.skins[i].empty()) o.skins[i] = how.skins[i];
    return race_model_of(*index, o, display, eq_code, why);
}

namespace {

// Race `race`'s sounds by EQ kind: its row's creature sounds (sounds = creature), its block's sound_<kind> over them.
std::shared_ptr<const RaceIndex::RaceSounds> race_sounds(const RaceIndex& index, std::uint32_t race) {
    {
        std::lock_guard lock(index.mutex);
        if (auto it = index.sounds.find(race); it != index.sounds.end()) return it->second;
    }
    auto out = std::make_shared<RaceIndex::RaceSounds>();
    if (const auto it = index.entries.find(race); it != index.entries.end()) {
        const EqRaceModelOverride& o = it->second;
        std::optional<CreatureSounds> sounds;
        if (o.creature_sounds) {
            const std::int32_t display =
                o.creaturedisplay ? o.creaturedisplay : o.textures.empty() ? 0 : o.textures.begin()->second;
            const auto tables = creature_tables(index);
            const auto look = display ? tables->look(display) : std::nullopt;
            sounds = look ? tables->sounds(look->sound_data) : std::nullopt;
            if (!sounds)
                log::warn("[race {}]: sounds = creature, but CreatureDisplayInfo {} has no creature sounds in the "
                          "archive folder: EQ's play", race, display);
        }
        *out = race_sound_table(o, sounds);
    }
    std::lock_guard lock(index.mutex);
    return index.sounds.emplace(race, std::move(out)).first->second;
}

// A sound file's bytes, read once for the pack: the archive folder (or install), else a file of that name in m2/.
std::shared_ptr<const std::vector<std::byte>> race_sound_file(const RaceIndex& index, const std::string& name) {
    const std::string key = lower(name);
    {
        std::lock_guard lock(index.mutex);
        if (auto it = index.sound_files.find(key); it != index.sound_files.end()) return it->second;
    }
    std::optional<std::vector<std::byte>> bytes;
    try {
        if (const auto archives = pack_archives()) bytes = archives->read(name);
    } catch (const std::exception& e) {
        log::warn("creature sound {}: {}", name, e.what());
    }
    if (!bytes && !index.folder.empty()) {
        const auto slash = name.find_last_of("\\/");
        const std::string base = slash == std::string::npos ? name : name.substr(slash + 1);
        bytes = read_file(index.folder / std::filesystem::path{std::u8string(base.begin(), base.end())});
    }
    std::shared_ptr<const std::vector<std::byte>> out;
    if (bytes) out = std::make_shared<const std::vector<std::byte>>(std::move(*bytes));
    else log::warn("creature sound {}: not in the archive folder or m2/", name);
    std::lock_guard lock(index.mutex);
    return index.sound_files.emplace(key, std::move(out)).first->second;
}

} // namespace

std::uint64_t m2_race_sound_kinds(std::uint32_t race) {
    const auto index = race_index();
    if (!index->entries.count(race)) return 0;
    const auto sounds = race_sounds(*index, race);
    std::uint64_t kinds = 0;
    for (std::size_t k = 0; k < kRaceSoundKinds; ++k)
        if ((*sounds)[k]) kinds |= std::uint64_t{1} << k;
    return kinds;
}

std::optional<ActorSound> m2_race_sound(std::uint32_t race, std::uint8_t kind, std::uint32_t roll) {
    if (kind >= kRaceSoundKinds) return std::nullopt;
    const auto index = race_index();
    const auto sounds = race_sounds(*index, race);
    const auto& files = (*sounds)[kind];
    if (!files) return std::nullopt;
    const SpellSoundFile* f = pick_spell_sound(*files, roll);
    if (!f) return std::nullopt; // none: silent
    auto data = race_sound_file(*index, f->file);
    if (!data) return std::nullopt;
    return ActorSound{f->file, std::move(data)};
}

namespace {

// Look `look`'s creature sounds by EQ kind, or nothing when its row has none.
std::optional<std::array<std::vector<SpellSoundFile>, kRaceSoundKinds>> look_sounds(const RaceIndex& index,
                                                                                    std::int32_t look) {
    const auto tables = creature_tables(index);
    const auto row = tables->look(look);
    const auto sounds = row ? tables->sounds(row->sound_data) : std::nullopt;
    if (!sounds) return std::nullopt;
    return eq_kind_sounds(*sounds);
}

} // namespace

std::array<std::vector<std::string>, kRaceSoundKinds> m2_look_sound_files(std::int32_t look) {
    std::array<std::vector<std::string>, kRaceSoundKinds> out;
    const auto index = race_index();
    if (const auto kinds = look_sounds(*index, look))
        for (std::size_t k = 0; k < kRaceSoundKinds; ++k)
            for (const SpellSoundFile& f : (*kinds)[k]) out[k].push_back(f.file);
    return out;
}

std::optional<ActorSound> m2_look_sound(std::int32_t look, std::uint8_t kind, std::uint32_t roll) {
    if (kind >= kRaceSoundKinds) return std::nullopt;
    const auto index = race_index();
    const auto kinds = look_sounds(*index, look);
    if (!kinds) return std::nullopt;
    const SpellSoundFile* f = pick_spell_sound((*kinds)[kind], roll);
    if (!f) return std::nullopt;
    auto data = race_sound_file(*index, f->file);
    if (!data) return std::nullopt;
    return ActorSound{f->file, std::move(data)};
}

bool register_m2_creatures() {
    static const bool registered = register_actor_model_source(
        ActorModelSource{m2_has_race_model, m2_race_model, m2_race_file, m2_race_like, m2_race_name, m2_creature_look,
                         m2_race_sound_kinds, m2_race_sound, m2_look_sound_files, m2_look_sound});
    return registered;
}

} // namespace hailstone::assets
