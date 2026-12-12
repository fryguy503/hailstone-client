#include "assets/m2/m2_spells.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <functional>
#include <set>
#include <utility>

#include <glm/gtc/constants.hpp>

#include "assets/file_ids.h"
#include "assets/m2/m2.h"
#include "assets/m2/override_text.h"
#include "assets/mpq/mpq_archive_set.h"

namespace hailstone::assets {

namespace {

constexpr std::array<std::string_view, kSpellKitCount> kKitNames = {
    "precast", "cast", "impact", "casterimpact", "targetimpact", "state", "channel", "missile"};
// eqspell_overrides.txt's stages, in SpellOverride::stages' order: named apart from the look's kits, whose keys share
// the file.
constexpr std::array<const char*, kSpellStageCount> kStageNames = {"casting", "landing", "flight", "lasting"};
constexpr std::array<std::string_view, kSpellPointCount> kPointNames = {
    "head",       "chest",       "base",     "lefthand", "righthand", "breath",
    "leftweapon", "rightweapon", "special1", "special2", "special3",  "world"};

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

// A number as m2spells writes it: at most 3 decimals, no trailing zeros.
std::string number_text(float f) {
    const double r = std::round(static_cast<double>(f) * 1000.0) / 1000.0;
    std::string s = std::format("{:.3f}", r == 0.0 ? 0.0 : r);
    while (s.back() == '0') s.pop_back();
    if (s.back() == '.') s.pop_back();
    return s;
}

// The models' order: the points' in SpellPoint order, then the extra ones by number.
void sort_models(std::vector<SpellModel>& models) {
    std::stable_sort(models.begin(), models.end(), [](const SpellModel& a, const SpellModel& b) {
        if ((a.attach < 0) != (b.attach < 0)) return a.attach < 0;
        if (a.attach < 0) return a.point < b.point;
        return a.attach < b.attach;
    });
}

// The model of `kit` at `point` (attach -1) or extra model `attach`, added when there is none.
SpellModel& model_slot(SpellKitLook& kit, SpellPoint point, std::int32_t attach) {
    for (SpellModel& m : kit.models)
        if (m.attach == attach && (attach >= 0 || m.point == point)) return m;
    SpellModel m;
    m.point = point;
    m.attach = attach;
    kit.models.push_back(std::move(m));
    return kit.models.back();
}

// A stage key as it was named before (cast_, impact_, missile_, state_, then a stage's field): the stage and the
// field, to say what it is now. missile_m2model and missile_scale are the look's own keys now, so not these.
std::optional<std::pair<std::size_t, std::string>> old_stage_key(const std::string& key) {
    static constexpr std::array<const char*, kSpellStageCount> kOld = {"cast_", "impact_", "missile_", "state_"};
    static constexpr std::array<std::string_view, 10> kFields = {"m2model", "spell_visual", "spelldbc", "scale",
                                                                 "seconds", "keepeq",       "sequence", "offset",
                                                                 "turn",    "pitch"};
    for (std::size_t i = 0; i < kSpellStageCount; ++i) {
        const std::string_view prefix = kOld[i];
        if (!key.starts_with(prefix)) continue;
        const std::string field = key.substr(prefix.size());
        if (std::find(kFields.begin(), kFields.end(), field) != kFields.end()) return std::pair{i, field};
    }
    return std::nullopt;
}

// One of spell_visuals.txt's keys applied to `look`: nullopt when it took, else why not, with `unknown` set for a key
// that names no kit, point or field.
std::optional<std::string> apply_look_key(SpellVisualLook& look, const std::string& key, const std::string& value,
                                          bool& unknown) {
    unknown = false;
    const auto under = key.find('_');
    const auto kit = under == std::string::npos ? std::nullopt : spell_kit_of(key.substr(0, under));
    if (!kit) {
        unknown = true;
        return "unknown";
    }
    SpellKitLook& kl = look.kit(*kit);
    const std::string rest = key.substr(under + 1);
    if (rest == "sound") {
        const auto sound = parse_spell_sound(value);
        if (!sound) return "a weight is not a whole number above 0";
        kl.sound = *sound;
        return std::nullopt;
    }
    // The missile's own: missile_m2model, missile_scale.
    std::string place, field;
    if (*kit == SpellKit::Missile) {
        field = rest;
    } else {
        const auto last = rest.rfind('_');
        if (last == std::string::npos) {
            unknown = true;
            return "unknown";
        }
        place = rest.substr(0, last);
        field = rest.substr(last + 1);
    }
    SpellPoint point = SpellPoint::Base;
    std::int32_t attach = -1;
    if (place.starts_with("attach") && place.size() > 6) {
        const auto n = override_number(place.substr(6));
        if (place.substr(6) == "0") attach = 0;
        else if (n) attach = *n;
        else {
            unknown = true;
            return "unknown";
        }
    } else if (!place.empty()) {
        const auto p = spell_point_of(place);
        if (!p) {
            unknown = true;
            return "unknown";
        }
        point = *p;
    }
    const bool extra = attach >= 0;
    if (field == "m2model") {
        if (value.empty()) return "no model (a name, or none)";
        model_slot(kl, point, attach).m2model = value;
    } else if (field == "scale") {
        const auto v = override_float(value);
        if (!v || *v <= 0.0f) return "not a positive number";
        model_slot(kl, point, attach).scale = *v;
    } else if (extra && field == "point") {
        const auto p = spell_point_of(value);
        if (!p) return "not head, chest, base, lefthand, righthand, breath, leftweapon, rightweapon, special1-3 or "
                       "world";
        model_slot(kl, point, attach).point = *p;
    } else if (extra && field == "offset") {
        const auto v = override_vec3(value);
        if (!v) return "not three numbers (x y z)";
        model_slot(kl, point, attach).offset = *v;
    } else if (extra && field == "turn") {
        const auto v = override_float(value);
        if (!v) return "not a number";
        model_slot(kl, point, attach).turn = *v;
    } else if (field == "pitch") {
        const auto v = override_float(value);
        if (!v) return "not a number";
        model_slot(kl, point, attach).pitch = *v;
    } else {
        unknown = true;
        return "unknown";
    }
    return std::nullopt;
}

// Drops the models named none, and those whose keys name no m2model (each named in `unnamed`: "cast head",
// "precast attach0"), and puts the rest in order.
void finish_look(SpellVisualLook& look, std::vector<std::string>* unnamed) {
    for (std::size_t i = 0; i < look.kits.size(); ++i) {
        auto& models = look.kits[i].models;
        for (auto it = models.begin(); it != models.end();) {
            if (lower(it->m2model) == "none") {
                it = models.erase(it);
                continue;
            }
            if (!it->m2model.empty()) {
                ++it;
                continue;
            }
            if (unnamed)
                unnamed->push_back(std::string(kKitNames[i]) + " " +
                                   (it->attach >= 0 ? "attach" + std::to_string(it->attach)
                                                    : std::string(kPointNames[static_cast<std::size_t>(it->point)])));
            it = models.erase(it);
        }
        sort_models(models);
    }
}

} // namespace

std::string_view spell_kit_name(SpellKit kit) { return kKitNames[static_cast<std::size_t>(kit)]; }
std::string_view spell_point_name(SpellPoint point) { return kPointNames[static_cast<std::size_t>(point)]; }

std::optional<SpellKit> spell_kit_of(std::string_view name) {
    const std::string n = lower(name);
    for (std::size_t i = 0; i < kKitNames.size(); ++i)
        if (kKitNames[i] == n) return static_cast<SpellKit>(i);
    return std::nullopt;
}

std::optional<SpellPoint> spell_point_of(std::string_view name) {
    const std::string n = lower(name);
    for (std::size_t i = 0; i < kPointNames.size(); ++i)
        if (kPointNames[i] == n) return static_cast<SpellPoint>(i);
    return std::nullopt;
}

std::optional<SpellPoint> spell_point_of_attachment(std::int32_t attachment) {
    switch (attachment) {
    case 20: return SpellPoint::Head;
    case 34: return SpellPoint::Chest;
    case 19: return SpellPoint::Base;
    case 21: return SpellPoint::LeftHand;
    case 22: return SpellPoint::RightHand;
    case 17: return SpellPoint::Breath;
    case 23: return SpellPoint::Special1;
    case 24: return SpellPoint::Special2;
    case 25: return SpellPoint::Special3;
    default: return std::nullopt;
    }
}

bool SpellVisualLook::empty() const {
    return std::all_of(kits.begin(), kits.end(), [](const SpellKitLook& k) { return k.empty(); });
}

std::optional<std::vector<SpellSoundFile>> parse_spell_sound(std::string_view value) {
    std::vector<SpellSoundFile> out;
    while (!value.empty()) {
        const auto comma = value.find(',');
        std::string_view part = trim(value.substr(0, comma));
        value = comma == std::string_view::npos ? std::string_view{} : value.substr(comma + 1);
        if (part.empty()) continue;
        SpellSoundFile f;
        // "name weight": the last word a whole number is the weight; a name may hold spaces.
        if (const auto space = part.find_last_of(" \t"); space != std::string_view::npos) {
            const std::string_view last = part.substr(space + 1);
            if (!last.empty() && last.find_first_not_of("0123456789") == std::string_view::npos) {
                const auto w = override_number(last);
                if (!w) return std::nullopt;
                f.weight = *w;
                part = trim(part.substr(0, space));
            }
        }
        f.file = std::string(part);
        out.push_back(std::move(f));
    }
    return out;
}

const SpellSoundFile* pick_spell_sound(const std::vector<SpellSoundFile>& files, std::uint32_t roll) {
    std::uint64_t total = 0;
    for (const SpellSoundFile& f : files) total += static_cast<std::uint64_t>(std::max(f.weight, 1));
    if (total == 0) return nullptr;
    std::uint64_t at = roll % total;
    for (const SpellSoundFile& f : files) {
        const auto w = static_cast<std::uint64_t>(std::max(f.weight, 1));
        if (at < w) return &f;
        at -= w;
    }
    return &files.back();
}

std::map<std::int32_t, SpellVisualLook> parse_spell_visuals(std::string_view text, std::vector<std::string>* problems) {
    std::map<std::int32_t, SpellVisualLook> out;
    auto problem = [&](std::size_t line, const std::string& why) {
        if (problems) problems->push_back("line " + std::to_string(line) + ": " + why);
    };
    for (const OverrideBlock& block : parse_override_blocks(text, problems)) {
        const std::string name = "[" + block.kind + " " + std::to_string(block.number) + "]";
        if (block.kind != "spell_visual") {
            problem(block.line, name + " is not a [spell_visual <n>] block; skipped");
            continue;
        }
        SpellVisualLook look;
        bool ok = true;
        for (const OverrideKey& k : block.keys) {
            bool unknown = false;
            const auto why = apply_look_key(look, k.key, k.value, unknown);
            if (!why) continue;
            if (unknown) {
                problem(k.line, name + ": unknown key " + k.key + "; skipped");
                continue;
            }
            problem(k.line, name + " " + k.key + ": " + *why + "; the block is left out");
            ok = false;
        }
        if (!ok) continue;
        std::vector<std::string> unnamed;
        finish_look(look, &unnamed);
        for (const std::string& slot : unnamed)
            problem(block.line, name + " " + slot + ": its keys name no m2model; skipped");
        out[block.number] = std::move(look);
    }
    return out;
}

SpellVisualLook apply_spell_look_keys(SpellVisualLook look, const std::vector<SpellLookKey>& keys,
                                      std::vector<std::string>* problems) {
    for (const SpellLookKey& k : keys) {
        bool unknown = false;
        if (const auto why = apply_look_key(look, k.key, k.value, unknown); why && problems)
            problems->push_back("line " + std::to_string(k.line) + ": " + k.key + ": " + *why);
    }
    std::vector<std::string> unnamed;
    finish_look(look, &unnamed);
    if (problems)
        for (const std::string& slot : unnamed)
            problems->push_back(slot + ": the look has no such model, and the keys name no m2model; skipped");
    return look;
}

SpellOverrides parse_eqspell_overrides(std::string_view text, std::vector<std::string>* problems) {
    SpellOverrides out;
    auto problem = [&](std::size_t line, const std::string& why) {
        if (problems) problems->push_back("line " + std::to_string(line) + ": " + why);
    };
    for (const OverrideBlock& block : parse_override_blocks(text, problems)) {
        const std::string name = "[" + block.kind + " " + std::to_string(block.number) + "]";
        if (block.kind != "spell" && block.kind != "effect") {
            problem(block.line, name + " is not a [spell <n>] or [effect <n>] block; skipped");
            continue;
        }
        SpellOverride o;
        SpellStageSource whole = SpellStageSource::NotGiven;
        std::int32_t whole_number = 0;
        std::array<bool, kSpellStageCount> modified{};
        bool ok = true;
        for (const OverrideKey& k : block.keys) {
            const auto bad = [&](const std::string& why) {
                problem(k.line, name + " " + k.key + ": " + why + "; the block is left out");
                ok = false;
            };
            if (k.key == "spell_visual" || k.key == "spelldbc") {
                const auto v = override_number(k.value);
                if (!v) bad("not a whole number above 0");
                else if (whole != SpellStageSource::NotGiven) bad("give spell_visual or spelldbc, not both");
                else {
                    whole = k.key == "spelldbc" ? SpellStageSource::SpellDbc : SpellStageSource::SpellVisual;
                    whole_number = *v;
                }
                continue;
            }
            std::size_t stage = kSpellStageCount;
            std::string field;
            for (std::size_t i = 0; i < kSpellStageCount; ++i) {
                const std::string prefix = std::string(kStageNames[i]) + "_";
                if (k.key.starts_with(prefix)) stage = i, field = k.key.substr(prefix.size());
            }
            if (stage >= kSpellStageCount) {
                // The look's own key (spell_visuals.txt's), over the look the block's stages play: checked on a
                // look of its own here, applied when a stage starts.
                SpellVisualLook scratch;
                bool unknown = false;
                const auto why = apply_look_key(scratch, k.key, k.value, unknown);
                if (!why) {
                    o.look_keys.push_back({k.key, k.value, k.line});
                } else if (!unknown) {
                    bad(*why);
                } else if (const auto old = old_stage_key(k.key)) {
                    problem(k.line, name + ": " + k.key + " is a key of before; the " + kStageNames[old->first] +
                                        " stage's keys are " + kStageNames[old->first] + "_ now (" +
                                        std::string(kStageNames[old->first]) + "_" + old->second + "); skipped");
                } else {
                    problem(k.line, name + ": unknown key " + k.key + "; skipped");
                }
                continue;
            }
            SpellStageOverride& s = o.stages[stage];
            const auto set_source = [&](SpellStageSource src) {
                if (s.source != SpellStageSource::NotGiven) {
                    bad("the stage already has one of _m2model, _spell_visual or _spelldbc");
                    return false;
                }
                s.source = src;
                return true;
            };
            if (field == "m2model") {
                if (k.value.empty()) bad("no model (a name, or none)");
                else if (lower(k.value) == "none") set_source(SpellStageSource::None);
                else if (set_source(SpellStageSource::M2Model)) s.m2model = k.value;
            } else if (field == "spell_visual" || field == "spelldbc") {
                const auto v = override_number(k.value);
                if (!v) bad("not a whole number above 0");
                else if (set_source(field == "spelldbc" ? SpellStageSource::SpellDbc : SpellStageSource::SpellVisual))
                    s.number = *v;
            } else if (field == "scale") {
                const auto v = override_float(k.value);
                if (!v || *v <= 0.0f) bad("not a positive number");
                else s.scale = *v, modified[stage] = true;
            } else if (field == "seconds") {
                const auto v = override_float(k.value);
                if (!v || *v < 0.0f) bad("not a number of 0 or more");
                else s.seconds = *v, modified[stage] = true;
            } else if (field == "keepeq") {
                const auto v = override_yes_no(k.value);
                if (!v) bad("not yes or no");
                else s.keepeq = *v, modified[stage] = true;
            } else if (field == "sequence") {
                const std::string_view v = trim(k.value);
                const auto n = override_number(v);
                if (v == "0") s.sequence = 0, modified[stage] = true;
                else if (!n) bad("not a whole number of 0 or more");
                else s.sequence = static_cast<std::uint32_t>(*n), modified[stage] = true;
            } else if (field == "offset") {
                const auto v = override_vec3(k.value);
                if (!v) bad("not three numbers (x y z)");
                else s.offset = *v, modified[stage] = true;
            } else if (field == "turn") {
                const auto v = override_float(k.value);
                if (!v) bad("not a number");
                else s.turn = *v, modified[stage] = true;
            } else if (field == "pitch") {
                const auto v = override_float(k.value);
                if (!v) bad("not a number");
                else s.pitch = *v, modified[stage] = true;
            } else {
                problem(k.line, name + ": unknown key " + k.key + "; skipped");
            }
        }
        if (!ok) continue;
        for (std::size_t i = 0; i < kSpellStageCount; ++i) {
            SpellStageOverride& s = o.stages[i];
            if (s.source == SpellStageSource::NotGiven && whole != SpellStageSource::NotGiven) {
                s.source = whole;
                s.number = whole_number;
            }
            if (s.source == SpellStageSource::NotGiven && modified[i])
                problem(block.line, name + " " + kStageNames[i] +
                                        ": its keys name nothing to play (_m2model, _spell_visual or _spelldbc); "
                                        "they do nothing");
        }
        if (!o.look_keys.empty() &&
            std::none_of(o.stages.begin(), o.stages.end(), [](const SpellStageOverride& s) {
                return s.source == SpellStageSource::SpellVisual || s.source == SpellStageSource::SpellDbc;
            }))
            problem(block.line, name + ": its look's keys apply to no look (spell_visual, spelldbc, or a stage's "
                                       "_spell_visual or _spelldbc); they do nothing");
        (block.kind == "spell" ? out.spells : out.effects)[block.number] = std::move(o);
    }
    return out;
}

SpellDbcTables SpellDbcTables::read(const MpqArchiveSet& archives, bool spells, std::vector<std::string>* problems,
                                    const std::filesystem::path& definitions) {
    SpellDbcTables t;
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
    if (spells) t.spells_ = table("DBFilesClient\\Spell.dbc");
    t.visuals_ = table("DBFilesClient\\SpellVisual.dbc");
    t.kits_ = table("DBFilesClient\\SpellVisualKit.dbc");
    t.effect_names_ = table("DBFilesClient\\SpellVisualEffectName.dbc");
    t.attaches_ = table("DBFilesClient\\SpellVisualKitModelAttach.dbc");
    t.sounds_ = table("DBFilesClient\\SoundEntries.dbc");
    if (t.attaches_)
        for (std::uint32_t r = 0; r < t.attaches_->rows(); ++r)
            t.attaches_by_kit_.emplace(t.attaches_->i32(r, 1), r); // m_parentSpellVisualKitID
    problems = all;
    if (t.visuals_) {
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
    t.visuals2_ = db2("SpellVisual");
    t.events2_ = db2("SpellVisualEvent");
    t.effect_names2_ = db2("SpellVisualEffectName");
    t.attaches2_ = db2("SpellVisualKitModelAttach");
    t.missiles2_ = db2("SpellVisualMissile");
    if (spells) {
        t.names2_ = db2("SpellName");
        t.spell_visuals2_ = db2("SpellXSpellVisual");
    }
    if (t.visuals2_ && t.effect_names2_) {
        if (t.attaches2_) t.attaches2_->index_by(t.attaches2_->column("ParentSpellVisualKitID"));
        if (t.events2_) t.events2_->index_by(t.events2_->column("SpellVisualID"));
        if (t.missiles2_) t.missiles2_->index_by(t.missiles2_->column("SpellVisualMissileSetID"));
        if (t.spell_visuals2_) t.spell_visuals2_->index_by(t.spell_visuals2_->column("SpellID"));
        if (problems) problems->insert(problems->end(), db2_problems.begin(), db2_problems.end());
        return t;
    }
    t.visuals2_.reset();
    if (problems) {
        problems->insert(problems->end(), dbc_problems.begin(), dbc_problems.end());
        problems->insert(problems->end(), db2_problems.begin(), db2_problems.end());
    }
    return t;
}

std::string SpellDbcTables::model_name_db2(std::uint32_t effect_name, float* scale) const {
    const auto row = effect_names2_->row_of(effect_name);
    if (!row) return {};
    const std::uint32_t file = effect_names2_->u32(*row, effect_names2_->column("ModelFileDataID"));
    if (file == 0) return {};
    if (scale) {
        const float s = effect_names2_->f32(*row, effect_names2_->column("Scale"));
        *scale = std::isfinite(s) && s > 0.0f ? s : 1.0f;
    }
    return file_id_name(file, "m2");
}

SpellKitLook SpellDbcTables::kit_db2(std::int32_t id) const {
    SpellKitLook out;
    if (!attaches2_ || id <= 0) return out;
    const Db2NamedTable& a = *attaches2_;
    std::int32_t next = 0;
    for (const std::uint32_t r : a.rows_with(a.column("ParentSpellVisualKitID"), static_cast<std::uint32_t>(id))) {
        SpellModel m;
        m.m2model = model_name_db2(a.u32(r, a.column("SpellVisualEffectNameID")), &m.scale);
        if (m.m2model.empty()) continue;
        const std::int32_t attachment = a.i32(r, a.column("AttachmentID"));
        if (const auto p = spell_point_of_attachment(attachment)) m.point = *p;
        else m.note = "attachment " + std::to_string(attachment) + ": no EQ point, at the feet";
        for (std::uint32_t i = 0; i < 3; ++i) {
            const float v = a.f32(r, a.column("Offset"), i);
            m.offset[static_cast<int>(i)] = std::isfinite(v) ? v : 0.0f;
        }
        const float yaw = a.f32(r, a.column("Yaw"));
        m.turn = std::isfinite(yaw) ? yaw * 180.0f / glm::pi<float>() : 0.0f;
        const float pitch = a.f32(r, a.column("Pitch")), roll = a.f32(r, a.column("Roll"));
        if ((std::isfinite(pitch) && pitch != 0.0f) || (std::isfinite(roll) && roll != 0.0f))
            m.note += std::string(m.note.empty() ? "" : "; ") + "its pitch and roll are not used";
        const float own = a.f32(r, a.column("Scale"));
        if (std::isfinite(own) && own != 0.0f && own != 1.0f)
            m.note += std::string(m.note.empty() ? "" : "; ") + "its own scale is not used";
        m.attach = next++;
        out.models.push_back(std::move(m));
    }
    return out;
}

std::optional<SpellVisualLook> SpellDbcTables::visual_db2(std::int32_t id) const {
    const auto row = visuals2_->row_of(static_cast<std::uint32_t>(id));
    if (!row) return std::nullopt;
    SpellVisualLook look;
    look.kit(SpellKit::State) = kit_db2(visuals2_->i32(*row, visuals2_->column("StateKit")));
    // Its kits by the event they start at. The numbers were matched against the stock 3.3.5 tables' slots: of every
    // 3.3.5 spell with a look, the kits sharing a model with its retail look's kits put start event 1 (to 2) in the
    // precast slot 5,639 times, 3 (to 13) in the cast slot 8,348 times, 6 (to 13) in the impact slot 17,276 times,
    // 7 (to 8) in the state slot 4,937 times and 11 (to 12) in the channel slot 1,038 times, each far above any
    // other slot (docs/unknowns.md; tools/match_spell_events.py makes the counts). Other events (4 and 5, 8, 9 and
    // 10 ...) are not placed. A slot given twice takes the models of both.
    if (events2_) {
        const Db2NamedTable& e = *events2_;
        for (const std::uint32_t r : e.rows_with(e.column("SpellVisualID"), static_cast<std::uint32_t>(id))) {
            std::optional<SpellKit> slot;
            switch (e.u32(r, e.column("StartEvent"))) {
            case 1: slot = SpellKit::Precast; break;
            case 3: slot = SpellKit::Cast; break;
            case 6: slot = SpellKit::Impact; break;
            case 7: slot = SpellKit::State; break;
            case 11: slot = SpellKit::Channel; break;
            default: break;
            }
            if (!slot) continue;
            SpellKitLook more = kit_db2(e.i32(r, e.column("SpellVisualKitID")));
            SpellKitLook& to = look.kit(*slot);
            for (SpellModel& m : more.models) {
                m.attach = static_cast<std::int32_t>(to.models.size());
                to.models.push_back(std::move(m));
            }
        }
    }
    // The missile: the first of its set (a set's others are not chosen between: docs/unknowns.md).
    if (missiles2_)
        if (const std::uint32_t set = visuals2_->u32(*row, visuals2_->column("SpellVisualMissileSetID"))) {
            const auto& rows = missiles2_->rows_with(missiles2_->column("SpellVisualMissileSetID"), set);
            if (!rows.empty()) {
                SpellModel m;
                m.m2model = model_name_db2(missiles2_->u32(rows.front(), missiles2_->column("SpellVisualEffectNameID")),
                                           &m.scale);
                if (!m.m2model.empty()) look.kit(SpellKit::Missile).models.push_back(std::move(m));
            }
        }
    return look;
}

std::string SpellDbcTables::model_name(std::int32_t effect_name, float* scale) const {
    if (!effect_names_ || effect_name <= 0) return {};
    const auto row = effect_names_->row_of(effect_name);
    if (!row) return {};
    // SpellVisualEffectNameRec: id, name, fileName, areaEffectSize, scale, minAllowedScale, maxAllowedScale.
    if (scale) {
        const float s = effect_names_->f32(*row, 4);
        *scale = std::isfinite(s) && s > 0.0f ? s : 1.0f;
    }
    return m2_file_name(effect_names_->string(*row, 2));
}

std::vector<SpellSoundFile> sound_entry_files(const DbcTable& sound_entries, std::int32_t id) {
    std::vector<SpellSoundFile> out;
    if (id <= 0) return out;
    const auto row = sound_entries.row_of(id);
    if (!row) return out;
    // SoundEntriesRec: id, soundType, name, file[10], freq[10], directoryBase, ...
    std::string folder(sound_entries.string(*row, 23));
    if (!folder.empty() && folder.back() != '\\') folder += '\\';
    for (std::uint32_t i = 0; i < 10; ++i) {
        const std::string_view file = sound_entries.string(*row, 3 + i);
        if (file.empty()) continue;
        const std::int32_t weight = sound_entries.i32(*row, 13 + i);
        out.push_back({folder + std::string(file), weight > 0 ? weight : 1});
    }
    return out;
}

std::vector<SpellSoundFile> sound_kit_files(const Db2NamedTable& kit_entries, std::uint32_t kit) {
    std::vector<SpellSoundFile> out;
    if (kit == 0) return out;
    const Db2Column* file = kit_entries.column("FileDataID");
    const Db2Column* frequency = kit_entries.column("Frequency");
    for (const std::uint32_t r : kit_entries.rows_with(kit_entries.column("SoundKitID"), kit)) {
        const std::uint32_t id = kit_entries.u32(r, file);
        if (id == 0) continue;
        const auto weight = static_cast<std::int32_t>(kit_entries.u32(r, frequency));
        out.push_back({file_id_name(id, "ogg"), weight > 0 ? weight : 1});
    }
    return out;
}

std::vector<SpellSoundFile> SpellDbcTables::sound(std::int32_t id) const {
    return sounds_ ? sound_entry_files(*sounds_, id) : std::vector<SpellSoundFile>{};
}

SpellKitLook SpellDbcTables::kit(std::int32_t id) const {
    SpellKitLook out;
    if (!kits_ || id <= 0) return out;
    const auto row = kits_->row_of(id);
    if (!row) return out;
    // SpellVisualKitRec: id, startAnimID, animID, then the effects head, chest, base, left and right hand, breath,
    // left and right weapon, special[3], world (fields 3-14), then soundID (15).
    for (std::uint32_t p = 0; p < kSpellPointCount; ++p) {
        SpellModel m;
        m.m2model = model_name(kits_->i32(*row, 3 + p), &m.scale);
        if (m.m2model.empty()) continue;
        m.point = static_cast<SpellPoint>(p);
        out.models.push_back(std::move(m));
    }
    std::int32_t next = 0;
    const auto [first, last] = attaches_by_kit_.equal_range(id);
    for (auto it = first; it != last; ++it) {
        // SpellVisualKitModelAttachRec: id, parent kit, effect name, attachment id, offset[3], yaw, pitch, roll.
        const std::uint32_t r = it->second;
        SpellModel m;
        m.m2model = model_name(attaches_->i32(r, 2), &m.scale);
        if (m.m2model.empty()) continue;
        const std::int32_t attachment = attaches_->i32(r, 3);
        if (const auto p = spell_point_of_attachment(attachment)) m.point = *p;
        else m.note = "attachment " + std::to_string(attachment) + ": no EQ point, at the feet";
        m.offset = {attaches_->f32(r, 4), attaches_->f32(r, 5), attaches_->f32(r, 6)};
        for (int a = 0; a < 3; ++a)
            if (!std::isfinite(m.offset[a])) m.offset[a] = 0.0f;
        const float yaw = attaches_->f32(r, 7);
        m.turn = std::isfinite(yaw) ? yaw * 180.0f / glm::pi<float>() : 0.0f;
        const float pitch = attaches_->f32(r, 8), roll = attaches_->f32(r, 9);
        if ((std::isfinite(pitch) && pitch != 0.0f) || (std::isfinite(roll) && roll != 0.0f))
            m.note += std::string(m.note.empty() ? "" : "; ") + "its pitch and roll are not used";
        m.attach = next++;
        out.models.push_back(std::move(m));
    }
    out.sound = sound(kits_->i32(*row, 15));
    return out;
}

std::optional<SpellVisualLook> SpellDbcTables::visual(std::int32_t id) const {
    if (visuals2_) return visual_db2(id);
    if (!visuals_) return std::nullopt;
    const auto row = visuals_->row_of(id);
    if (!row) return std::nullopt;
    // SpellVisualRec: id, precastKit, castKit, impactKit, stateKit, stateDoneKit, channelKit, hasMissile,
    // missileModel, missilePathType, missileDestinationAttachment, missileSound, animEventSoundID, flags,
    // casterImpactKit, targetImpactKit, ...
    SpellVisualLook look;
    look.kit(SpellKit::Precast) = kit(visuals_->i32(*row, 1));
    look.kit(SpellKit::Cast) = kit(visuals_->i32(*row, 2));
    look.kit(SpellKit::Impact) = kit(visuals_->i32(*row, 3));
    look.kit(SpellKit::State) = kit(visuals_->i32(*row, 4));
    look.kit(SpellKit::Channel) = kit(visuals_->i32(*row, 6));
    look.kit(SpellKit::CasterImpact) = kit(visuals_->i32(*row, 14));
    look.kit(SpellKit::TargetImpact) = kit(visuals_->i32(*row, 15));
    SpellKitLook& missile = look.kit(SpellKit::Missile);
    SpellModel m;
    m.m2model = model_name(visuals_->i32(*row, 8), &m.scale);
    if (!m.m2model.empty()) missile.models.push_back(std::move(m));
    missile.sound = sound(visuals_->i32(*row, 11));
    return look;
}

std::int32_t SpellDbcTables::visual_of_spell(std::int32_t spelldbc) const {
    if (spell_visuals2_) {
        // Its look for no particular difficulty (0), the first such row (docs/unknowns.md).
        const Db2NamedTable& x = *spell_visuals2_;
        std::optional<std::uint32_t> chosen;
        for (const std::uint32_t r : x.rows_with(x.column("SpellID"), static_cast<std::uint32_t>(spelldbc)))
            if (!chosen || (x.u32(r, x.column("DifficultyID")) == 0 && x.u32(*chosen, x.column("DifficultyID")) != 0))
                chosen = r;
        return chosen ? x.i32(*chosen, x.column("SpellVisualID")) : 0;
    }
    if (!spells_) return 0;
    const auto row = spells_->row_of(spelldbc);
    return row ? spells_->i32(*row, 131) : 0; // SpellRec m_spellVisualID[0] (+0x20c)
}

std::set<std::int32_t> SpellDbcTables::player_spells(const MpqArchiveSet& archives,
                                                     const std::vector<std::uint32_t>& categories,
                                                     std::vector<std::string>* problems,
                                                     const std::filesystem::path& definitions) const {
    auto wanted = [&](std::uint32_t category) {
        return std::find(categories.begin(), categories.end(), category) != categories.end();
    };
    auto problem = [&](std::string what) {
        if (problems) problems->push_back(std::move(what));
    };
    std::set<std::int32_t> learned;
    std::multimap<std::int32_t, std::int32_t> triggers; // spell -> a spell it triggers
    if (spells_) {
        // SkillLineRec: id, category; SkillLineAbilityRec: id, skill line, spell. SpellRec's m_effectTriggerSpell are
        // its columns 116 to 118.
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
            if (!out) problem(std::string(name) + ": " + why);
            return out;
        };
        const auto lines = table("DBFilesClient\\SkillLine.dbc");
        const auto abilities = table("DBFilesClient\\SkillLineAbility.dbc");
        if (!lines || !abilities) return {};
        std::set<std::int32_t> line_ids;
        for (std::uint32_t r = 0; r < lines->rows(); ++r)
            if (wanted(lines->u32(r, 1))) line_ids.insert(lines->i32(r, 0));
        for (std::uint32_t r = 0; r < abilities->rows(); ++r)
            if (line_ids.count(abilities->i32(r, 1))) learned.insert(abilities->i32(r, 2));
        for (std::uint32_t r = 0; r < spells_->rows(); ++r)
            for (std::uint32_t e = 0; e < 3; ++e)
                if (const std::int32_t t = spells_->i32(r, 116 + e); t > 0) triggers.emplace(spells_->i32(r, 0), t);
    } else if (names2_) {
        auto db2 = [&](std::string_view name) {
            std::string why;
            auto out = Db2NamedTable::read(archives, name, definitions, &why);
            if (!out) problem(why);
            return out;
        };
        const auto lines = db2("SkillLine");
        const auto abilities = db2("SkillLineAbility");
        const auto effects = db2("SpellEffect");
        if (!lines || !abilities) return {};
        const Db2Column* category = lines->column("CategoryID");
        const Db2Column* line = abilities->column("SkillLine");
        const Db2Column* spell = abilities->column("Spell");
        if (!category || !line || !spell) {
            problem("SkillLine or SkillLineAbility: the definitions name no CategoryID, SkillLine or Spell for this build");
            return {};
        }
        // A retail install's category 7 also holds lines no class has: Internal (769), Mounts (777) and Companions
        // (778), as its SkillLine names them. They are left out.
        constexpr std::array<std::uint32_t, 3> kNotClassLines = {769, 777, 778};
        std::set<std::uint32_t> line_ids;
        for (std::uint32_t r = 0; r < lines->rows(); ++r)
            if (wanted(lines->u32(r, category)) &&
                std::find(kNotClassLines.begin(), kNotClassLines.end(), lines->id(r)) == kNotClassLines.end())
                line_ids.insert(lines->id(r));
        for (std::uint32_t r = 0; r < abilities->rows(); ++r)
            if (line_ids.count(abilities->u32(r, line)))
                learned.insert(static_cast<std::int32_t>(abilities->u32(r, spell)));
        // Since talents became trees (TraitDefinition), most class abilities are taught by a talent, not a skill
        // line: with class skills (7), every talent's spell too.
        if (wanted(7))
            if (const auto talents = db2("TraitDefinition"))
                if (const Db2Column* taught = talents->column("SpellID"))
                    for (std::uint32_t r = 0; r < talents->rows(); ++r)
                        if (const auto t = static_cast<std::int32_t>(talents->u32(r, taught)); t > 0) learned.insert(t);
        if (effects) {
            const Db2Column* of = effects->column("SpellID");
            const Db2Column* trigger = effects->column("EffectTriggerSpell");
            if (of && trigger)
                for (std::uint32_t r = 0; r < effects->rows(); ++r)
                    if (const auto t = static_cast<std::int32_t>(effects->u32(r, trigger)); t > 0)
                        triggers.emplace(static_cast<std::int32_t>(effects->u32(r, of)), t);
        }
    } else {
        problem("the spell tables were read without Spell.dbc or SpellName");
        return {};
    }
    std::set<std::int32_t> out = learned;
    for (const std::int32_t s : learned) {
        const auto [from, to] = triggers.equal_range(s);
        for (auto it = from; it != to; ++it) out.insert(it->second);
    }
    return out;
}

std::vector<SpellDbcRow> SpellDbcTables::spells() const {
    std::vector<SpellDbcRow> out;
    if (names2_) {
        out.reserve(names2_->rows());
        for (std::uint32_t r = 0; r < names2_->rows(); ++r) {
            SpellDbcRow s;
            s.id = static_cast<std::int32_t>(names2_->id(r));
            s.visuals = {visual_of_spell(s.id), 0};
            s.name = names2_->string(r, names2_->column("Name_lang"));
            out.push_back(s);
        }
        std::sort(out.begin(), out.end(), [](const SpellDbcRow& a, const SpellDbcRow& b) { return a.id < b.id; });
        return out;
    }
    if (!spells_) return out;
    out.reserve(spells_->rows());
    for (std::uint32_t r = 0; r < spells_->rows(); ++r) {
        SpellDbcRow s;
        s.id = spells_->i32(r, 0);
        s.visuals = {spells_->i32(r, 131), spells_->i32(r, 132)};
        // m_name (+0x220): 16 locale columns from 136, then their flags.
        for (std::uint32_t l = 0; l < 16 && s.name.empty(); ++l) s.name = spells_->string(r, 136 + l);
        out.push_back(s);
    }
    return out;
}

std::vector<std::int32_t> SpellDbcTables::visual_ids() const {
    std::vector<std::int32_t> out;
    if (visuals2_) {
        for (std::uint32_t r = 0; r < visuals2_->rows(); ++r)
            out.push_back(static_cast<std::int32_t>(visuals2_->id(r)));
    } else if (visuals_) {
        for (std::uint32_t r = 0; r < visuals_->rows(); ++r) out.push_back(visuals_->i32(r, 0));
    }
    std::sort(out.begin(), out.end());
    return out;
}

namespace {

constexpr std::string_view kSpellVisualsExample =
    "# spell_visuals.txt: what spell looks are, by number (docs/m2-models.md \"Spell effects\"). Below 1000000000 a\n"
    "# number is the archive folder's SpellVisual.dbc row, written by m2spells (writing the file again replaces\n"
    "# those); from 1000000000 up a look is the pack's own, never replaced. A number below 1000000000 that is not\n"
    "# here is read from the archive folder. eqspell_overrides.txt's spell_visual = <n> reads [spell_visual <n>].\n"
    "# To change a look for one spell, put these keys in that spell's eqspell_overrides.txt block instead.\n"
    "# A full example with every key. It's commented out; copy it, remove the '#'s, and change what you need.\n"
    "#\n"
    "# [spell_visual 1000000001]   # the look's number\n"
    "#\n"
    "# <kit> is when it plays:\n"
    "#   precast       while casting, on the caster (EQ's casting stage)\n"
    "#   cast          as the cast completes, on the caster (EQ's landing stage)\n"
    "#   impact        as it lands, on the target (EQ's landing stage)\n"
    "#   casterimpact  as it lands, on the caster (EQ's landing stage)\n"
    "#   targetimpact  as it lands, on the target, in place of impact (EQ's landing stage)\n"
    "#   state         while the effect lasts, on the spawn it is on (EQ's lasting stage)\n"
    "#   channel       while channelling (never played: EQ has no channelled spells)\n"
    "#   missile       in flight, on the projectile (EQ's flight stage): missile_m2model, missile_scale,\n"
    "#                 missile_pitch and missile_sound (looped on it as it flies) only\n"
    "# <point> is where on the spawn:\n"
    "#   head          top of the head\n"
    "#   chest         middle of the body\n"
    "#   base          at the feet, on the ground\n"
    "#   lefthand      left hand (EQ's left hand point)\n"
    "#   righthand     right hand (EQ's right hand point)\n"
    "#   breath        in front of the face (EQ's mouth point)\n"
    "#   leftweapon    the item held in the left hand (for now the left hand point)\n"
    "#   rightweapon   the item held in the right hand (for now the right hand point)\n"
    "#   special1      middle of the body (no EQ point; docs/unknowns.md)\n"
    "#   special2      middle of the body (as special1)\n"
    "#   special3      middle of the body (as special1)\n"
    "#   world         the spot itself: stays there and doesn't follow the spawn\n"
    "# A point the spawn's model lacks is at its feet.\n"
    "#\n"
    "# precast_righthand_m2model = Spells\\Fire_Precast_Hand.m2\n"
    "#                             # an M2 at that point: a name in the archive folder, else a file in m2/;\n"
    "#                             # none: no model there (in eqspell_overrides.txt, dropped from the look)\n"
    "# precast_righthand_scale   = 1.0     # its size                                (default 1)\n"
    "# precast_righthand_pitch   = 0       # degrees its front tips up, as a plane's (default 0):\n"
    "#                             # 90 points its bottom forward, -90 its top (a model the\n"
    "#                             # reference client tips with a hand or jaw bone)\n"
    "# precast_attach0_m2model   = Spells\\Fire_Ring.m2\n"
    "#                             # an extra model, numbered 0 and up within the kit\n"
    "# precast_attach0_scale     = 1.0     # its size                                (default 1)\n"
    "# precast_attach0_point     = chest   # where on the spawn, a <point> above     (default base)\n"
    "# precast_attach0_offset    = 0 0 0.2 # x y z from that point: forward, left, up (default 0 0 0)\n"
    "# precast_attach0_turn      = 0       # degrees about the up axis, to the left  (default 0)\n"
    "# precast_attach0_pitch     = 0       # degrees its front tips up, as above      (default 0)\n"
    "# precast_sound             = Sound\\Spells\\PreCastFireLow.wav\n"
    "#                             # one file, or a weighted list: a.wav 50, b.wav 50 (one picked by weight)\n"
    "# impact_chest_m2model      = Spells\\Fire_Impact_Chest.m2\n"
    "# impact_chest_scale        = 1.0\n"
    "# impact_sound              = Sound\\Spells\\FireballImpact.wav\n"
    "# missile_m2model           = Spells\\Fireball_Missile_High.m2\n"
    "# missile_scale             = 1.0\n"
    "# missile_sound             = Sound\\Spells\\FireballMissile.wav\n";

} // namespace

std::vector<SpellLookEntry> spell_look_entries(const SpellDbcTables& tables) {
    // Each look's spells, by name: "Fireball (133, 143, ...)".
    std::map<std::int32_t, std::map<std::string, std::vector<std::int32_t>>> users;
    for (const SpellDbcRow& s : tables.spells())
        for (const std::int32_t v : s.visuals)
            if (v > 0) users[v][std::string(s.name)].push_back(s.id);
    std::vector<SpellLookEntry> out;
    for (const auto& [id, names] : users) {
        auto look = tables.visual(id);
        if (!look || look->empty()) continue;
        SpellLookEntry e{id, std::move(*look), {names.begin(), names.end()}};
        // The names most spells share first (a spell's ranks), so the look's own spell leads.
        std::stable_sort(e.spells.begin(), e.spells.end(),
                         [](const auto& x, const auto& y) { return x.second.size() > y.second.size(); });
        out.push_back(std::move(e));
    }
    return out;
}

std::string write_spell_visuals(const SpellDbcTables& tables) { return write_spell_visuals(spell_look_entries(tables)); }

std::string write_spell_visuals(const std::vector<SpellLookEntry>& entries) {
    std::string out(kSpellVisualsExample);
    for (const SpellLookEntry& entry : entries) {
        const std::int32_t id = entry.visual;
        const auto* look = &entry.look;
        const auto& by_use = entry.spells;
        out += "\n[spell_visual " + std::to_string(id) + "]\n";
        std::string comment = "# Spell.dbc:";
        std::size_t shown = 0;
        for (const auto& [n, ids] : by_use) {
            if (shown == 6) {
                comment += ", ... (" + std::to_string(by_use.size() - shown) + " more)";
                break;
            }
            comment += (shown++ == 0 ? " " : ", ") + (n.empty() ? std::string("(no name)") : n) + " (";
            for (std::size_t i = 0; i < ids.size() && i < 4; ++i)
                comment += (i == 0 ? "" : ", ") + std::to_string(ids[i]);
            comment += ids.size() > 4 ? ", ...)" : ")";
        }
        out += comment + "\n";
        for (std::size_t k = 0; k < kSpellKitCount; ++k) {
            const SpellKitLook& kit = look->kits[k];
            const std::string kn(kKitNames[k]);
            for (const SpellModel& m : kit.models) {
                if (!m.note.empty()) out += "# " + m.note + "\n";
                std::string slot;
                if (k == static_cast<std::size_t>(SpellKit::Missile)) slot = kn + "_";
                else if (m.attach >= 0) slot = kn + "_attach" + std::to_string(m.attach) + "_";
                else slot = kn + "_" + std::string(kPointNames[static_cast<std::size_t>(m.point)]) + "_";
                out += slot + "m2model = " + m.m2model + "\n";
                if (m.scale != 1.0f) out += slot + "scale = " + number_text(m.scale) + "\n";
                if (number_text(m.pitch) != "0") out += slot + "pitch = " + number_text(m.pitch) + "\n";
                if (m.attach >= 0) {
                    if (m.point != SpellPoint::Base)
                        out += slot + "point = " + std::string(kPointNames[static_cast<std::size_t>(m.point)]) + "\n";
                    if (m.offset != glm::vec3(0.0f))
                        out += slot + "offset = " + number_text(m.offset.x) + " " + number_text(m.offset.y) + " " +
                               number_text(m.offset.z) + "\n";
                    if (number_text(m.turn) != "0") out += slot + "turn = " + number_text(m.turn) + "\n";
                }
            }
            if (!kit.sound.empty()) {
                std::string s;
                for (std::size_t i = 0; i < kit.sound.size(); ++i) {
                    s += (i == 0 ? "" : ", ") + kit.sound[i].file;
                    if (kit.sound.size() > 1) s += " " + std::to_string(kit.sound[i].weight);
                }
                out += kn + "_sound = " + s + "\n";
            }
        }
    }
    return out;
}

std::string eqspell_overrides_template() {
    return "# eqspell_overrides.txt: what EQ spells look like (docs/m2-models.md \"Spell effects\").\n"
           "# [spell <n>] is an EQ spell id; [effect <n>] is an EQ effect number (the spell file's spell_anim, or an\n"
           "# OP_SpellEffect / nimbus packet's). What plays for a stage: the [spell] block's, else the [effect]\n"
           "# block's, else EQ's own emitters. A full example with every key. It's commented out; copy it, remove\n"
           "# the '#'s, and change what you need.\n"
           "#\n"
           "# [spell 2345]                # or [effect 13]; from 1000000000 up: an effect only this pack has\n"
           "#\n"
           "# spelldbc     = 133          # every stage from Spell.dbc row 133's look; or:\n"
           "# spell_visual = 67           # every stage from look 67 (spell_visuals.txt, else the archive folder)\n"
           "#                             # (one of the two, or the per-stage keys below, which take their place)\n"
           "#\n"
           "# <stage> is casting (while casting, on the caster), landing (as it lands: on the target, and the\n"
           "# look's cast and casterimpact kits on the caster), flight (in flight: the look's missile model on\n"
           "# the server's spell missile, or on a projectile thrown for it) or lasting (while its buff or debuff\n"
           "# lasts, on the spawn it is on); each stage uses one of _m2model, _spell_visual or _spelldbc:\n"
           "# casting_m2model      = Spells\\Holy_Precast_High_Base.m2\n"
           "#                                # one M2, at the feet: a name in the archive folder, else a file\n"
           "#                                # in m2/; none: nothing plays for this stage\n"
           "# casting_spell_visual = 67      # a look: spell_visuals.txt's, else the archive folder's\n"
           "# casting_spelldbc     = 133     # Spell.dbc row 133's look\n"
           "# casting_scale        = 1.0     # size, times spell_scale and each model's own (default 1)\n"
           "# casting_seconds      = 0       # how long it emits; 0: its animation's length, at least 1 s\n"
           "#                                # (a missile plays until it lands)\n"
           "# casting_keepeq       = no      # yes: EQ's own emitters play too              (default no)\n"
           "# casting_sequence     = 0       # which animation of each M2 plays, by index   (default 0)\n"
           "# casting_offset       = 0 0 0   # x y z moved: forward, left, up               (default 0 0 0)\n"
           "# casting_turn         = 0       # degrees about the up axis, to the left       (default 0)\n"
           "# casting_pitch        = 0       # degrees its front tips up, as a plane's nose (default 0):\n"
           "#                                # 90 points its bottom forward, -90 its top\n"
           "#\n"
           "# landing_m2model      = Spells\\Holy_ImpactDD_High_Base.m2\n"
           "# landing_scale        = 2.0\n"
           "# landing_seconds      = 3\n"
           "# landing_keepeq       = yes\n"
           "# landing_sequence     = 0\n"
           "# landing_offset       = 0 0 0\n"
           "# landing_turn         = 45\n"
           "#\n"
           "# flight_m2model       = Spells\\Frostbolt.m2\n"
           "#                                # none: no projectile is drawn (EQ's, or Hailstone's bolt)\n"
           "# flight_scale         = 1.0\n"
           "# flight_keepeq        = no      # yes: Hailstone's bolt, or the server missile's own emitters, too\n"
           "#\n"
           "# lasting_m2model      = Spells\\Ice_Precast_Uber_Head.m2\n"
           "#                                # while your buff or debuff lasts, on the spawn it is on: you, your\n"
           "#                                # pet or your target (the only ones the client knows); on you, any\n"
           "#                                # debuff too, whoever cast it\n"
           "# lasting_scale        = 1.0\n"
           "#\n"
           "# EQ's stages and a look's kits. EQ plays a spell in 4 stages; a look (spell_visuals.txt) is made of\n"
           "# the reference client's kits, and each stage plays some of them. A <stage>_ key above works on a\n"
           "# whole EQ stage; a <kit>_ key below on that kit's models:\n"
           "#\n"
           "#   EQ stage   plays the look's kits             on\n"
           "#   casting    precast                           the caster, while casting\n"
           "#   landing    cast, casterimpact                the caster, as it lands\n"
           "#              targetimpact (none: impact)       the target, as it lands\n"
           "#   flight     missile                           the projectile, in flight\n"
           "#   lasting    state                             the spawn the buff or debuff is on\n"
           "#   -          channel                           not played\n"
           "#\n"
           "# So cast_ is not casting_: the cast kit plays as the spell lands, not while it is cast.\n"
           "#\n"
           "# Any key of spell_visuals.txt changes the look this block plays, for this spell (or effect) alone;\n"
           "# spell_visuals.txt stays as m2spells writes it:\n"
           "# cast_attach0_pitch        = 90      # the cast kit's extra model 0 tipped forward (Cone of Cold's cone)\n"
           "# impact_chest_m2model      = none    # a model dropped from the look\n"
           "# precast_righthand_m2model = Spells\\Fire_Precast_Hand.m2\n"
           "#                                     # a model replaced, or added where the look has none\n"
           "# precast_righthand_scale   = 2.0\n"
           "# cast_sound                = Sound\\Spells\\ConeofColdHand.wav\n";
}

} // namespace hailstone::assets
