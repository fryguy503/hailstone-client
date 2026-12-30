// GameConnection: spells. Casting, memorizing, buffs and spell messages, as
// the original client does them online:
// the client gates a cast, starts its cast bar, locks the gems for 10 s and
// sends OP_CastSpell; the server decides everything else and ends every cast
// with OP_ManaChange, then sends OP_MemorizeSpell(3) with the real recast.

#include <array>
#include <charconv>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <memory>
#include <optional>

#include "core/ascii_case.h"
#include "core/capped_map.h"
#include "core/log.h"
#include "game/appearance.h"
#include "game/coords.h"
#include "game/counter_spas.h"
#include "net/game_connection.h"
#include "game/hit_landing.h"
#include "game/mechanics/character.h"
#include "game/mechanics/sheet_builder.h"
#include "game/mechanics/spell_gems.h"
#include "net/remove_buff.h"
#include "game/spa_ids.h"

#include "game/distance.h"
#include "net/packet_io.h"
#include "net/spell_packets.h"
#include "net/ability_packets.h"
#include "game/race_models.h"

namespace hailstone::net {

// GameConnection::with_cached_character's state: the MQ TLOs' shared sheet and Characters. Here rather than in a
// header, so net's headers need not include game/mechanics/character.h.
struct GameConnection::CharacterCache {
    game::mechanics::CharacterSheet sheet;
    std::shared_ptr<const game::SpellTable> spells; // the table the Characters look spells up in, kept alive
    std::optional<game::mechanics::Character> effects, stats;
    std::uint64_t serial = 0; // character_serial_ when built
};

void GameConnection::CharacterCacheDelete::operator()(CharacterCache* c) const { delete c; }

namespace {

std::string spell_name(const game::SpellTable& table, std::uint32_t id) {
    const auto* s = table.get(id);
    return s ? s->name : "spell " + std::to_string(id);
}

// How long after its OP_BeginCast's cast time a spell's OP_Action still counts as that cast's landing (the server's
// tick and the latency), and how long a proc's added cast stage covers its other targets' landings.
constexpr std::int64_t kCastLandingSlackMs = 3000;
constexpr std::int64_t kProcLandingMs = 500;

// OP_Action's effect flag 4 marks the second of a landing's two actions.
constexpr std::uint8_t kSecondActionFlag = 4;
// The speed an OP_Animation carries (the original's 10).
constexpr std::uint8_t kAnimationSpeed = 10;
// SpellEffectCue::stage: 0 the cast stage, 2 the impact stage.
constexpr int kCastStage = 0, kImpactStage = 2;
// How long one spell's landings on several targets share the local player's OP_Animation.
constexpr std::int64_t kLandingAnimationMs = 500;

// A bard song's skill: brass, singing, stringed, percussion and wind. Its pulses land without a cast of their own.
constexpr std::uint8_t kSkillBrass = 12, kSkillSinging = 41, kSkillStringed = 49, kSkillPercussion = 54,
                         kSkillWind = 70;
bool is_song_skill(std::uint8_t skill) {
    return skill == kSkillBrass || skill == kSkillSinging || skill == kSkillStringed || skill == kSkillPercussion ||
           skill == kSkillWind;
}

// EQEmu fades a fully cured buff before the cure's second OP_Action. Note which counter types the fading buff carried, so
// the cure prediction can leave the still-standing buffs of those types alone: the server already applied the cure.
void note_counter_spa_fade(std::uint8_t& mask, const game::SpellTable& table, std::uint32_t spell_id) {
    const game::SpellData* spell = table.get(spell_id);
    if (!spell) return;
    for (std::size_t i = 0; i < spell->effect.size(); ++i) {
        if (spell->base[i] <= 0) continue;
        const int index = game::counter_spa_index(spell->effect[i]);
        if (index >= 0) mask |= static_cast<std::uint8_t>(1u << index);
    }
}

// EQEmu's CalculateCounters adds the positive bases of one counter type. The profile carries the remaining
// total twice, with no effect indices. Reconstruct one type in our cure order (the earlier slots spent first).
// A mixed spell, an absent count or a count beyond our spell data leaves the prediction unknown.
void restore_profile_counters(game::BuffSlot& buff, const game::SpellData& spell, std::uint32_t left) {
    if (!left) return;
    std::int32_t type = 0;
    auto data = buff.slot_data;
    for (std::size_t i = spell.effect.size(); i-- > 0;) {
        const auto spa = spell.effect[i];
        if (!game::is_counter_spa(spa) || spell.base[i] <= 0) continue;
        if (type && type != spa) return;
        type = spa;
        const auto count = std::min(left, static_cast<std::uint32_t>(spell.base[i]));
        data[i] = static_cast<std::int32_t>(count);
        left -= count;
    }
    if (left) return;
    buff.slot_data = data;
    buff.counters_known = true;
}

} // namespace

std::int64_t GameConnection::now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::uint8_t GameConnection::rules_class() const {
    return profile_ ? static_cast<std::uint8_t>(game::rules_class(profile_->class_)) : 0;
}

std::uint8_t GameConnection::visible_class() const {
    if (std::uint8_t c = server_ext().cast_class(*this)) return c;
    return rules_class();
}

std::uint8_t GameConnection::spell_level_needed(const game::SpellData& spell, std::uint32_t class_id) const {
    // The extension is asked with the class as it is (a new class's own id), then a new class reads its stock class.
    if (auto v = server_ext().spell_level_needed(*this, spell, class_id)) return *v;
    class_id = game::rules_class(class_id);
    // EQ_Spell::GetSpellLevelNeeded reads the class's level byte (classes outside 1..16: the warrior byte, as the
    // memorise port reads it).
    return spell.class_level[(class_id >= 1 && class_id <= 16 ? class_id : 1) - 1];
}

std::uint32_t GameConnection::player_class_mask() const {
    std::uint32_t mask = server_class_mask();
    if (mask == 0 && profile_ && game::is_player_class(profile_->class_)) mask = 1u << (profile_->class_ - 1);
    return game::rules_class_mask(mask);
}

bool GameConnection::knows_discipline(std::uint32_t id) const {
    if (!profile_ || id == 0 || id == game::kNoSpell) return false;
    const auto& disciplines = profile_->disciplines;
    return std::find(disciplines.begin(), disciplines.end(), id) != disciplines.end();
}

void GameConnection::spell_message(std::uint32_t eqstr, std::vector<std::string> args, std::uint32_t color) {
    chat(ChatEvent::Kind::Spell, files_->strings.format(eqstr, args), 0, color);
}

void GameConnection::init_spells_from_profile(bool zone_reentry) {
    if (!profile_) return;
    const auto now = now_ms();
    const std::uint32_t eq_now = eq_time();
    // The profile's food and drink until OP_Stamina updates them (0 is starving / dehydrated, not "unknown").
    spells_.hunger = profile_->hunger;
    spells_.thirst = profile_->thirst;
    set_mem_ = {};
    spells_.book.fill(game::kNoSpell);
    for (std::size_t i = 0; i < profile_->spell_book.size() && i < spells_.book.size(); ++i)
        spells_.book[i] = profile_->spell_book[i];
    for (auto& g : spells_.gems) g = {};
    for (std::size_t i = 0; i < profile_->mem_spells.size() && i < static_cast<std::size_t>(game::kSpellGems); ++i) {
        spells_.gems[i].spell = profile_->mem_spells[i];
        // spellSlotRefresh is the gem's remaining refresh in ms: the profile load makes it absolute (+ __EQGetTime)
        // and zone-in copies it into PlayerClient +0x2e8.
        if (i < profile_->gem_refresh.size()) spells_.gems[i].ready = profile_->gem_refresh[i] + eq_now;
    }
    spells_.recovery_ready = 0;
    const auto now_unix = static_cast<std::uint32_t>(std::time(nullptr));
    for (std::size_t i = 0; i < item_recast_timers_.size(); ++i) {
        auto& timer = item_recast_timers_[i];
        const auto reported = i < profile_->item_recast_timers.size() ? profile_->item_recast_timers[i] : 0u;
        // Hailstone (a deliberate difference): the original copies the profile's timers. EQEmu sends them as
        // zeros, so a zero keeps an active timer the server sent this character until the zone-in item headers
        // settle it (settle_kept_item_recast_timers); a timer only estimated here is dropped.
        if (reported != 0 || !zone_reentry || !timer.from_server || timer.ready <= now_unix)
            timer = {reported, reported != 0, false};
        else
            timer.kept = true;
    }
    // PcClient_ApplyBaseProfileData @0x5789b0: the discipline and linked spell timers 0..19 as they are.
    spells_.discipline_ready.fill(0);
    for (std::size_t i = 0; i < profile_->combat_ability_timers.size() && i < spells_.discipline_ready.size(); ++i)
        spells_.discipline_ready[i] = profile_->combat_ability_timers[i];
    spells_.linked_ready.fill(0);
    for (std::size_t i = 0; i < profile_->recast_timers.size() && i < spells_.linked_ready.size(); ++i)
        spells_.linked_ready[i] = profile_->recast_timers[i];
    spells_.casting = {};
    spells_.pending = 0;
    cast_reply_.reset();
    late_cast_reply_.reset();
    spells_.memorizing.reset();
    spells_.scribing.reset();
    spells_.scribe_last_tick = 0;
    spells_.memorize_sent_gem = -1;
    counter_action_ = {};
    faded_counter_spas_ = 0;
    for (auto& b : spells_.buffs) b = {};
    spells_.last_buff_tick_ms = now;
    spells_.last_upkeep_tick_ms = 0; // set at the next frame (DoPassageOfTime @0x45ee13)
    spells_.buff_timers_on_hold = false; // a new player spawn (PlayerZoneClient::ResetVariables @0x5a01be)
    for (std::size_t i = 0; i < profile_->buffs.size() && i < spells_.buffs.size(); ++i) {
        const auto& pb = profile_->buffs[i];
        if (pb.spell_id == 0 || pb.spell_id == 0xffffffffu || pb.spell_id == 0xffffu) continue;
        game::BuffSlot& b = spells_.buffs[i];
        b.spell = pb.spell_id;
        b.tics = pb.duration;
        b.received_ms = now;
        b.level = pb.level;
        b.caster_id = pb.caster_id;
        b.num_hits = pb.num_hits;
        b.modifier = pb.instrument_mod;
        if (pb.effect_type != 0) b.effect_type = pb.effect_type;
        if (pb.counters && spell_table_)
            if (const auto* spell = spell_table_->get(b.spell)) restore_profile_counters(b, *spell, pb.counters);
    }
    std::size_t book = std::count_if(spells_.book.begin(), spells_.book.end(),
                                     [](std::uint32_t s) { return s != game::kNoSpell && s != 0; });
    log::debug("spells: {} in the book, gems {}", book, [&] {
        std::string g;
        for (int i = 0; i < game::kSpellGems; ++i) {
            auto id = spells_.gems[static_cast<std::size_t>(i)].spell;
            if (id != game::kNoSpell) g += std::to_string(i + 1) + ":" + spell_name(*spell_table_, id) + " ";
        }
        return g.empty() ? std::string("empty") : g;
    }());
}

void GameConnection::update_spells() {
    if (!game_steps_) {
        update_spells_at(now_ms());
        return;
    }
    for (std::int64_t t : *game_steps_) update_spells_at(t);
}

void GameConnection::update_spells_at(std::int64_t now) {
    if (pstatus_.dead && spells_.casting.casting()) spells_.casting = {};
    expire_cast_reply(now);
    // DoPassageOfTime's 1 s endurance upkeep and 6 s buff and regen tick (game_connection_ticks.cpp).
    passage_of_time(now);
    // Memorizing: CSpellBookWnd::GetSpellMemTicksLeft runs when the book's memorise gauge (EQType 9) is drawn,
    // once a frame while the book is shown (game/mechanics/spell_gems.h).
    if (spell_book_open_ && in_zone_before_exit()) {
        set_mem_frame(); // CSpellBookWnd::OnProcessFrame: a spell set's next gem
        memorize_tick(now);
    }
    // CanUseMemorizedSpellSlot for gems 0..11 (CCastSpellWnd::RefreshSpellGemButtons asks it every refresh).
    update_usable_gems();
    // Scribing: 92 ticks, 3 per frame at most every 2 ms (GetSpellScribeTicksLeft @0x75e620, the book's EQType 10
    // gauge).
    if (auto& sc = spells_.scribing; sc && sc->sent) {
        // Hailstone: EQEmu may answer a rejected scroll with chat alone. Release only this
        // request, even if the player has closed the book. Never infer success or retry.
        if (session_now_ms() >= sc->reply_deadline_ms) {
            sc.reset();
            if (spells_.pending > 0) --spells_.pending;
            chat(ChatEvent::Kind::System, "Scribing timed out. Check your spell book and inventory before trying again.");
        }
    } else if (sc && sc->ticks_left > 0 && spell_book_open_ && in_zone_before_exit()) {
        const auto placement = sc->cursor_placement;
        const auto spell = sc->spell;
        const auto slot = static_cast<std::uint32_t>(sc->book_slot);
        auto current = [&] {
            if (!sc || sc->sent || sc->cursor_placement != placement || sc->spell != spell ||
                sc->book_slot != static_cast<int>(slot) || !spell_book_open_ || !in_zone_before_exit() ||
                !sitting_or_mounted() || pstatus_.dead || inventory_.cursor_placement() != placement ||
                cursor_scroll_spell() != spell) return false;
            const auto* scroll = inventory_.cursor();
            return scroll && !(scroll->stackable() && scroll->charges >= 2) &&
                   (spells_.book[slot] == game::kNoSpell || spells_.book[slot] == 0);
        };
        if (!current()) {
            sc.reset();
            spell_message(12044);
        } else if (game::scribe_countdown(*sc, spells_.scribe_last_tick, static_cast<std::uint32_t>(now))) {
            // An outgoing hook can move the scroll, close the book, or start another gauge.
            const bool queued = send_zone(encode(MemorizeSpell{slot, spell, kMemScribe, 0}), true,
                                          [&] { return current() && sc->ticks_left == 0; });
            if (sc && !sc->sent && sc->ticks_left == 0) {
                if (queued) {
                    ++spells_.pending;
                    sc->sent = true;
                    sc->reply_deadline_ms = session_now_ms() + 30000;
                } else {
                    sc.reset();
                    spell_message(12044);
                }
            }
        }
    }
    // A rider keeps a standing posture, but can still memorize and scribe.
    if ((spells_.memorizing || spells_.scribing) && !sitting_or_mounted()) {
        spells_.memorizing.reset();
        if (spells_.scribing && !spells_.scribing->sent) spells_.scribing.reset();
    }
    for (auto it = spells_.others.begin(); it != spells_.others.end();) {
        if (now - it->second.started_ms > static_cast<std::int64_t>(it->second.cast_time) + 1000) it = spells_.others.erase(it);
        else ++it;
    }
    // A cast stage past its window shows again anyway (handle_spell_action): the entry is no longer needed.
    for (auto it = cast_stage_shown_.begin(); it != cast_stage_shown_.end();) {
        if (now > it->second.second) it = cast_stage_shown_.erase(it);
        else ++it;
    }
}

void GameConnection::build_character_sheet(game::mechanics::CharacterSheet& sheet) const {
    game::mechanics::LiveState live;
    live.leadership = leadership_bonuses();
    live.trophy_effects = game::mechanics::active_trophy_effect_slots(trophy_tribute_, guild_.guild_id);
    live.drunkenness = drunkenness_;
    live.owner_status = pstatus_.owner_status;
    live.pvp_rules = pvp_rules_;
    live.level = pstatus_.level;
    live.player_id = world_.player_id;
    live.now_ms = now_ms();
    live.vitals = server_ext().character_vitals(*this);
    live.focus_classes = focus_class_mask();
    game::mechanics::build_sheet_into(
        sheet, *profile_, inventory_, spells_, live,
        [this](std::vector<game::mechanics::SheetAbility>& out) { alt_adv_.sheet_abilities_into(out); }, nullptr,
        &world_);
}

void GameConnection::with_character(const std::function<void(game::mechanics::Character&)>& fn) const {
    if (!profile_) return;
    // Built every frame (update_usable_gems), so into the last call's sheet; a call from inside `fn` uses its own.
    std::optional<game::mechanics::CharacterSheet> nested;
    game::mechanics::CharacterSheet* sheet = nullptr;
    if (character_sheet_busy_) {
        sheet = &nested.emplace();
    } else {
        if (!character_sheet_) character_sheet_ = std::make_unique<game::mechanics::CharacterSheet>();
        sheet = character_sheet_.get();
    }
    struct Busy {
        bool& flag;
        bool was;
        ~Busy() { flag = was; }
    } busy{character_sheet_busy_, character_sheet_busy_};
    character_sheet_busy_ = true;
    build_character_sheet(*sheet);
    game::mechanics::Character ch(*sheet, tables(), game::mechanics::spell_lookup(*spell_table_));
    fn(ch);
}

void GameConnection::with_cached_character(bool stats,
                                           const std::function<void(game::mechanics::Character&)>& fn) const {
    if (!profile_ || !spell_table_) return;
    if (in_update_ || character_sheet_busy_) {
        // update() changes the state as it goes (its packets, DoPassageOfTime), and a nested call must not rebuild
        // what its caller is using: a Character of their own, as before.
        with_character([&](game::mechanics::Character& ch) {
            if (!stats) {
                fn(ch);
                return;
            }
            game::mechanics::Character processed(ch.sheet(), tables(), ch.spells());
            processed.process_all_stats();
            fn(processed);
        });
        return;
    }
    if (!character_cache_) character_cache_.reset(new CharacterCache());
    CharacterCache& cache = *character_cache_;
    if (!cache.effects || cache.serial != character_serial_ || cache.spells != spell_table_) {
        cache.effects.reset();
        cache.stats.reset();
        build_character_sheet(cache.sheet);
        cache.spells = spell_table_;
        cache.effects.emplace(cache.sheet, tables(), game::mechanics::spell_lookup(*cache.spells));
        cache.serial = character_serial_;
        ++character_builds_;
    }
    if (stats && !cache.stats) {
        cache.stats.emplace(cache.sheet, tables(), game::mechanics::spell_lookup(*cache.spells));
        cache.stats->process_all_stats();
    }
    struct Busy {
        bool& flag;
        bool was;
        ~Busy() { flag = was; }
    } busy{character_sheet_busy_, character_sheet_busy_};
    character_sheet_busy_ = true;
    fn(stats ? *cache.stats : *cache.effects);
}

void GameConnection::removelev_command() {
    if (!spell_table_) return;
    for (int i = 0; i < game::kBuffSlots; ++i) {
        const game::BuffSlot& b = spells_.buffs[static_cast<std::size_t>(i)];
        const game::SpellData* d = b.empty() ? nullptr : spell_table_->get(b.spell);
        if (!d || !d->has_effect(game::SPA_LEVITATION)) continue;
        const std::string name = d->name; // (the slot is cleared by remove_buff)
        remove_buff(i);
        ui_message("Removing: " + name);
    }
}

void GameConnection::removeaura_command(std::string_view args) {
    while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
    while (!args.empty() && args.back() == ' ') args.remove_suffix(1);
    if (args.empty()) {
        ui_message("Usage: /removeaura <auraname> or <aurapartialname>");
        return;
    }
    auto lower = [](std::string_view s) {
        std::string out(s);
        for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    };
    const std::string needle = lower(args);
    std::vector<std::uint32_t> ids; // (remove_aura changes the list)
    for (const auto& a : auras_)
        if (lower(a.name).find(needle) != std::string::npos) ids.push_back(a.spawn_id);
    for (std::uint32_t id : ids) remove_aura(id);
}

void GameConnection::removebuff_command(std::string_view args) { remove_named_buff(parse_remove_buff(args)); }

void GameConnection::removepetbuff_command(std::string_view args) {
    remove_named_buff(parse_remove_pet_buff(args));
}

void GameConnection::remove_named_buff(const RemoveBuff& r) {
    if (!spell_table_ || r.name.empty()) return;
    auto matches = [&](std::uint32_t spell) {
        const game::SpellData* d = spell_table_->get(spell);
        return d && remove_buff_matches(d->name, r.name);
    };
    if (r.pet) {
        // RemovePetBuff: the pet window's first match, in its order (the server's slots).
        std::optional<std::uint32_t> slot;
        for (const auto& [s, buff] : pet_buffs_)
            if (!buff.empty() && matches(buff.spell) && (!slot || s < *slot)) slot = s;
        if (slot) remove_pet_buff(*slot);
    }
    if (r.self) {
        // FindBuffIndex: the first long buff or song that matches, whether or not it may be clicked off (remove_buff
        // refuses a detrimental one, as the server does); the discipline slot is in neither window.
        for (int i = 0; i < game::kLongBuffSlots + game::kShortBuffSlots; ++i) {
            const game::BuffSlot& b = spells_.buffs[static_cast<std::size_t>(i)];
            if (b.empty() || !matches(b.spell)) continue;
            remove_buff(i);
            break;
        }
    }
}

void GameConnection::memspell_command(std::string_view args) {
    if (!profile_ || !spell_table_) return;
    while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
    const std::size_t space = args.find(' ');
    if (space == std::string_view::npos) {
        ui_message("Usage: /memspell <gem> \"<spell name or id>\"");
        return;
    }
    int gem = 0;
    {
        const std::string_view word = args.substr(0, space);
        const auto [end, ec] = std::from_chars(word.data(), word.data() + word.size(), gem);
        if (ec != std::errc() || end != word.data() + word.size()) gem = 0;
    }
    std::string_view name = args.substr(space + 1);
    while (!name.empty() && name.front() == ' ') name.remove_prefix(1);
    while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
    // a quoted name (MQ's argument 2), else the rest of the line
    if (!name.empty() && name.front() == '"') {
        name.remove_prefix(1);
        if (const auto q = name.find('"'); q != std::string_view::npos) name = name.substr(0, q);
    }
    if (gem < 1 || gem > game::kLoadoutGems || name.empty()) return; // MQ: nothing for a gem out of range
    std::uint32_t id = 0;
    const auto [end, ec] = std::from_chars(name.data(), name.data() + name.size(), id);
    const bool by_id = ec == std::errc() && end == name.data() + name.size();
    const game::SpellData* found = nullptr;
    for (std::uint32_t s : spells_.book) {
        const game::SpellData* d = s == game::kNoSpell ? nullptr : spell_table_->get(s);
        if (!d) continue;
        if (by_id ? d->id == id : (d->name.size() == name.size() &&
                                   std::equal(name.begin(), name.end(), d->name.begin(), [](char a, char b) {
                                       return std::tolower(static_cast<unsigned char>(a)) ==
                                              std::tolower(static_cast<unsigned char>(b));
                                   }))) {
            found = d;
            break;
        }
    }
    if (!found) return; // not in the book (MQ says nothing)
    // The level it needs, as memorizing from the book asks it (can_memorize): the server extension's answer first.
    if (spell_level_needed(*found, profile_->class_) > pstatus_.level) return;
    std::array<std::int32_t, game::kLoadoutGems> set;
    set.fill(-1);
    set[static_cast<std::size_t>(gem - 1)] = static_cast<std::int32_t>(found->id);
    memorize_set(set);
}

std::int32_t GameConnection::spell_duration_ticks(const game::SpellData& s) const {
    auto ticks = static_cast<std::int32_t>(s.duration_cap);
    with_cached_character(false,
                          [&](game::mechanics::Character& ch) { ticks = ch.spell_duration(s, pstatus_.level); });
    return ticks;
}

std::int32_t GameConnection::adjusted_skill_value(std::uint32_t skill) const {
    std::int32_t value = 0;
    with_cached_character(false, [&](game::mechanics::Character& ch) { value = ch.adjusted_skill(skill); });
    return value;
}

std::int32_t GameConnection::skill_cap_value(std::uint32_t skill) const {
    if (!profile_) return 0;
    std::int32_t value = 0;
    const auto level = static_cast<std::int32_t>(profile_->level);
    const auto cls = static_cast<std::int32_t>(rules_class());
    with_cached_character(false, [&](game::mechanics::Character& ch) {
        value = ch.skill_cap(level, cls, static_cast<std::int32_t>(skill), true, true, true, true);
    });
    return value;
}

std::int32_t GameConnection::skill_min_level(std::uint32_t skill, std::uint32_t cls) const {
    return tables().skill_caps.min_level(skill, cls);
}

std::int32_t GameConnection::total_effect_value(std::int32_t spa) const {
    std::int32_t value = 0;
    with_cached_character(false, [&](game::mechanics::Character& ch) { value = ch.total_effect(spa, true, 0, true, true); });
    return value;
}

std::int32_t GameConnection::spell_range_focus(const game::SpellData& s) const {
    std::int32_t mod = 0;
    with_cached_character(false, [&](game::mechanics::Character& ch) { mod = ch.focus_range_modifier(s); });
    return mod;
}

// The item totals and the bonuses from them need ProcessAllStats, as the stats window runs it on its own: the shared
// character's processed copy, run once per build.
std::int32_t GameConnection::spell_shield_bonus() const {
    std::int32_t v = 0;
    // Before RoF2's cap of 35: a server may let it go higher. The stats window shows the capped one.
    with_cached_character(true, [&](game::mechanics::Character& ch) { v = ch.stats().spell_shield_uncapped; });
    return v;
}

std::int32_t GameConnection::spell_damage_bonus() const {
    std::int32_t v = 0;
    with_cached_character(true, [&](game::mechanics::Character& ch) { v = ch.stats().spell_damage; });
    return v;
}

void GameConnection::with_player_stats(const std::function<void(game::mechanics::Character&)>& fn) const {
    if (!profile_) return;
    with_cached_character(true, fn);
}

int GameConnection::spell_landing_slot(std::uint32_t spell, std::optional<std::uint32_t> existing) const {
    if (!profile_ || !spell_table_ || !world_.player()) return -1;
    int slot = -1;
    with_cached_character(false, [&](game::mechanics::Character& ch) {
        game::SpellState state;
        if (existing) {
            // MQ's WillStackWith: one buff of the other spell, the player's, at the player's level.
            game::BuffSlot& b = state.buffs[0];
            b.spell = *existing;
            b.level = pstatus_.level;
            b.caster_id = world_.player_id;
            b.effect_type = 2;
            if (const game::SpellData* d = spell_table_->get(*existing)) b.tics = ch.spell_duration(*d, pstatus_.level);
        } else {
            state.buffs = spells_.buffs;
        }
        game::HitLandingContext ctx;
        ctx.spells = spell_table_.get();
        ctx.world = &world_;
        ctx.spell_state = &state;
        ctx.character = &ch;
        ctx.strings = &files_->strings;
        ctx.class_id = rules_class();
        ctx.level = pstatus_.level;
        ctx.mana = static_cast<std::int32_t>(pstatus_.mana);
        ctx.now_ms = static_cast<std::uint32_t>(now_ms());
        ctx.pvp_rules = pvp_rules_;
        ctx.emu_stacking = emu_stacking_;
        slot = game::buff_landing_slot(spell, ctx);
    });
    return slot;
}

namespace {

// GetSpellMemTicksLeft's callees on the connection's state.
class MemorizeCallees final : public game::mechanics::gems::MemorizeQueries {
public:
    using Send = std::function<bool(const game::mechanics::gems::MemorizePacket&)>;
    using LevelNeeded = std::function<std::uint8_t(const game::SpellData&, std::uint32_t)>;
    // `stat`: 0 CalcDEX, 1 CalcINT, 2 the meditate skill (GetAdjustedSkill(31)).
    MemorizeCallees(const game::SpellTable& spells, std::int32_t level, std::function<std::int32_t(int)> stat,
                    bool aa286, Send send, LevelNeeded level_needed)
        : spells_(spells), level_(level), stat_(std::move(stat)), aa286_(aa286), send_(std::move(send)),
          level_needed_(std::move(level_needed)) {}
    std::uint8_t spell_level_needed(std::int32_t id, std::uint8_t class_id) override {
        // EQ_Spell::GetSpellLevelNeeded (a missing record: 255), through the NMS patch's detour on an NMS server:
        // GetSpellMemTicksLeft is not hooked, but its first step asks for the profile class's level, which the
        // detour answers with the mask's minimum.
        const game::SpellData* s = id >= 0 ? spells_.get(static_cast<std::uint32_t>(id)) : nullptr;
        if (!s) return 0xff;
        return level_needed_(*s, class_id);
    }
    std::int32_t level() override { return level_; }
    std::int32_t calc_dex() override { return stat_(0); }
    std::int32_t calc_int() override { return stat_(1); }
    std::int32_t adjusted_skill(std::int32_t) override { return stat_(2); }
    bool has_alternate_ability(std::int32_t) override { return aa286_; }
    void push_pending_reason() override {}
    bool send(const game::mechanics::gems::MemorizePacket& p) override { return send_(p); }
    void close_connection() override {}
    void debug_log() override {}
    void cursor_attachment_vf94() override {}

private:
    const game::SpellTable& spells_;
    std::int32_t level_;
    std::function<std::int32_t(int)> stat_;
    bool aa286_;
    Send send_;
    LevelNeeded level_needed_;
};

} // namespace

// ---------------------------------------------------------------- blocked buffs

void GameConnection::block_buff(bool pet, std::int32_t spell) {
    auto& list = blocked_buffs_[pet ? 1 : 0];
    if (!in_zone_before_exit() || spell <= 0 || std::find(list.begin(), list.end(), spell) != list.end()) return;
    if (list.size() >= static_cast<std::size_t>(kBlockedBuffSlots)) return;
    BlockedBuffs b;
    b.spells = {spell};
    b.pet = pet;
    send_zone(encode(b)); // the server answers with the list as it took it (beneficial, blockable spells only)
}

void GameConnection::unblock_buff(bool pet, std::int32_t spell) {
    if (!in_zone_before_exit() || spell <= 0) return;
    BlockedBuffs b;
    b.spells = {spell};
    b.pet = pet;
    send_zone(encode(b, true));
}

// The character ini's lists (<name>_<server>.ini, the app's hotbuttons.ini): [BlockedSpells] BlockedSpellID0..29
// and [BlockedPetSpells] BlockedPetSpellID0..29, -1 for an empty slot, as CEverQuest::ProcessLocalPCIni @0x51e770
// reads them and Handle_OP_BlockedBuffs @0x4bed90 (and the Clear / Remove handlers) write all 30 after each change.
namespace {
const char* blocked_buffs_section(bool pet) { return pet ? "BlockedPetSpells" : "BlockedSpells"; }
std::string blocked_buffs_key(bool pet, int slot) {
    return (pet ? "BlockedPetSpellID" : "BlockedSpellID") + std::to_string(slot);
}
} // namespace

void GameConnection::restore_blocked_buffs() {
    if (char_ini_get_) {
        for (int k = 0; k < 2; ++k) {
            const bool pet = k == 1;
            auto& list = blocked_buffs_[static_cast<std::size_t>(k)];
            list.clear();
            for (int slot = 0; slot < kBlockedBuffSlots; ++slot) {
                // The original sends every id >= 0; 0 is no spell here (block_buff refuses it too).
                const int id = char_ini_get_(blocked_buffs_section(pet), blocked_buffs_key(pet, slot), -1);
                if (id > 0 && std::find(list.begin(), list.end(), id) == list.end()) list.push_back(id);
            }
        }
    }
    resend_blocked_buffs();
}

void GameConnection::save_blocked_buffs(bool pet) const {
    if (!char_ini_put_) return;
    const auto& list = blocked_buffs_[pet ? 1 : 0];
    for (int slot = 0; slot < kBlockedBuffSlots; ++slot) {
        const auto i = static_cast<std::size_t>(slot);
        char_ini_put_(blocked_buffs_section(pet), blocked_buffs_key(pet, slot),
                      std::to_string(i < list.size() ? list[i] : -1));
    }
}

void GameConnection::remove_newly_blocked(bool pet, std::int32_t spell_id) {
    // Handle_OP_BlockedBuffs @0x4bed90, for each spell its list did not have yet (PcBase vf19 @0x7c4fc0 adds it and
    // says so) in a packet that is not an initialise: "Now blocking %1." (4566; the pet's 4560), then every effect
    // of that spell or of its SpellGroup (when > 0) comes off the player (RemoveMyAffect) or the pet
    // (RemovePetEffect). Both go through the client's own click-off here, OP_BuffRemoveRequest, which stock EQEmu
    // honours for the player and the pet alike; RemoveMyAffect removes the player's locally and tells the server
    // through NotifyPCAffectChange instead.
    const game::SpellData* blocked = spell_table_->get(static_cast<std::uint32_t>(spell_id));
    if (!blocked) return;
    system(pet ? 4560 : 4566, {blocked->name}, 10);
    auto same = [&](std::uint32_t spell) {
        if (spell == blocked->id) return true;
        const game::SpellData* s = blocked->spell_group > 0 ? spell_table_->get(spell) : nullptr;
        return s && s->spell_group == blocked->spell_group;
    };
    if (!pet) {
        for (int slot = 0; slot < game::kBuffSlots; ++slot) {
            const auto& buff = spells_.buffs[static_cast<std::size_t>(slot)];
            if (!buff.empty() && same(buff.spell)) remove_buff(slot);
        }
        return;
    }
    if (!in_zone_before_exit() || pets_.focused == 0) return;
    for (const auto& [slot, buff] : pet_buffs_) {
        if (buff.empty() || !same(buff.spell)) continue;
        // Only a beneficial effect, as remove_buff (the server refuses the others).
        if (const auto* s = spell_table_->get(buff.spell); s && !s->beneficial()) continue;
        send_zone(encode_buff_remove_request(slot, pets_.focused));
    }
}

void GameConnection::resend_blocked_buffs() {
    for (int k = 0; k < 2; ++k) {
        if (blocked_buffs_[static_cast<std::size_t>(k)].empty()) continue;
        BlockedBuffs b;
        b.spells = blocked_buffs_[static_cast<std::size_t>(k)];
        b.pet = k == 1;
        b.initialise = true;
        send_zone(encode(b));
    }
}

void GameConnection::memorize_tick(std::int64_t now) {
    auto& m = spells_.memorizing;
    if (!m || !in_zone_before_exit()) return;
    namespace gems = game::mechanics::gems;
    gems::MemorizeBook book{m->gem, static_cast<std::int32_t>(m->spell), m->ticks_left};
    gems::MemorizeWorld w;
    w.class_id = rules_class();
    w.now = static_cast<std::uint32_t>(now); // eq_time()'s clock
    w.last_tick = spells_.memorize_last_tick;
    w.item_pending = spells_.pending;
    // DEX, INT and meditate from one sheet, built only on a tick whose interval has passed (the others ask for none).
    // Meditate is read before ProcessAllStats, as it was on a sheet of its own; all three see the same state.
    std::optional<std::array<std::int32_t, 3>> stats;
    auto stat = [this, &stats](int which) {
        if (!stats) {
            auto& v = stats.emplace(std::array<std::int32_t, 3>{});
            with_character([&](game::mechanics::Character& ch) {
                constexpr std::uint32_t kMeditate = 31;
                // GetAdjustedSkill with the game's caps; without SkillCaps.txt, the trained value (the client's own fallback: the original always has it).
                const auto& game_tables = tables();
                game::mechanics::Character memorizer(ch.sheet(), game_tables, ch.spells());
                v[2] = game_tables.skill_caps.empty() ? ch.sheet().skills[kMeditate] : memorizer.adjusted_skill(kMeditate);
                memorizer.process_all_stats(); // CalcDEX / CalcINT read the item totals ProcessAllStats keeps
                v[0] = memorizer.calc_dex(true);
                v[1] = memorizer.calc_int(true);
            });
        }
        return (*stats)[static_cast<std::size_t>(which)];
    };
    MemorizeSpell req;
    MemorizeCallees q(*spell_table_, pstatus_.level, stat, alt_adv_.has(gems::kAaMemorizeBoost),
                      [&req](const gems::MemorizePacket& p) {
                          req.slot = static_cast<std::uint32_t>(p.slot);
                          req.spell_id = static_cast<std::uint32_t>(p.spell_id);
                          req.scribing = static_cast<std::uint32_t>(p.scribing);
                          return true;
                      },
                      [this](const game::SpellData& s, std::uint32_t c) { return spell_level_needed(s, c); });
    const std::int32_t before = book.ticks_left;
    gems::get_spell_mem_ticks_left(book, w, q);
    if (book.ticks_left != before || book.gem == -1)
        log::debug("memorize tick at {} ms: {} -> {} ticks left", w.now, before, book.gem == -1 ? 0 : book.ticks_left);
    spells_.memorize_last_tick = w.last_tick;
    m->ticks_left = book.ticks_left;
    if (book.gem != -1) return;

    // The gauge counts a request at zero. Only a queued request will receive an answer.
    // A hook may close the book or start a different gauge during the send.
    const auto same_gauge = [&] {
        return m && m->ticks_left == 0 && m->spell == req.spell_id && m->gem == static_cast<int>(req.slot);
    };
    const bool queued = send_zone(encode(req), true, [&] {
        return same_gauge() && in_zone_before_exit() && spell_book_open_ && req.slot < game::kSpellGems &&
               spells_.gems[req.slot].spell == m->previous_spell && spells_.book_index(req.spell_id) >= 0;
    });
    if (!same_gauge()) return;
    m.reset();
    if (queued) {
        ++spells_.pending;
        spells_.memorize_sent_gem = static_cast<int>(req.slot);
    } else {
        spell_message(12045);
        skip_memorization();
    }
}

void GameConnection::update_usable_gems() {
    namespace gems = game::mechanics::gems;
    std::int32_t aa = 0, buff = 0, item = 0;
    bool totals_known = false;
    // The SPA 326 totals, built only when CanUseMemorizedSpellSlot asks for them (a server extension that answers
    // every gem needs no character).
    auto known = [&] {
        if (totals_known) return;
        totals_known = true;
        with_character([&](game::mechanics::Character& ch) {
            aa = ch.cached_aa(gems::kSpaSpellSlots, 0);
            buff = ch.cached_buff(gems::kSpaSpellSlots, 0);
            item = ch.cached_item(gems::kSpaSpellSlots, 0);
        });
    };
    gems::SpellSlotTotals totals{[&] { known(); return aa; }, [&] { known(); return buff; },
                                 [&] { known(); return item; }};
    int n = 0;
    // CanUseMemorizedSpellSlot, or the server extension's (the NMS patch's detour: gem < 12, from level 1).
    const game::ServerExtension& ext = server_ext();
    bool stock = false; // a gem the server extension did not answer
    auto usable = [&](int gem) {
        if (auto v = ext.can_use_gem(*this, gem)) return *v;
        stock = true;
        return gems::can_use_memorized_spell_slot(profile_.has_value(), 0, gem, totals);
    };
    while (n < game::kSpellGems && usable(n)) ++n;
    if (n != usable_gems_ && !stock)
        log::debug("spells: {} gems usable (the server's rule)", n);
    else if (n != usable_gems_ && totals_known && profile_)
        log::debug("spells: {} gems usable (SPA 326: AA {}, buffs {}, items {})", n, aa, buff, item);
    else if (n != usable_gems_)
        log::debug("spells: {} gems usable", n);
    usable_gems_ = n;
}

namespace {

// Handle_OP_MemorizeSpell's callees on the connection's state. The cast window always exists. A bard's twist goes
// on through `twist`.
class MemorizeHandler final : public game::mechanics::gems::MemorizeHandlerQueries {
public:
    using Fn = std::function<void(std::int32_t, std::int32_t)>;
    MemorizeHandler(game::SpellState& st, const game::SpellTable& spells, std::uint8_t class_id, Fn scribed, Fn memorized,
                    Fn forgotten, std::function<std::int32_t(std::int32_t)> total, GameConnection& twist,
                    const MemorizeSpell& message, std::uint32_t eq_now)
        : st_(st), spells_(spells), class_id_(class_id), scribed_(std::move(scribed)), memorized_(std::move(memorized)),
          forgotten_(std::move(forgotten)), total_(std::move(total)), twist_(twist), message_(message), eq_now_(eq_now) {}
    void pop_pending_reason() override {}
    bool book_window() override { return true; }
    bool cast_window() override { return true; }
    void finish_scribing(std::int32_t slot, std::int32_t spell) override { scribed_(slot, spell); }
    void finish_memorizing(std::int32_t gem, std::int32_t spell) override { memorized_(gem, spell); }
    void forget_memorized_spell(std::int32_t gem) override { forgotten_(gem, -1); }
    bool local_pc() override { return true; }
    bool local_player() override { return true; }
    void set_memorized_spell(std::int32_t gem, std::int32_t spell) override { forgotten_(gem, spell); }
    bool is_cast_item_valid() override {
        return message_.slot == game::kItemGem && message_.spell_id == st_.casting.spell && twist_.valid_cast_item();
    }
    void get_cast_item() override {
        item_ = twist_.cast_item();
    }
    std::int32_t item_cast_type() override { return static_cast<std::int32_t>(st_.casting.item_cast_type); }
    std::int32_t item_recast_time(std::int32_t) override {
        return item_ ? static_cast<std::int32_t>(item_->effects[kEffectClick].recast_delay()) : 0;
    }
    std::uint32_t item_ready_time() override { return item_ ? item_->last_cast_time : 0; }
    void set_item_ready_time(std::uint32_t ready, bool) override {
        // The original adds the recast seconds to EQ time (ms), not to the inventory's clock; the timer is kept here
        // on the Unix clock instead (a deliberate difference). Only for an unlinked item (type outside 0..99): for a
        // linked one EQEmu sends OP_ItemRecastDelay with the recast its focus shortened (Client::SetItemRecastTimer),
        // which a full-length timer here would outlast. An unlinked item gets no packet, so its timer takes the
        // listed recast, as the original's instant clicks do; a recast focus is not applied (docs/unknowns.md).
        if (!item_) return;
        const auto type = item_->effects[kEffectClick].recast_type();
        if (type >= 0 && type < 100) return;
        const auto now_unix = static_cast<std::uint32_t>(std::time(nullptr));
        if (twist_.item_recast_timer(item_) <= now_unix) item_->last_cast_time = now_unix + (ready - eq_now_);
    }
    bool is_valid_spell_id(std::int32_t id) override { return game::is_spell_id(static_cast<std::uint32_t>(id)); }
    std::optional<std::pair<std::int32_t, std::int32_t>> spell_times(std::int32_t id) override {
        const game::SpellData* s = spells_.get(static_cast<std::uint32_t>(id));
        if (!s) return std::nullopt;
        return std::make_pair(static_cast<std::int32_t>(s->recast_time), static_cast<std::int32_t>(s->recovery_time));
    }
    std::int32_t total_effect(std::int32_t spa) override { return total_(spa); }
    void set_gem_timer(std::int32_t gem, std::uint32_t ready) override {
        if (gem >= 0 && gem <= game::kItemGem) st_.gems[static_cast<std::size_t>(gem)].ready = ready;
    }
    void set_cast_slot(std::uint8_t slot) override { st_.casting.slot = slot; }
    void set_recovery(std::uint32_t ready) override { st_.recovery_ready = ready; }
    std::uint8_t class_id() override { return class_id_; }
    std::int32_t next_bard_twist_gem() override { return twist_.next_bard_twist_gem(); }
    void stop_current_spell_cast(std::int32_t) override { twist_.stop_current_spell_cast(); }
    void cast_gem(std::int32_t gem) override { twist_.cast_gem(gem); }

private:
    game::SpellState& st_;
    const game::SpellTable& spells_;
    std::uint8_t class_id_;
    Fn scribed_, memorized_, forgotten_;
    std::function<std::int32_t(std::int32_t)> total_;
    GameConnection& twist_;
    const MemorizeSpell& message_;
    std::uint32_t eq_now_;
    Item* item_ = nullptr; // LaunchSpellData_GetCastItem's
};

// CSpellBookWnd::FinishMemorizing's callees (a memorise from the book: mode 0, the cast window refreshes).
class FinishCallees final : public game::mechanics::gems::FinishQueries {
public:
    FinishCallees(game::SpellState& st, const game::SpellTable& spells,
                  std::function<void(std::uint32_t, std::int32_t, std::uint32_t)> say,
                  std::function<void()> continue_set = {}, std::function<void()> hide_book = {})
        : st_(st), spells_(spells), say_(std::move(say)), continue_set_(std::move(continue_set)),
          hide_book_(std::move(hide_book)) {}
    void set_memorized(std::uint32_t gem, std::int32_t spell) override {
        if (gem < static_cast<std::uint32_t>(game::kSpellGems)) st_.gems[gem].spell = static_cast<std::uint32_t>(spell);
    }
    void say(std::uint32_t eqstr, std::int32_t spell, std::uint32_t color) override { say_(eqstr, spell, color); }
    std::int32_t recast_time(std::int32_t id) override {
        const game::SpellData* s = spells_.get(static_cast<std::uint32_t>(id));
        return s ? static_cast<std::int32_t>(s->recast_time) : 0;
    }
    void set_gem_timer(std::uint32_t gem, std::uint32_t ready) override {
        if (gem <= static_cast<std::uint32_t>(game::kItemGem)) st_.gems[gem].ready = ready;
    }
    void hide_book() override {
        if (hide_book_) hide_book_();
    }
    void continue_set_mem() override {
        if (continue_set_) continue_set_();
    }
    bool cast_window() override { return true; }
    void update_spell_gems(std::int32_t) override {}

private:
    game::SpellState& st_;
    const game::SpellTable& spells_;
    std::function<void(std::uint32_t, std::int32_t, std::uint32_t)> say_;
    std::function<void()> continue_set_, hide_book_;
};

} // namespace

void GameConnection::handle_memorize_spell(const MemorizeSpell& m) {
    namespace gems = game::mechanics::gems;
    const std::uint32_t now = eq_time();
    const auto& sc = spells_.scribing;
    const bool matching = sc && m.slot == static_cast<std::uint32_t>(sc->book_slot) && m.spell_id == sc->spell;
    auto scribed = [&](std::int32_t slot, std::int32_t spell) {
        // CSpellBookWnd::FinishScribing.
        if (slot >= 0 && slot < game::kSpellBookSize) spells_.book[static_cast<std::size_t>(slot)] = static_cast<std::uint32_t>(spell);
        if (matching) spells_.scribing.reset();
        spell_message(12006, {spell_name(*spell_table_, static_cast<std::uint32_t>(spell))}); // You have finished scribing %1.
    };
    auto memorized = [&](std::int32_t gem, std::int32_t spell) {
        // CSpellBookWnd +0x254: 2 while a spell set is memorized (the next gem follows), else 0 (a memorise from the
        // book: the gems refresh)
        FinishCallees q(
            spells_, *spell_table_,
            [&](std::uint32_t eqstr, std::int32_t id, std::uint32_t color) {
                spell_message(eqstr, {spell_name(*spell_table_, static_cast<std::uint32_t>(id))}, color);
            },
            [this] { continue_set_mem(); }, [this] { close_spell_book(); });
        gems::finish_memorizing(set_mem_.mode, set_mem_.keep_open, static_cast<std::uint32_t>(gem), spell, now, q);
        if (spells_.memorize_sent_gem == gem) spells_.memorize_sent_gem = -1;
    };
    auto forgotten = [&](std::int32_t gem, std::int32_t) {
        // CCastSpellWnd::ForgetMemorizedSpell: the gem empties. The server forgets the old spell before memorising
        // a new one into the same gem; only a forget the player asked for gets the message.
        if (gem < 0 || gem >= game::kSpellGems) return;
        auto& g = spells_.gems[static_cast<std::size_t>(gem)];
        std::uint32_t old = g.spell;
        g = {};
        bool replacing = spells_.memorize_sent_gem == gem || (spells_.memorizing && spells_.memorizing->gem == gem);
        // ForgetMemorizedSpell @0x647d50 names the gem's own spell, and only a valid one (an empty gem a spell set
        // clears says nothing)
        if (!replacing && old != game::kNoSpell && spell_table_->get(old))
            spell_message(12496, {spell_name(*spell_table_, old)}); // You forget %1.
    };
    auto total = [this](std::int32_t spa) {
        std::int32_t v = 0;
        with_character([&](game::mechanics::Character& ch) { v = ch.total_effect(spa, true, 0, true, true); });
        return v;
    };
    MemorizeHandler q(spells_, *spell_table_, rules_class(), scribed, memorized, forgotten, total,
                      *this, m, now);
    auto& cast = spells_.casting;
    // Confirm the finish before the refresh clears the gem slot or starts the next melody cast.
    if (m.scribing == kMemSpellBar && cast.song_pulse_start_ms && m.slot == cast.slot && m.spell_id == cast.spell)
        cast.song_pulse_start_ms = now_ms();
    const auto scribing = static_cast<std::int32_t>(m.scribing);
    if (m.scribing == kMemSpellBar)
        log::debug("OP_MemorizeSpell refresh: gem {} spell {} reduction {} (casting {}, {} pending)",
                   static_cast<std::int32_t>(m.slot) + 1, static_cast<std::int32_t>(m.spell_id),
                   static_cast<std::int32_t>(m.reduction), static_cast<std::int32_t>(spells_.casting.spell),
                   spells_.pending);
    // A late book update still writes the server's spell. It cannot answer a newer, unrelated request.
    int untracked = 0;
    const bool unrelated = m.scribing == kMemScribe ? !(matching && sc->sent)
                         : scribing != -1 && spells_.pending <= spells_.pending_scribe();
    auto& pending = unrelated ? untracked : spells_.pending;
    gems::handle_op_memorize_spell(scribing, static_cast<std::int32_t>(m.slot), static_cast<std::int32_t>(m.spell_id),
                                   static_cast<std::int32_t>(m.reduction), now, pending, q);
    if (scribing == -1) { // refused
        spells_.memorize_sent_gem = -1;
        spells_.scribing.reset();
    }
}

void GameConnection::track_bard_song_pulse() {
    auto& cast = spells_.casting;
    if (cast.slot >= game::kSpellGems) return;
    const auto* spell = spell_table_->get(cast.spell);
    // Which songs pulse is the server's rule (EQEmu IsPulsingBardSong: no mana, no recast, not a 0xFFFF duration, no
    // swarm pet or familiar), used here for the cast bar's display only. The spell-bar refresh confirms it when one
    // comes; zones with melody disabled can omit it, so the cast ETA starts the pulse for a song this rule takes.
    if (spell && bard_song(*spell) && spell->mana <= 0 && spell->recast_time == 0 && spell->duration_cap != 0xffff &&
        !spell->has_effect(game::SPA_PET_SWARM) && !spell->has_effect(game::SPA_FAMILIAR))
        cast.song_pulse_start_ms = cast.eta_ms;
}

void GameConnection::expire_cast_reply(std::int64_t now) {
    if (late_cast_reply_ && now >= late_cast_reply_->until_ms) late_cast_reply_.reset();
    if (!cast_reply_ || now < cast_reply_->due_ms) return;
    const AwaitedCastReply r = *cast_reply_;
    cast_reply_.reset();
    // What the cast still holds: the cast itself, its request, and the gem and recovery locks CastSpell set
    // (unless something has replaced them since; compared unsigned, as the gem's own tests are).
    const auto eq_now = static_cast<std::uint32_t>(now);
    const bool still_casting = spells_.casting.casting() && spells_.casting.spell == r.spell;
    const bool still_pending = !r.pending_answered && spells_.pending > spells_.pending_scribe();
    const bool has_gem = r.slot >= 0 && static_cast<std::size_t>(r.slot) < spells_.gems.size();
    const bool gem_locked = has_gem && spells_.gems[static_cast<std::size_t>(r.slot)].ready == r.gem_lock &&
                            eq_now < r.gem_lock;
    const bool recovery_locked = spells_.recovery_ready == r.recovery_lock && eq_now < r.recovery_lock;
    if (!still_casting && !gem_locked && !recovery_locked) return; // answered or ended another way
    // EQEmu answers nothing when the gem holds another spell on the server (Handle_OP_CastSpell), and nothing for
    // an InterruptSpell without a spell while it is not casting (/stopcast included).
    log::warn("cast {} from {} {}: no OP_ManaChange from the server {} ms after it went out (casting {}, {} "
              "pending, gem lock {}, recovery lock {}){}",
              r.spell, r.slot == 12 ? "item/AA slot" : "gem", r.slot == 12 ? 13 : r.slot + 1, now - r.sent_ms,
              still_casting ? "yes" : "no", spells_.pending, gem_locked ? "held" : "clear",
              recovery_locked ? "held" : "clear",
              cast_reply_timeout_ ? "; letting it go" : "; waiting, as RoF2 does (cast_reply_timeout is off)");
    if (!cast_reply_timeout_) return;
    if (still_pending) spells_.answer_other_request(); // never a scroll's own request
    if (still_casting) spells_.casting = {};
    if (gem_locked) spells_.gems[static_cast<std::size_t>(r.slot)].ready = eq_now;
    if (recovery_locked) spells_.recovery_ready = eq_now;
    late_cast_reply_ = LateCastReply{r.spell, now + 10000};
}

void GameConnection::stop_spell_cast(std::uint32_t spell) {
    // StopSpellCast @0x4348a0 for reason 3 (the server ended the cast), on the packet's spell (else the one cast);
    // a bard's song ends as game_connection_ability_commands.cpp has it (the twist goes on).
    const game::SpellData* s = spell_table_->get(spell != game::kNoSpell ? spell : spells_.casting.spell);
    spells_.answer_other_request();
    spells_.casting = {};
    if (s && bard_song(*s)) bard_song_stopped(3);
}

// ---------------------------------------------------------------- rest state and visibility

std::uint32_t GameConnection::rest_downtime_left() const {
    // vtable +0x84 @0x577dd0: downtime - (FastTime - start), seconds; 0 once it ran out.
    if (rest_since_ms_ == 0) return 0;
    std::int64_t left = static_cast<std::int64_t>(rest_downtime_) - (now_ms() / 1000 - rest_since_ms_ / 1000);
    return left > 0 ? static_cast<std::uint32_t>(left) : 0;
}

bool GameConnection::resting_for_fast_regen() const {
    // No active detrimental effect that stops regen (spell +0x23b BypassRegenCheck), out of combat, no
    // downtime left. An enabled server feature mask may disable fast regeneration.
    if (server_feature_rules_ && server_feature_mask_ < 0x800) return false;
    for (const auto& b : spells_.buffs) {
        if (b.empty()) continue;
        const auto* s = spell_table_->get(b.spell);
        if (s && !s->beneficial() && !s->bypass_regen_check) return false;
    }
    return rest_downtime_left() == 0 && !in_combat_;
}

int GameConnection::own_effect_with(std::int32_t spa) const {
    for (int slot = 0; slot < game::kBuffSlots; ++slot) {
        const auto& b = spells_.buffs[static_cast<std::size_t>(slot)];
        if (b.empty()) continue;
        if (const auto* s = spell_table_->get(b.spell); s && s->has_effect(spa)) return slot;
    }
    return -1;
}

void GameConnection::remove_own_effect(int slot) {
    // CharacterZoneClient_RemoveAffect(effect, notify 1): the slot is cleared and OP_Buff {me, the effect with
    // its spell id, slot} goes to the server (EQEmu fades the spell by id). The fade dword is left unset by
    // the original; 0 here.
    auto& b = spells_.buffs[static_cast<std::size_t>(slot)];
    if (b.empty()) return;
    BuffPacket bp;
    bp.entity_id = world_.player_id;
    bp.buff.effect_type = b.effect_type;
    bp.buff.level = b.level;
    bp.buff.bard_modifier = b.modifier;
    bp.buff.spell_id = b.spell;
    bp.buff.duration = b.tics;
    bp.buff.caster_id = b.caster_id;
    bp.buff.num_hits = b.num_hits;
    bp.slot = static_cast<std::uint32_t>(slot);
    send_zone(encode(bp));
    b = {};
    reconcile_eye_control();
}

bool GameConnection::invisible() const {
    if (invis_state_ != 0 || hidden_) return true;
    for (std::int32_t spa : {12, 28, 29, 314, 315, 316})
        if (own_effect_with(spa) >= 0) return true;
    return false;
}

std::int32_t GameConnection::see_invisible_rank() const {
    if (const auto* player = world_.player(); player && player->gm) return 3001;
    std::int32_t rank = 0;
    with_character([&](game::mechanics::Character& ch) { rank = ch.total_effect(13, true, 0, true, true); });
    return rank;
}

bool GameConnection::spawn_invisible(const game::Spawn& s, std::int32_t rank) const {
    // Continuous corpse hiding is a local display choice, independent of what the zone sends.
    if (s.is_corpse && hide_corpse_mode() == game::HideCorpseMode::Always) return true;
    if (market_hidden(s)) return true;
    const auto* player = world_.player();
    return player && game::spawn_invisible(*player, s, rank, group_.has_member(s.name));
}

game::NameInvisibility GameConnection::name_invisibility(const game::Spawn& s, bool include_undead) const {
    // PlayerClient::SetNameSpriteState @0x58e2d0 puts "(" ")" (0x9cc8cc / 0x9c5a04) round the name of a player
    // (type 0) or a live NPC (type 1) whose HideMode (+0x338) is above 0; a corpse, and a race from 0x8cd up (its
    // plain name), never.
    if (s.id == 0 || s.is_corpse || s.race >= 0x8cd) return {};
    game::NameInvisibility marks;
    // Another spawn's +0x338 is the server's (the spawn record, then SpawnAppearance 3). The player's own is set by
    // EQ_Character::UpdateMyVisibleStatus @0x459510 from the character's virtual +0x20, PcZoneClient's @0x5804e0:
    // for regular invisibility the larger of the Hide level (PcClient virtual +0x74 @0x57f5f0: 0 unless the
    // PcBase hide flag +0x990d is set, else 1 plus the SPA 256 total) and CalcInvisLevel @0x442770 (SPAs 12 and
    // 314), so Hide counts. -2 and -1 for invisibility versus undead and versus animals get no parentheses. The
    // client sets the hide flag itself when its own Hide check passes (CharacterZoneClient::UseSkill @0x45b2d0);
    // stock EQEmu sends a successful hide's SpawnAppearance 3 to the others only, and nothing on a failed roll, so
    // the original's own mark follows the local flag too.
    marks.normal = s.invis_rank > 0;
    if (s.id == world_.player_id) {
        marks.normal = marks.normal || hidden_ || own_effect_with(game::SPA_INVISIBILITY) >= 0 ||
                       own_effect_with(game::SPA_IMPROVED_INVIS) >= 0;
    }
    // Hailstone (display.show_invis_undead, off by default; the original has no such mark): "[Name]" for
    // invisibility versus undead the client knows of, the player's own effects or the target's OP_TargetBuffs list.
    // Stock EQEmu's spawn invisibility rank carries regular invisibility only.
    if (!include_undead) return marks;
    if (s.id == world_.player_id) {
        marks.undead = own_effect_with(game::SPA_INVIS_VS_UNDEAD) >= 0 ||
                       own_effect_with(game::SPA_IMPROVED_INVIS_UNDEAD) >= 0;
    } else if (s.id == world_.target_id && s.id == spells_.target_buffs_entity && spell_table_) {
        marks.undead = std::any_of(spells_.target_buffs.begin(), spells_.target_buffs.end(), [&](const auto& record) {
            const auto* spell = record.second.empty() ? nullptr : spell_table_->get(record.second.spell);
            return spell && (spell->has_effect(game::SPA_INVIS_VS_UNDEAD) ||
                             spell->has_effect(game::SPA_IMPROVED_INVIS_UNDEAD));
        });
    }
    return marks;
}

void GameConnection::make_me_visible(bool appearance) {
    if (!in_zone_before_exit() || !invisible()) return;
    invis_state_ = 0;
    if (auto player = world_.spawns.find(world_.player_id); player != world_.spawns.end()) player->second.invis_rank = 0;
    for (std::int32_t spa : {0xc, 0x1c, 0x1d, 0x13a, 0x13b, 0x13c, 0x5e})
        if (int slot = own_effect_with(spa); slot >= 0) remove_own_effect(slot);
    SpawnAppearance a;
    a.spawn_id = static_cast<std::uint16_t>(world_.player_id);
    a.type = 3;
    a.parameter = 0;
    send_zone(encode(a));
    // Send_OP_Hide @0x52b9e0.
    if (hidden_) {
        hidden_ = false;
        visibility_cleared_.hide = true;
        send_zone(encode_hide_cancel());
        system(12337);
    }
    // Send_OP_SpawnAppearance_0052bae0: sneaking ends.
    if (appearance && sneaking_) {
        sneaking_ = false;
        visibility_cleared_.sneak = true;
        system(12338);
        a.type = 15;
        send_zone(encode(a));
    }
}

void GameConnection::melee_hit_ends_hiding() {
    // PlayerZoneClient::IWasHit @0x5a07b0, a melee hit: the spawn's hide flag (+0x3b8), its HideMode
    // (SetHideMode(0), +0x338) and Sneak (+0x264) go to 0, a player's PcBase sneak and hide flags too, then the
    // first SPA 12, 28, 29, 314, 315 and 316 effects are removed (RemovePCAffectex). Unlike MakeMeVisible, it sends
    // no appearance and no OP_Hide and prints nothing; only the removals tell the server (remove_own_effect).
    if (!in_zone_before_exit()) return;
    invis_state_ = 0;
    if (auto player = world_.spawns.find(world_.player_id); player != world_.spawns.end()) player->second.invis_rank = 0;
    if (hidden_) visibility_cleared_.hide = true;
    if (sneaking_) visibility_cleared_.sneak = true;
    hidden_ = sneaking_ = false;
    if (!spell_table_) return;
    for (std::int32_t spa : {12, 28, 29, 314, 315, 316})
        if (int slot = own_effect_with(spa); slot >= 0) remove_own_effect(slot);
}

void GameConnection::stop_cast() {
    if (!in_zone_before_exit()) return;
    // Cmd_stopcast @0x4e8970: non-bards ask the server and wait for its OP_ManaChange.
    if (!spells_.casting.casting() && spells_.pending == 0) return;
    // EQEmu can stop an already repeating song without acknowledging the request.
    spells_.casting.song_pulse_start_ms.reset();
    send_zone(encode_stop_cast_request());
}

void GameConnection::memorize(int book_slot, int gem) {
    if (!in_zone_before_exit() || book_slot < 0 || book_slot >= game::kSpellBookSize || gem < 0 ||
        gem >= usable_gems())
        return;
    // The book's click handler (@0x75e790) only works sitting (or mounted).
    if (!sitting_or_mounted() || spells_.casting.casting() || !can_start_memming(book_slot)) return;
    const std::uint32_t id = spells_.book[static_cast<std::size_t>(book_slot)];
    const game::SpellData* spell = spell_table_->get(id);
    if (!spell) return;
    // The memorise runs while the book's gauge is drawn: the book must be shown (a memorise starts from it).
    if (!spell_book_open_ && !open_spell_book()) return;
    // StartSpellMemorization @0x75bf30: 92 ticks to go; GetSpellMemTicksLeft counts them down (memorize_tick).
    game::Memorizing m;
    m.gem = gem;
    m.book_slot = book_slot;
    m.previous_spell = spells_.gems[static_cast<std::size_t>(gem)].spell;
    m.spell = id;
    m.ticks_left = game::kMemorizeTicks;
    spells_.memorizing = m;
    spell_message(12053, {spell->name}); // Beginning to memorize %1...
}

bool GameConnection::can_start_memming(int book_slot) {
    // Nothing pending, hands empty (CCursorAttachment::RemoveAttachment refuses only while an item or money is
    // held), no memorize or scribe under way.
    if (!in_zone_before_exit() || book_slot < 0 || book_slot >= game::kSpellBookSize || spells_.pending > 0 ||
        inventory_.cursor() || spells_.memorizing || spells_.scribing)
        return false;
    const std::uint32_t id = spells_.book[static_cast<std::size_t>(book_slot)];
    // The spell a delete is waiting to remove is not memorised while it may still go.
    if (book_request_pending() && !book_request_->swap && id == book_request_->spell) return false;
    const game::SpellData* spell = id == game::kNoSpell ? nullptr : spell_table_->get(id);
    if (!spell) return false;
    bool ok = true;
    for (const auto& g : spells_.gems)
        if (g.spell == id) { spell_message(12052); ok = false; } // once per gem holding it, as the original
    const std::uint8_t need = spell_level_needed(*spell, profile_ ? profile_->class_ : 0);
    if (need > pstatus_.level) { spell_message(12054); return false; }
    return ok;
}

std::uint32_t GameConnection::cursor_scroll_spell() const {
    const Item* it = inventory_.cursor();
    if (!it || it->item_type != 20) return 0; // ItemClient::GetItemType == 0x14
    std::int32_t id = it->effects[kEffectScroll].effect;
    return id > 0 ? static_cast<std::uint32_t>(id) : 0;
}

void GameConnection::scribe_cursor(int book_slot) {
    if (!in_zone_before_exit() || !sitting_or_mounted() || spells_.scribing || spells_.pending > 0) return;
    const Item* item = inventory_.cursor();
    std::uint32_t id = cursor_scroll_spell();
    const game::SpellData* spell = id ? spell_table_->get(id) : nullptr;
    if (!item || !spell) return;
    // CSpellBookWnd::StartSpellScribe @0x75ddf0.
    for (std::uint32_t known : spells_.book)
        if (known == id) { spell_message(12050, {spell->name}); return; } // You already have scribed the %1 in your book.
    const std::uint8_t need = spell_level_needed(*spell, profile_ ? profile_->class_ : 0);
    if (need == 255) { spell_message(12047, {spell->name}); return; }                              // Your class can never use the %1.
    if (need > pstatus_.level) { spell_message(12048, {std::to_string(need), spell->name}); return; } // achieve level %1 ...
    if (item->stackable() && item->charges >= 2) { spell_message(6192); return; } // a stack of spells
    if (book_slot < 0)
        for (int i = 0; i < game::kSpellBookSize && book_slot < 0; ++i)
            if (spells_.book[static_cast<std::size_t>(i)] == game::kNoSpell || spells_.book[static_cast<std::size_t>(i)] == 0)
                book_slot = i;
    if (book_slot < 0 || book_slot >= game::kSpellBookSize) return;
    auto have = spells_.book[static_cast<std::size_t>(book_slot)];
    if (have != game::kNoSpell && have != 0) { spell_message(12051); return; } // You already have a spell in that slot.
    if (!spell_book_open_ && !open_spell_book()) return; // the scribe gauge is the book's
    game::Scribing sc;
    sc.book_slot = book_slot;
    sc.spell = id;
    sc.cursor_placement = inventory_.cursor_placement();
    spells_.scribing = sc;
    spell_message(12049, {spell->name}); // Beginning to scribe %1...
}

void GameConnection::forget_gem(int gem) {
    if (!in_zone_before_exit() || gem < 0 || gem >= game::kSpellGems) return;
    const std::uint32_t id = spells_.gems[static_cast<std::size_t>(gem)].spell;
    if (id == game::kNoSpell) return;
    if (spells_.memorizing && spells_.memorizing->gem == gem) spells_.memorizing.reset();
    // CCastSpellWnd::Unmemorize @0x648ac0.
    MemorizeSpell req;
    req.slot = static_cast<std::uint32_t>(gem);
    req.spell_id = id;
    req.scribing = kMemForget;
    if (send_zone(encode(req), true, [&] {
            return in_zone_before_exit() && spells_.gems[req.slot].spell == id;
        })) ++spells_.pending;
}

void GameConnection::remove_buff(int slot) {
    if (!in_zone_before_exit() || slot < 0 || slot >= game::kBuffSlots) return;
    const auto& b = spells_.buffs[static_cast<std::size_t>(slot)];
    if (b.empty()) return;
    // Detrimental effects cannot be clicked off (the server refuses them too).
    if (const auto* s = spell_table_->get(b.spell); s && !s->beneficial()) return;
    send_zone(encode_buff_remove_request(static_cast<std::uint32_t>(slot), world_.player_id));
}

bool GameConnection::remove_pet_buff(std::uint32_t slot) {
    const auto pet = pets_.focused;
    if (!in_zone_before_exit() || !pet || !world_.spawns.contains(pet)) return false;
    const auto it = std::find_if(pet_buffs_.begin(), pet_buffs_.end(), [slot](const auto& entry) {
        return entry.first == slot;
    });
    if (it == pet_buffs_.end() || it->second.empty()) return false;
    const auto* spell = spell_table_->get(it->second.spell);
    if (!spell || !spell->beneficial() || spell->no_remove) return false;
    // The server's OP_PetBuffWindow update clears the icon after the request.
    send_zone(encode_buff_remove_request(slot, pet));
    return true;
}

void GameConnection::clear_buff_locally(int slot) {
    if (slot < 0 || slot >= game::kBuffSlots) return;
    invalidate_character(); // no packet goes
    spells_.buffs[static_cast<std::size_t>(slot)] = {};
    reconcile_eye_control();
}

std::vector<int> GameConnection::buff_slots_with_spa(std::int32_t spa) const {
    std::vector<int> out;
    for (int i = 0; i < game::kBuffSlots; ++i) {
        const auto& b = spells_.buffs[static_cast<std::size_t>(i)];
        if (b.empty()) continue;
        // GetPCSpellAffect @0x433fd0 stops at the spell's first blank slot.
        if (const auto* s = spell_table_->get(b.spell); s && s->has_effect_before_blank(spa)) out.push_back(i);
    }
    return out;
}

void GameConnection::handle_spell_action(const Action& a, std::int64_t now, bool from_server) {
    if (a.type != 231) return;
    log::debug("action: spell {} {} -> {} flag {}", a.spell_id, a.source, a.target, a.effect_flag);
    // The caster's animation (PlayerZoneClient::IWasHit -> TriggerSpellEffect); visuals later. Only a landing the
    // server sent ends the source's cast: spell 859's local presentation says nothing about it.
    if (from_server) spells_.others.erase(a.source);
    SoundCue c;
    c.kind = SoundCue::Kind::SpellLanded;
    c.source = a.source;
    c.target = a.target;
    c.spell = a.spell_id;
    presentation_.sound_cues.push_back(c);
    // Hailstone: a spell landing plays the spell's casting animation at its source, at the first of its two
    // OP_Actions (flag 4 marks the second), and only for one the server sent: spell 859's local landing plays only
    // the impact, and never sends an animation. The renderer applies the classic/Luclin instrument-song rule where
    // it chooses the clip, so a received OP_Animation follows it too. The cast stage stays for a spell that is not a
    // bard song's pulse.
    if (const game::SpellData* sp = spell_table_->get(a.spell_id);
        from_server && sp && a.source != 0 && (a.effect_flag & kSecondActionFlag) == 0) {
        // Hailstone: a spell without a casting animation plays CastHeals or CastNuke (option
        // cast_animation_fallback, game::spell_cast_animation).
        const std::uint8_t anim = spell_cast_animation(sp->casting_anim, sp->spell_type, cast_animation_fallback_);
        play_animation(a.source, anim);
        // Our own: the zone is told of the animation too, as the server does not pass it on to players with
        // some chat filters on; a second one does not interrupt a playing animation and is range limited. The
        // landings of one spell on several targets (an area spell, a group song's pulse) send one.
        if (a.source == world_.player_id &&
            (landing_animation_spell_ != a.spell_id || now > landing_animation_until_)) {
            landing_animation_spell_ = a.spell_id;
            landing_animation_until_ = now + kLandingAnimationMs;
            Animation animation;
            animation.spawn_id = static_cast<std::uint16_t>(world_.player_id);
            animation.action = anim;
            animation.speed = kAnimationSpeed;
            send_zone(encode(animation));
        }
        if (!is_song_skill(sp->skill)) {
            auto shown = cast_stage_shown_.find(a.source);
            if (shown == cast_stage_shown_.end() || shown->second.first != a.spell_id || now > shown->second.second) {
                SpellEffectCue cue{kCastStage, a.source, 0, a.spell_id, 0};
                cue.proc = true;
                presentation_.effect_cues.push_back(cue);
                // An area proc's other targets, landing with it, share this one.
                core::assign_capped(cast_stage_shown_, a.source,
                                    std::pair<std::uint32_t, std::int64_t>{a.spell_id, now + kProcLandingMs}, kCastStagesKept);
            }
        }
    }
    // The impact stage: the source as its caster, the struck spawn as its target (app/spell_particles.h).
    presentation_.effect_cues.push_back({kImpactStage, a.target, a.target, a.spell_id, 0, a.source});
    // PlayerZoneClient::IWasHit @0x5a07b0: a spell on us with packet flag 4 goes through EQ_Character::HitBySpell
    // (game/hit_landing.h).
    if (!from_server || a.target != world_.player_id || !profile_ || !spell_table_) return;
    // Mob::SpellOnTarget queues an opening action, runs the spell (including fades), then queues success.
    // Pair by wire order rather than a time window. Discard natural fades before the opening, even this frame.
    if ((a.effect_flag & kSecondActionFlag) == 0) {
        counter_action_ = {a.spell_id, a.source};
        faded_counter_spas_ = 0;
        return;
    }
    if (counter_action_.spell && (counter_action_.spell != a.spell_id || counter_action_.source != a.source))
        faded_counter_spas_ = 0;
    land_spell_on_me(a, now);
    counter_action_ = {};
    faded_counter_spas_ = 0;
}

bool GameConnection::play_spell_stage_locally(bool landing, std::uint32_t caster, std::uint32_t target,
                                              std::uint32_t spell, std::int32_t cast_ms) {
    if (!spell_table_ || !spell_table_->get(spell)) return false;
    SoundCue c;
    c.kind = landing ? SoundCue::Kind::SpellLanded : SoundCue::Kind::BeginCast;
    c.source = caster;
    c.target = landing ? target : 0;
    c.spell = spell;
    c.cast_ms = landing ? 0 : cast_ms;
    presentation_.sound_cues.push_back(c);
    if (landing) presentation_.effect_cues.push_back({kImpactStage, target, target, spell, 0, caster});
    else presentation_.effect_cues.push_back({kCastStage, caster, 0, spell, cast_ms});
    return true;
}

void GameConnection::spell_missile_hit(const game::Missile& missile) {
    // EQMissile's destruction case for spell 859 calls IWasHit with flag zero only inside 40 horizontal units.
    // It is a local presentation: no OP_Action is sent, no success flag is manufactured, and no buff is applied.
    const auto* me = world_.player();
    const auto* spell = spell_table_->get(859);
    if (!me || !spell || !missile.has_actor || missile.packet.item_type != game::kMissileItemSpell ||
        missile.packet.spell != 859 ||
        glm::distance(glm::vec2(me->position), glm::vec2(missile.position)) >= 40.0f)
        return;
    Action action;
    action.target = static_cast<std::uint16_t>(me->id);
    action.source = static_cast<std::uint16_t>(missile.packet.source_id);
    action.level = static_cast<std::uint16_t>(missile.packet.item_extra);
    action.instrument_mod = 1.0f;
    action.force = spell->push_back;
    action.hit_heading = missile.heading;
    action.hit_pitch = missile.tilt;
    action.type = 231;
    action.spell_id = 859;
    action.spell_level = pstatus_.level; // the local player's GetLevel, as the original's (@0x501342) is
    handle_spell_action(action, now_ms(), false);
}

bool GameConnection::handle_spell_updates(const AppPacket& p) {
    if (p.opcode == kOpSpellDefinitions) {
        const auto batch = decode_spell_definitions(p);
        if (!batch || batch->records.empty()) return true;
        auto table = std::make_shared<game::SpellTable>(*spell_table_);
        if (table->apply_definitions(batch->records)) {
            spell_table_ = std::move(table);
            ++content_revision_;
            invalidate_character();
        }
        return true;
    }
    if (p.opcode != kOpSpellbookReplacement) return false;
    const auto replacement = decode_spellbook_replacement(p);
    if (!replacement || !profile_) return true;
    static_assert(game::kSpellBookSize == kSpellbookReplacementSlots);
    spells_.book = replacement->book;
    profile_->spell_book.assign(spells_.book.begin(), spells_.book.end());
    system(9033);
    constexpr std::uint32_t forget_matching_gems = 3;
    for (std::size_t i = 0; i < game::kSpellGems; ++i) {
        auto& gem = spells_.gems[i];
        if (replacement->forget_mode == forget_matching_gems && replacement->forgotten_spell != gem.spell) continue;
        if (const auto* spell = spell_table_->get(gem.spell)) spell_message(12496, {spell->name});
        gem = {};
        if (i < profile_->mem_spells.size()) profile_->mem_spells[i] = game::kNoSpell;
    }
    spells_.memorizing.reset();
    if (spells_.scribing && spells_.scribing->sent && spells_.pending > 0) --spells_.pending;
    spells_.scribing.reset();
    spells_.memorize_last_tick = 0;
    spells_.scribe_last_tick = 0;
    book_swap_slot_ = -1;
    set_mem_ = {};
    invalidate_character();
    return true;
}

void GameConnection::handle_spell(Op op, const AppPacket& p) {
    const std::uint32_t me = world_.player_id;
    const auto now = now_ms();
    // OP_Buff supplies an id and OP_BuffCreate a name. A recast of the same spell can
    // change owners before both updates arrive. Never combine conflicting identities.
    auto different_owner = [&](std::uint32_t id, std::string_view name) {
        if (!id || name.empty()) return false;
        if (me && !character_.empty()) {
            if (id == me) return !iequals(name, character_);
            if (iequals(name, character_)) return true;
        }
        // NPCs can have a display name different from their spawn name. Keep the known
        // field when we cannot distinguish a refresh from a recast.
        const auto it = world_.spawns.find(id);
        return it != world_.spawns.end() && !it->second.is_npc && !it->second.is_corpse &&
               !it->second.name.empty() && !iequals(it->second.name, name);
    };
    auto set_buff = [&](game::BuffSlot& b, std::uint32_t spell, std::int32_t tics, std::uint32_t num_hits) {
        if (b.spell != spell) { // another spell in the slot: its caster details are not known yet
            b.level = 0;
            b.modifier = 1.0f;
            b.effect_type = 2;
            b.slot_data = {};
            b.counters_known = false;
            b.caster_id = 0;
            b.caster_name.clear();
        }
        b.spell = spell;
        b.tics = tics;
        b.received_ms = now;
        b.num_hits = num_hits;
    };
    switch (op) {
    case Op::RestState: {
        // PcClient_HandleRestState @0x578530: u8 in combat; out of combat a u32 downtime (seconds) from now.
        ByteReader r(p.data);
        if (r.remaining() >= 1) in_combat_ = r.le<std::uint8_t>() != 0;
        if (in_combat_) {
            rest_downtime_ = 0;
            rest_since_ms_ = 0;
        } else {
            if (r.remaining() >= 4) rest_downtime_ = r.le<std::uint32_t>();
            rest_since_ms_ = now;
        }
        break;
    }
    case Op::ManaChange: {
        // Handle_OP_ManaChange @0x4bbb50: the spell bar enable.
        auto m = decode_mana_change(p);
        if (!m) break;
        // Hailstone (set_cast_reply_timeout): the reply to a cast already let go ends no later cast and answers no
        // request; only the gem it names unlocks.
        const bool late = !m->keep_casting && late_cast_reply_ && m->spell_id == late_cast_reply_->spell &&
                          now < late_cast_reply_->until_ms && !(cast_reply_ && cast_reply_->spell == m->spell_id);
        if (!m->keep_casting || cast_reply_)
            log::debug("OP_ManaChange: spell {} slot {} keep casting {} ({} pending, casting {}{})",
                       static_cast<std::int32_t>(m->spell_id), m->slot, m->keep_casting, spells_.pending,
                       static_cast<std::int32_t>(spells_.casting.spell), late ? "; late, after the timeout" : "");
        int gem = m->slot != -1 ? m->slot : late ? -1 : spells_.casting.slot;
        if (gem >= 0 && gem < game::kSpellGems) {
            spells_.gems[static_cast<std::size_t>(gem)].ready = eq_time();
            spells_.recovery_ready = eq_time();
        }
        if (late) {
            late_cast_reply_.reset();
            break;
        }
        if (m->keep_casting) {
            spells_.answer_other_request();
            if (cast_reply_) cast_reply_->pending_answered = true;
            break;
        }
        cast_reply_.reset();
        stop_spell_cast(m->spell_id); // StopSpellCast(3, spell), or StopCurrentSpellCast(3) for -1
        break;
    }
    case Op::BlockedBuffs:
        // The server's list (EQEmu: the whole list after a change, flags 0x54).
        if (auto b = decode_blocked_buffs(p)) {
            auto& list = blocked_buffs_[b->pet ? 1 : 0];
            std::vector<std::int32_t> added;
            if (!b->initialise)
                for (auto id : b->spells)
                    if (std::find(list.begin(), list.end(), id) == list.end()) added.push_back(id);
            list = std::move(b->spells);
            save_blocked_buffs(b->pet);
            for (auto id : added) remove_newly_blocked(b->pet, id);
        }
        break;
    case Op::ClearBlockedBuffs:
        // EQEmu echoes /blockspell clear's packet once it has cleared the list.
        if (!p.data.empty()) {
            const bool pet = p.data[0] != std::byte{0};
            blocked_buffs_[pet ? 1 : 0].clear();
            save_blocked_buffs(pet);
        }
        break;
    case Op::RemoveBlockedBuffs:
        if (auto b = decode_blocked_buffs(p)) {
            auto& list = blocked_buffs_[b->pet ? 1 : 0];
            for (auto id : b->spells) std::erase(list, id);
            save_blocked_buffs(b->pet);
        }
        break;
    case Op::MemorizeSpell: {
        auto m = decode_memorize_spell(p);
        if (!m) break;
        handle_memorize_spell(*m);
        break;
    }
    case Op::BeginCast:
        if (auto b = decode_begin_cast(p)) {
            // CEverQuest::StartCasting @0x522670. The line depends on the
            // caster spawn's class: bards print the spell's own texts
            // (CastByMe; "%1%2" with CastByOther), everyone else 12205/12206.
            // NMS shows multiclass players as bards and sends 12205/12206 itself
            // (server_ext().own_begin_cast_line: where its filter drops our own).
            auto it = world_.spawns.find(b->caster_id);
            const game::SpellData* sp = spell_table_->get(b->spell_id);
            if (sp) {
                SoundCue c;
                c.kind = SoundCue::Kind::BeginCast;
                c.source = b->caster_id;
                c.spell = b->spell_id;
                c.cast_ms = static_cast<std::int32_t>(b->cast_time);
                presentation_.sound_cues.push_back(c);
                // The cast stage's particles, for the cast time.
                presentation_.effect_cues.push_back({0, b->caster_id, 0, b->spell_id, static_cast<std::int32_t>(b->cast_time)});
                core::assign_capped(cast_stage_shown_, static_cast<std::uint32_t>(b->caster_id),
                                    std::pair<std::uint32_t, std::int64_t>{b->spell_id, now + b->cast_time + kCastLandingSlackMs},
                                    kCastStagesKept);
            }
            bool bard = it != world_.spawns.end() && it->second.class_id == 8;
            if (b->caster_id == me) {
                if (bard && sp && server_ext().own_begin_cast_line(*this, *sp)) {
                    spell_message(12205, {spell_name(*spell_table_, b->spell_id)});
                } else if (bard) {
                    if (sp && !sp->cast_by_me.empty()) chat(ChatEvent::Kind::Spell, sp->cast_by_me);
                } else {
                    spell_message(12205, {spell_name(*spell_table_, b->spell_id)}); // You begin casting %1.
                }
                if (spells_.casting.eta_ms == 0 && !spells_.casting.casting() && b->cast_time > 0) {
                    spells_.casting.spell = b->spell_id;
                    spells_.casting.eta_ms = now + b->cast_time;
                    spells_.casting.cast_time = b->cast_time;
                }
            } else {
                if (it != world_.spawns.end()) spells_.others[b->caster_id] = {b->spell_id, now, b->cast_time};
                if (it != world_.spawns.end() && b->spell_id != 0xffffffffu) {
                    std::string who = game::display_name(it->second.name);
                    std::string text;
                    if (!bard) {
                        const std::array<std::string, 1> args{who};
                        text = files_->strings.format(12206, args); // %1 begins to cast a spell.
                    } else if (sp && !sp->cast_by_other.empty()) {
                        const std::array<std::string, 2> args{who, sp->cast_by_other};
                        text = files_->strings.format(12207, args);
                    }
                    // StartCasting @0x522b76: Spell Awareness identifies another caster's spell through five
                    // levels above the player. Group (8) or raid (23) suffices; a GM sees it independently.
                    if (sp) {
                        const game::Spawn* player = world_.player();
                        if (player_is_gm()) text += " (" + sp->name + ")";
                        else if (player && static_cast<int>(it->second.level) <= static_cast<int>(player->level) + 5 &&
                                 (leadership_ability_active(8, 1) || leadership_ability_active(0x17, 1)))
                            text += " <" + sp->name + ">";
                    }
                    // Hailstone: an uncoloured spell line goes to Mine. Send other casters to Spells > Others.
                    if (!text.empty()) chat(ChatEvent::Kind::Spell, std::move(text), 0, 288);
                }
            }
        }
        break;
    case Op::InterruptCast:
        if (auto ic = decode_interrupt_cast(p)) {
            if (ic->spawn_id == me)
                log::debug("OP_InterruptCast: message {} (casting {}, {} pending)", ic->message_id,
                           static_cast<std::int32_t>(spells_.casting.spell), spells_.pending);
            // A song-end message can arrive on its own when a bard starts an item cast.
            if (ic->spawn_id == me && (ic->message_id == 12686 || ic->message_id == 12687))
                spells_.casting.song_pulse_start_ms.reset();
            // OP_ManaChange ends the cast itself.
            spells_.others.erase(ic->spawn_id);
            SoundCue ended;
            ended.kind = SoundCue::Kind::CastInterrupted;
            ended.source = ic->spawn_id;
            presentation_.sound_cues.push_back(ended);
            chat(ChatEvent::Kind::Spell, files_->strings.format(ic->message_id, ic->args), 0, 289); // spell failures
        }
        break;
    case Op::Buff:
        if (auto b = decode_buff(p); b && b->entity_id == me && b->slot < static_cast<std::uint32_t>(game::kBuffSlots)) {
            // Every form of OP_Buff clears the effect cache (+0x1a4), including an in-place refresh.
            ++spells_.buff_effect_revision;
            auto& slot = spells_.buffs[b->slot];
            log::debug("OP_Buff: slot {} held {}, now spell {} (fade {})", b->slot,
                       slot.empty() ? std::int64_t{-1} : std::int64_t{slot.spell}, b->buff.spell_id, b->fade);
            if (b->fade == 1 || b->buff.spell_id == 0xffffffffu) {
                note_counter_spa_fade(faded_counter_spas_, *spell_table_, slot.spell);
                slot = {};
            } else {
                // EQEmu's periodic refresh (fade 2) sends every slot_data as zero (rof2.cpp ENCODE(OP_Buff):
                // "TODO: implement slot_data stuff"). RoF2 copies the whole record, zeros included. Hailstone
                // tracks counters locally (a cure lowers them) and keeps them only when fade == 2, same spell
                // and every slot_data is zero; a real value from the server, a different spell or a remove
                // still overwrites them.
                const bool same_spell = slot.spell == b->buff.spell_id;
                const bool zeroed = std::all_of(std::begin(b->buff.slot_data), std::end(b->buff.slot_data),
                                                [](std::int32_t v) { return v == 0; });
                set_buff(slot, b->buff.spell_id, b->buff.duration, b->buff.num_hits);
                slot.level = b->buff.level;
                const auto caster = b->buff.caster_id;
                if ((caster && slot.caster_id && caster != slot.caster_id) || different_owner(caster, slot.caster_name))
                    slot.caster_name.clear();
                slot.caster_id = caster;
                slot.modifier = b->buff.bard_modifier;
                if (b->buff.effect_type != 0) slot.effect_type = b->buff.effect_type;
                if (!(b->fade == 2 && same_spell && zeroed)) {
                    std::copy(std::begin(b->buff.slot_data), std::end(b->buff.slot_data), slot.slot_data.begin());
                    slot.counters_known = !zeroed;
                }
            }
        }
        break;
    case Op::BuffCreate:
    case Op::TargetBuffs:
        if (auto bi = decode_buff_icons(p)) {
            if (op == Op::BuffCreate && bi->entity_id == me) {
                // EQEmu also sends full lists when buffs change. They carry no slot_data, so keep
                // the counters for a spell that is still in the same slot.
                std::array<bool, game::kBuffSlots> listed{};
                for (const auto& e : bi->entries) {
                    if (e.slot >= static_cast<std::uint32_t>(game::kBuffSlots)) continue;
                    auto& slot = spells_.buffs[e.slot];
                    if (e.spell_id == 0xffffffffu) {
                        note_counter_spa_fade(faded_counter_spas_, *spell_table_, slot.spell);
                        slot = {};
                        continue;
                    }
                    listed[e.slot] = true;
                    if (slot.spell != e.spell_id) {
                        ++spells_.buff_effect_revision;
                        note_counter_spa_fade(faded_counter_spas_, *spell_table_, slot.spell);
                        if (bi->all_buffs) slot = {};
                    }
                    set_buff(slot, e.spell_id, e.tics, e.num_hits);
                    if ((!slot.caster_name.empty() && !e.caster.empty() && !iequals(slot.caster_name, e.caster)) ||
                        different_owner(slot.caster_id, e.caster))
                        slot.caster_id = 0;
                    slot.caster_name = e.caster;
                }
                if (bi->all_buffs)
                    for (std::size_t i = 0; i < listed.size(); ++i) {
                        auto& slot = spells_.buffs[i];
                        if (listed[i] || slot.empty()) continue;
                        note_counter_spa_fade(faded_counter_spas_, *spell_table_, slot.spell);
                        slot = {};
                    }
            } else if (bi->entity_id != me || op == Op::TargetBuffs) {
                // The target window's buffs (OP_TargetBuffs is OP_BuffCreate's layout).
                if (spells_.target_buffs_entity != bi->entity_id || bi->all_buffs) spells_.target_buffs.clear();
                spells_.target_buffs_entity = bi->entity_id;
                // RefreshTargetBuffs @0x76a1b0 asks the current target (pinstTarget) whether it is a player or a
                // mercenary; without one, the packet's spawn, and without that the smaller (a player's) count.
                auto who = world_.spawns.find(world_.target_id);
                if (who == world_.spawns.end()) who = world_.spawns.find(bi->entity_id);
                const bool player_or_merc = who == world_.spawns.end() ||
                    (!who->second.is_npc && !who->second.is_corpse) || who->second.mercenary;
                const std::uint32_t slots = target_buff_slots(player_or_merc);
                for (const auto& e : bi->entries) {
                    if (e.slot >= slots) continue;
                    auto it = std::find_if(spells_.target_buffs.begin(), spells_.target_buffs.end(),
                                           [&](const auto& t) { return t.first == e.slot; });
                    if (e.spell_id == 0xffffffffu) {
                        if (it != spells_.target_buffs.end()) spells_.target_buffs.erase(it);
                        continue;
                    }
                    game::BuffSlot b;
                    set_buff(b, e.spell_id, e.tics, e.num_hits);
                    b.caster_name = e.caster;
                    if (it != spells_.target_buffs.end()) it->second = b;
                    else spells_.target_buffs.emplace_back(e.slot, b);
                }
            }
        }
        break;
    case Op::Action:
        if (auto action = decode_action(p)) handle_spell_action(*action, now, true);
        break;
    case Op::SpellEffect:
        // CEverQuest::HandleWorldMessage @0x4d0087: +0x19 set adds a timed effect, clear removes it.
        if (auto e = decode_spell_effect(p))
            presentation_.effect_packets.push_back({e->add ? EffectPacketCue::Kind::Add : EffectPacketCue::Kind::Remove, e->effect,
                                       e->caster, e->target, e->stage1_ms, e->stage1_length_ms, e->stage2_length_ms,
                                       e->full});
        break;
    case Op::AddNimbusEffect:
    case Op::RemoveNimbusEffect:
        if (auto n = decode_nimbus_effect(p))
            presentation_.effect_packets.push_back({op == Op::AddNimbusEffect ? EffectPacketCue::Kind::AddNimbus
                                                                 : EffectPacketCue::Kind::RemoveNimbus,
                                       static_cast<std::uint32_t>(n->effect), n->spawn_id, n->spawn_id});
        break;
    case Op::DeleteSpell:
        // The server's answer to OP_DeleteSpell (and its own /unscribe): success 1 and a book slot clears the slot
        // (4028, dropping the pick); any other answer says 4029 and changes nothing.
        if (auto d = decode_delete_spell(p)) {
            // Only the answer naming an open delete's slot clears it; /unscribe names another slot and leaves it.
            if (book_request_pending() && !book_request_->swap &&
                static_cast<std::int32_t>(d->book_slot) == static_cast<std::int32_t>(book_request_->from))
                book_request_.reset();
            if (d->success == 1 && d->book_slot >= 0 && d->book_slot < game::kSpellBookSize) {
                spells_.book[static_cast<std::size_t>(d->book_slot)] = game::kNoSpell;
                system(4028, {}, 15);
                book_swap_slot_ = -1;
            } else {
                system(4029, {}, 15);
            }
        }
        break;
    case Op::SwapSpell:
        // Handle_OP_SwapSpell @0x75d380: both slots non-negative (and in the book), 1388, the two entries swapped,
        // the book's pick dropped.
        if (auto w = decode_swap_spell(p); w && static_cast<std::int32_t>(w->from_slot) >= 0 &&
                                           static_cast<std::int32_t>(w->to_slot) >= 0 &&
                                           w->from_slot < static_cast<std::uint32_t>(game::kSpellBookSize) &&
                                           w->to_slot < static_cast<std::uint32_t>(game::kSpellBookSize)) {
            if (book_request_pending() && book_request_->swap && w->from_slot == book_request_->from &&
                w->to_slot == book_request_->to)
                book_request_.reset();
            system(1388, {}, 15); // Swapping Spell Book Scribe slots.
            std::swap(spells_.book[w->from_slot], spells_.book[w->to_slot]);
            book_swap_slot_ = -1;
        }
        break;
    case Op::ColoredText:
        if (auto t = decode_colored_text(p); t && !t->text.empty()) chat(ChatEvent::Kind::Spell, t->text, 0, t->color);
        break;
    case Op::Stamina:
        if (auto s = decode_stamina(p)) {
            spells_.hunger = s->food;
            spells_.thirst = s->water;
            consume_pending_ = false;
            auto_consume();
        }
        break;
    case Op::LinkedReuse:
        // @0x4cf2eb: PcZoneClient_SetLinkedSpellReuseTimer(id, FastTime() - start + end).
        if (auto l = decode_linked_reuse(p))
            game::mechanics::gems::set_linked_spell_reuse_timer(
                spells_.linked_ready, l->timer_id,
                game::mechanics::gems::linked_reuse_ready(static_cast<std::uint32_t>(std::time(nullptr)), l->end_time,
                                                          l->start_time));
        break;
    case Op::DisciplineTimer:
        // @0x4cf2b1: SetDisciplineReuseTimer(id, FastTime() + seconds); the stock array keeps ids 0..19.
        if (auto d = decode_discipline_timer(p); d && d->timer_id < spells_.discipline_ready.size())
            spells_.discipline_ready[d->timer_id] = static_cast<std::uint32_t>(std::time(nullptr)) + d->seconds;
        break;
    default:
        break;
    }
    reconcile_eye_control();
}

void GameConnection::land_spell_on_me(const Action& a, std::int64_t now) {
    static const game::mechanics::GameTables no_tables;
    game::mechanics::LiveState live;
    live.leadership = leadership_bonuses();
    live.trophy_effects = game::mechanics::active_trophy_effect_slots(trophy_tribute_, guild_.guild_id);
    live.drunkenness = drunkenness_;
    live.owner_status = pstatus_.owner_status;
    live.pvp_rules = pvp_rules_;
    live.level = pstatus_.level;
    live.player_id = world_.player_id;
    live.now_ms = now;
    live.vitals = server_ext().character_vitals(*this); // CharacterBase vf6c = Max_Mana: the NMS patch's detour
    live.focus_classes = focus_class_mask();
    game::mechanics::CharacterSheet sheet = game::mechanics::build_sheet(*profile_, inventory_, spells_, live, nullptr, &world_);
    game::mechanics::Character ch(sheet, no_tables, game::mechanics::spell_lookup(*spell_table_));
    game::HitLandingContext ctx;
    ctx.spells = spell_table_.get();
    ctx.world = &world_;
    ctx.spell_state = &spells_;
    ctx.character = &ch;
    ctx.strings = &files_->strings;
    ctx.class_id = rules_class();
    ctx.level = pstatus_.level;
    ctx.mana = static_cast<std::int32_t>(pstatus_.mana);
    ctx.drunkenness = drunkenness_;
    ctx.velocity = velocity_;
    ctx.now_ms = static_cast<std::uint32_t>(now);
    ctx.pvp_rules = pvp_rules_;
    ctx.emu_stacking = emu_stacking_;
    ctx.faded_counter_spas = faded_counter_spas_;
    if (new_zone_) ctx.zone_type = new_zone_->time_type;
    game::ShadowStepWorld step;
    if (shadow_world_ && in_zone_before_exit() && !zone_change_pending_ && !waiting_for_port_ &&
        !server_motion_correction_ && !server_frozen_ && !pstatus_.dead) {
        const auto* spell = spell_table_->get(a.spell_id);
        if (spell && std::find(spell->effect.begin(), spell->effect.end(), 379) != spell->effect.end()) {
            shadow_world_(step);
            if (line_of_sight_) step.line_of_sight = line_of_sight_;
            if (new_zone_) step.underworld = new_zone_->underworld;
            ctx.shadow_world = &step;
        }
    }
    game::HitLandingResult r = game::land_spell(
        game::hit_record(a.source, a.level, a.instrument_mod, a.hit_heading, a.damage, a.unknown31, a.spell_id,
                         a.spell_level),
        ctx);
    log::debug("HitBySpell: spell {} from {} -> {}", a.spell_id, a.source, r.value);
    for (std::size_t i = 0; i < r.chat.size(); ++i)
        chat(ChatEvent::Kind::Spell, std::move(r.chat[i]), 0, i < r.chat_colors.size() ? r.chat_colors[i] : 0);
    for (std::int32_t wave : r.sounds) {
        SoundCue c;
        c.kind = SoundCue::Kind::SpawnWave;
        c.target = world_.player_id;
        c.spell = static_cast<std::uint32_t>(wave);
        presentation_.sound_cues.push_back(c);
    }
    for (int slot : r.removed_buffs) spells_.buffs[static_cast<std::size_t>(slot)] = {};
    if (r.buff_timers_on_hold) spells_.buff_timers_on_hold = true;
    for (const game::PlacedBuff& pb : r.placed_buffs) {
        // The EQ_Affect HitBySpell filled in FindAffectSlot's slot; the server's OP_Buff refreshes it.
        ++spells_.buff_effect_revision;
        game::BuffSlot& b = spells_.buffs[static_cast<std::size_t>(pb.slot)];
        b = {};
        b.spell = pb.spell;
        b.tics = pb.tics;
        b.received_ms = now;
        b.level = pb.level;
        b.caster_id = pb.caster_id;
        b.modifier = pb.modifier;
        b.effect_type = pb.effect_type;
        b.slot_data = pb.slot_data;
        b.counters_known = pb.counters_known;
        log::debug("HitBySpell: spell {} placed in buff slot {}", pb.spell, pb.slot);
    }
    drunkenness_ = r.drunkenness;
    for (std::uint32_t kind : r.position_samples) record_position_sample(kind);
    if (r.shadow_step) apply_server_position(*r.shadow_step, std::nullopt, false, true);
    landing_.velocity_change += r.velocity_change;
    if (r.heading_changed) landing_.heading = r.heading;
    if (r.feigned) {
        // CharacterZoneClient_StopCastAndFeignDeath @0x433b80 (SPA 74: Imitate Death, Death Peace and the
        // like): the bard twist ends, StopSpellCast(0, the casting spell), then ChangePosition(0x73), which lies
        // the player down, stops auto attack and sends OP_SpawnAppearance {me, 14, 115}. EQEmu's SE_FeignDeath
        // only marks the client feigned and sends no appearance, so without this the player stays standing.
        clear_bard_twist();
        stop_current_spell_cast();
        set_stand_state(kStandLying);
    }
}

} // namespace hailstone::net
