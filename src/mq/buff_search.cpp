// SPDX-License-Identifier: GPL-2.0-only
// MacroQuest's buff search (mq/buff_search.h), ported from MacroQuest (GPL-2.0, THIRD_PARTY.md):
// src/main/MQ2Spells.cpp (InternalBuffEvaluate, HasSPA, GetPlayerClass, IsSpellUsableForClass, GetSPAFromName,
// GetSpellCategoryFromName), src/main/MQ2SpellSearch.h, include/mq/base/SimpleLexer.h and include/mq/base/String.h
// (tokenize_args, strip_quotes, GetIntFromString).
#include "mq/buff_search.h"

#include <array>
#include <charconv>
#include <memory>
#include <vector>

#include "game/spa_ids.h"
#include "game/spells.h"
#include "mq/tlo.h" // iequals, icontains

namespace hailstone::mq {

namespace {

struct NameId {
    std::string_view name;
    int id;
};

constexpr NameId kSpaNames[] = {
#define HAILSTONE_SPA_NAME(name, id) {name, id},
#define HAILSTONE_SPELLCAT_NAME(name, id)
#include "mq/spell_search_names.inc"
#undef HAILSTONE_SPA_NAME
#undef HAILSTONE_SPELLCAT_NAME
};

constexpr NameId kCategoryNames[] = {
#define HAILSTONE_SPA_NAME(name, id)
#define HAILSTONE_SPELLCAT_NAME(name, id) {name, id},
#include "mq/spell_search_names.inc"
#undef HAILSTONE_SPA_NAME
#undef HAILSTONE_SPELLCAT_NAME
};

// MQ's ClassInfo 1..16: its legacy Name, LongName and ShortName (GetPlayerClass takes any of them, the legacy one
// with a deprecation warning).
struct ClassNames {
    std::string_view legacy, long_name, short_name;
};
constexpr std::array<ClassNames, 16> kClassNames{{
    {"Warrior", "Warrior", "war"},           {"Cleric", "Cleric", "clr"},       {"Paladin", "Paladin", "pal"},
    {"Ranger", "Ranger", "rng"},             {"Shadowknight", "Shadow Knight", "shd"},
    {"Druid", "Druid", "dru"},               {"Monk", "Monk", "mnk"},           {"Bard", "Bard", "brd"},
    {"Rogue", "Rogue", "rog"},               {"Shaman", "Shaman", "shm"},       {"Necromancer", "Necromancer", "nec"},
    {"Wizard", "Wizard", "wiz"},             {"Mage", "Magician", "mag"},       {"Enchanter", "Enchanter", "enc"},
    {"Beastlord", "Beastlord", "bst"},       {"Berserker", "Berserker", "ber"},
}};

// MQ's GetIntFromString: from_chars over the trimmed text, the fallback when nothing reads (a number may be followed
// by anything).
int int_from_string(std::string_view text, int fallback) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    int out = fallback;
    std::from_chars(text.data(), text.data() + text.size(), out);
    return out;
}

// MQ's MaybeExactCompare: "=text" the whole text in any case, else the text anywhere in it, any case; an empty
// needle only an empty text.
bool maybe_exact(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return haystack.empty();
    if (needle.front() == '=') return iequals(haystack, needle.substr(1));
    return icontains(haystack, needle);
}

int player_class(std::string_view name) {
    for (std::size_t i = 0; i < kClassNames.size(); ++i)
        if (iequals(kClassNames[i].short_name, name) || iequals(kClassNames[i].long_name, name)) return static_cast<int>(i) + 1;
    for (std::size_t i = 0; i < kClassNames.size(); ++i)
        if (iequals(kClassNames[i].legacy, name)) return static_cast<int>(i) + 1;
    return 0;
}

// MQ's IsSpellUsableForClass: a class in the mask whose level for the spell is not 255 (classes 0..15 of the mask's
// bits; a mask of 0 is any).
bool usable_for_class(const game::SpellData* s, std::uint32_t mask) { return s && spell_usable_for_class(*s, mask); }

// tokenize_args: words split by spaces and tabs not in quotes (a backslash keeps one), a ${...} kept whole, and a
// word's own quotes stripped when it is quoted with the quote it opened. Views into `line`.
std::vector<std::string_view> tokenize_args(std::string_view line) {
    std::vector<std::string_view> args;
    const auto strip_quotes = [](std::string_view t, char quote) {
        if (!t.empty() && t.front() == quote && t.back() == quote && t.size() >= 2) return t.substr(1, t.size() - 2);
        return t;
    };
    std::size_t s = 0;
    while (s < line.size() && (line[s] == ' ' || line[s] == '\t')) ++s;
    if (s >= line.size()) return args;
    std::size_t d = s;
    char quote = '\0', lastquote = '\0';
    while (s < line.size()) {
        const char c = line[s];
        const bool escaped = s > 0 && line[s - 1] == '\\';
        if ((c == ' ' || c == '\t') && quote == '\0' && !escaped) {
            args.push_back(strip_quotes(line.substr(d, s - d), lastquote));
            lastquote = '\0';
            while (s < line.size() && (line[s] == ' ' || line[s] == '\t')) ++s;
            d = s;
        } else if ((c == '"' || c == '\'') && (quote == c || quote == '\0') && !escaped) {
            if (quote == '\0') quote = lastquote = c;
            else quote = '\0';
            ++s;
        } else if (c == '{' && s > 0 && line[s - 1] == '$') {
            int depth = 1;
            bool in_quote = false;
            ++s;
            for (; depth > 0 && s < line.size(); ++s) {
                if (in_quote) {
                    if (line[s] == '"' && s + 1 < line.size() && (line[s + 1] == ']' || line[s + 1] == ',')) in_quote = false;
                } else if (line[s] == '}') {
                    --depth;
                } else if (line[s] == '{') {
                    ++depth;
                } else if (s + 1 < line.size() && line[s + 1] == '"' && (line[s] == '[' || line[s] == ',')) {
                    in_quote = true;
                }
            }
        } else {
            ++s;
        }
    }
    if (d < line.size()) args.push_back(strip_quotes(line.substr(d), lastquote));
    return args;
}

// SimpleLexer::explode: a word's leading '(' and trailing ')' become words of their own.
std::vector<std::string_view> explode(std::string_view line) {
    std::vector<std::string_view> out;
    for (std::string_view t : tokenize_args(line)) {
        if (t.empty()) continue;
        if (t.front() == '(') {
            out.push_back(t.substr(0, 1));
            if (t.size() > 1) out.push_back(t.substr(1));
        } else if (t.back() == ')') {
            out.push_back(t.substr(0, t.size() - 1));
            if (t.size() > 1) out.push_back(t.substr(t.size() - 1));
        } else {
            out.push_back(t);
        }
    }
    return out;
}

enum class Kind { Open, Close, Term, And, Or, Not };

std::optional<Kind> keyword(std::string_view w) {
    if (w == "(") return Kind::Open;
    if (w == ")") return Kind::Close;
    for (std::string_view t : {"spa", "detspa", "cat", "subcat", "class", "id", "name", "caster"})
        if (iequals(w, t)) return Kind::Term;
    if (iequals(w, "and")) return Kind::And;
    if (iequals(w, "or")) return Kind::Or;
    if (iequals(w, "not")) return Kind::Not;
    return std::nullopt;
}

struct ParseError {
    std::string message;
};

class Parser {
public:
    Parser(std::string_view line, const BuffSearchEnv& env) : words_(explode(line)), env_(env) {}

