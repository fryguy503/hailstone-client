// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// MacroQuest's buff search, the text FindBuff takes (${Me.FindBuff[id 1234]}, "detspa hp and spa mana",
// "name \"Spell Name\"", "not (cat 42 or caster =Bob)"). Ported from MacroQuest (GPL-2.0, THIRD_PARTY.md):
// InternalBuffEvaluate and its terms (src/main/MQ2Spells.cpp), the predicates of src/main/MQ2SpellSearch.h, the
// grouping lexer of include/mq/base/SimpleLexer.h and tokenize_args (include/mq/base/String.h).
//
// Terms: spa N|NAME (the effect, an increase for the SPAs that can go either way), detspa N|NAME (a decrease),
// cat N|NAME, subcat N|NAME, class N|NAME (a class that can cast it), id N, name [=]TEXT, caster [=]NAME|SPAWNID;
// joined by `and` / `or` (left to right, no precedence), `not` before a term, ( ) to group. Keywords take any case.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace hailstone::game { struct SpellData; }

namespace hailstone::mq {

// What a search reads of one buff slot. `spell` is null for an empty slot or a spell the table lacks.
struct BuffFacts {
    std::uint32_t spell_id = 0;
    const game::SpellData* spell = nullptr;
    std::string_view caster; // as the buff window shows it; empty when unknown
};

using BuffPredicate = std::function<bool(const BuffFacts&)>;

struct BuffSearchEnv {
    // caster N: the name of spawn N (nullopt: no such spawn, which matches nothing, as in MQ).
    std::function<std::optional<std::string>(std::uint32_t id)> spawn_name;
};

// The search as a predicate; a text MQ cannot parse matches nothing (MQ prints the parse error; `error` gets it).
BuffPredicate parse_buff_search(std::string_view text, const BuffSearchEnv& env, std::string* error = nullptr);

// MQ's GetSPAFromName (-1 for none) and GetSpellCategoryFromName (0 for none): the names any case.
int spa_from_name(std::string_view name);
int spell_category_from_name(std::string_view name);

// MQ's HasSPA(spell, spa, increase): the spell's first slot of that effect, and for an effect that can go either way
// whether its base is an increase (HP, mana, movement: above 0; haste: above 100; damage shields: below 0) or not.
bool spell_has_spa(const game::SpellData& spell, int spa, bool increase);

// MQ's IsSpellUsableForClass: a class of the mask (bit = class id, 0..15) whose level for the spell is not 255; a
// mask of 0 is any class.
bool spell_usable_for_class(const game::SpellData& spell, std::uint32_t mask);

} // namespace hailstone::mq