    BuffPredicate run(std::string* error) {
        std::size_t at = 0;
        BuffPredicate p = lexer(at, error);
        return p ? p : nothing();
    }

private:
    static BuffPredicate nothing() {
        return [](const BuffFacts&) { return false; };
    }

    // The term's argument: the text from its first word to the end of its last, as MQ's concat_view (quotes a word
    // had stripped stay stripped only when it is the one word).
    std::string arg_text(const std::vector<std::string_view>& args) const {
        const char* begin = args.front().data();
        const char* end = args.back().data() + args.back().size();
        return std::string(begin, static_cast<std::size_t>(end - begin));
    }

    BuffPredicate term(std::string_view name, std::string arg) const {
        if (iequals(name, "spa") || iequals(name, "detspa")) {
            const bool increase = iequals(name, "spa");
            int spa = int_from_string(arg, -1);
            if (spa < 0) spa = spa_from_name(arg);
            return [spa, increase](const BuffFacts& b) { return b.spell && spell_has_spa(*b.spell, spa, increase); };
        }
        if (iequals(name, "cat") || iequals(name, "subcat")) {
            const bool sub = iequals(name, "subcat");
            int cat = int_from_string(arg, 0);
            if (cat == 0) cat = spell_category_from_name(arg);
            // MQ's GetSpellCategory / GetSpellSubcategory (a trigger's parent's for a spell that cannot be scribed,
            // which the emulator build never has): 0 for no spell.
            return [cat, sub](const BuffFacts& b) {
                const int have = b.spell ? (sub ? b.spell->subcategory : b.spell->category) : 0;
                return have == cat;
            };
        }
        if (iequals(name, "class")) {
            int cls = int_from_string(arg, 0);
            if (cls == 0) cls = player_class(arg);
            const std::uint32_t mask = cls >= 0 && cls < 32 ? 1u << cls : 0u;
            return [mask](const BuffFacts& b) { return usable_for_class(b.spell, mask); };
        }
        if (iequals(name, "id")) {
            const auto id = static_cast<std::uint32_t>(int_from_string(arg, 0));
            return [id](const BuffFacts& b) { return b.spell_id == id; };
        }
        if (iequals(name, "name")) {
            return [arg](const BuffFacts& b) {
                // GetSpellNameByID: "Unknown Spell" for an id the table lacks
                const std::string_view n = b.spell && !b.spell->name.empty() ? std::string_view(b.spell->name) : "Unknown Spell";
                return maybe_exact(n, arg);
            };
        }
        // caster: a number is a spawn id, matched by that spawn's name (nothing when there is no such spawn)
        const int id = int_from_string(arg, -1);
        std::string who = arg;
        if (id >= 0) {
            auto n = env_.spawn_name ? env_.spawn_name(static_cast<std::uint32_t>(id)) : std::nullopt;
            if (!n) return nothing();
            who = std::move(*n);
        }
        return [who](const BuffFacts& b) { return maybe_exact(b.caster, who); };
    }

    // SimpleLexer::lexer: words up to a ')' or the end; a term's arguments are the words up to the next keyword.
    BuffPredicate lexer(std::size_t& at, std::string* error) {
        BuffPredicate parsed = nothing();
        std::optional<Kind> reducer;
        bool modifier = false;
        std::optional<std::string_view> current_term;
        std::vector<std::string_view> args;
        auto eval = [&](BuffPredicate&& r) {
            if (modifier) {
                r = [inner = std::move(r)](const BuffFacts& b) { return !inner(b); };
                modifier = false;
            }
            if (reducer) {
                if (*reducer == Kind::And)
                    parsed = [a = std::move(parsed), c = std::move(r)](const BuffFacts& b) { return a(b) && c(b); };
                else
                    parsed = [a = std::move(parsed), c = std::move(r)](const BuffFacts& b) { return a(b) || c(b); };
                reducer.reset();
            } else {
                parsed = std::move(r);
            }
        };
        auto fail = [&](std::string message) -> BuffPredicate {
            if (error && error->empty()) *error = std::move(message);
            failed_ = true;
            return nullptr;
        };
        while (at < words_.size() && words_[at] != ")") {
            const std::string_view w = words_[at];
            if (const auto k = keyword(w)) {
                if (current_term) {
                    if (args.empty()) return fail("Parse error: no arguments provided to term.");
                    eval(term(*current_term, arg_text(args)));
                    args.clear();
                    current_term.reset();
                } else if (!args.empty()) {
                    return fail("Parse error on term " + std::string(w) + ".");
                }
                if (*k == Kind::Open) {
                    BuffPredicate inner = lexer(++at, error);
                    if (failed_) return nullptr;
                    eval(std::move(inner));
                    if (at >= words_.size()) return fail("Parse error: unbalanced grouping");
                } else if (*k == Kind::Term) {
                    current_term = w;
                } else if (*k == Kind::And || *k == Kind::Or) {
                    reducer = *k;
                } else if (*k == Kind::Not) {
                    modifier = true;
                }
            } else {
                args.push_back(w);
            }
            ++at;
        }
        if (current_term) {
            if (args.empty()) return fail("Parse error: no arguments provided to term.");
            eval(term(*current_term, arg_text(args)));
        } else if (!args.empty()) {
            return fail("Parse error on last term.");
        } else if (modifier || reducer) {
            return fail("Parse error: dangling keyword.");
        }
        return parsed;
    }

    std::vector<std::string_view> words_;
    const BuffSearchEnv& env_;
    bool failed_ = false;
};

} // namespace

bool spell_usable_for_class(const game::SpellData& s, std::uint32_t mask) {
    if (mask == 0) return true;
    for (std::uint8_t n = 0; n < 16; ++n)
        if ((mask & (1u << n)) && s.level_needed(n) != 255) return true;
    return false;
}

int spa_from_name(std::string_view name) {
    for (const auto& n : kSpaNames)
        if (iequals(n.name, name)) return n.id;
    return -1;
}

int spell_category_from_name(std::string_view name) {
    for (const auto& n : kCategoryNames)
        if (iequals(n.name, name)) return n.id;
    return 0;
}

bool spell_has_spa(const game::SpellData& spell, int spa, bool increase) {
    std::optional<std::int32_t> base;
    for (std::size_t i = 0; i < spell.effect.size(); ++i)
        if (spell.effect[i] == spa) {
            base = spell.base[i];
            break;
        }
    if (!base) return false;
    switch (spa) {
    case game::SPA_HP:
    case game::SPA_MANA:
    case game::SPA_MOVEMENT_RATE: return (!increase && *base < 0) || (increase && *base > 0);
    case game::SPA_HASTE: return (!increase && *base < 100) || (increase && *base > 100);
    case game::SPA_DAMAGE_SHIELD:
    case game::SPA_IRONMAIDEN: return (!increase && *base > 0) || (increase && *base < 0);
    default: return true;
    }
}

BuffPredicate parse_buff_search(std::string_view text, const BuffSearchEnv& env, std::string* error) {
    Parser p(text, env);
    return p.run(error);
}

} // namespace hailstone::mq
