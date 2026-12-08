#include "assets/actor_model_hooks.h"

#include <exception>

#include "assets/character.h"
#include "core/hook_list.h"
#include "core/log.h"

namespace hailstone::assets {

namespace {

core::HookList<ActorModelSource, 8>& sources() {
    static core::HookList<ActorModelSource, 8> list;
    return list;
}

} // namespace

bool register_actor_model_source(const ActorModelSource& source) {
    return source.has && source.find && sources().add(source);
}

std::size_t actor_model_source_count() { return sources().size(); }

void truncate_actor_model_sources_for_tests(std::size_t count) { sources().truncate_for_tests(count); }

bool has_extra_actor_model(std::uint32_t race) {
    for (const ActorModelSource& s : sources().entries()) {
        try {
            if (s.has(race)) return true;
        } catch (const std::exception& e) {
            log::warn("race {}: an extension's model failed: {}", race, e.what());
        }
    }
    return false;
}

std::shared_ptr<const CharacterModel> find_extra_actor_model(std::uint32_t race, std::uint8_t gender,
                                                             std::uint8_t texture, std::string_view eq_code) {
    for (const ActorModelSource& s : sources().entries()) {
        try {
            if (auto model = s.find(race, gender, texture, eq_code)) return model;
        } catch (const std::exception& e) {
            log::warn("race {}: an extension's model failed: {}", race, e.what());
        }
    }
    return nullptr;
}

std::optional<std::vector<std::byte>> read_extra_actor_file(std::string_view name) {
    for (const ActorModelSource& s : sources().entries()) {
        if (!s.read_file) continue;
        try {
            if (auto bytes = s.read_file(name)) return bytes;
        } catch (const std::exception& e) {
            log::warn("{}: an extension's model file failed: {}", name, e.what());
        }
    }
    return std::nullopt;
}

std::uint32_t extra_race_like(std::uint32_t race) {
    for (const ActorModelSource& s : sources().entries()) {
        if (!s.like) continue;
        try {
            if (const std::uint32_t like = s.like(race)) return like;
        } catch (const std::exception& e) {
            log::warn("race {}: an extension's race failed: {}", race, e.what());
        }
    }
    return 0;
}

std::string extra_race_name(std::uint32_t race, bool plural) {
    for (const ActorModelSource& s : sources().entries()) {
        if (!s.race_name) continue;
        try {
            if (std::string name = s.race_name(race, plural); !name.empty()) return name;
        } catch (const std::exception& e) {
            log::warn("race {}: an extension's race name failed: {}", race, e.what());
        }
    }
    return {};
}

namespace {

constexpr std::string_view kRaceSoundKindNames[kRaceSoundKinds] = {
    "loop", "idle1", "idle2", "jump", "hit1", "hit2", "hit3", "hit4", "gasp1", "gasp2", "death", "drown", "walk",
    "run", "crouch", "attack1", "attack2", "attack3", "swim", "treadwater", "climb", "sit", "kick", "bash",
    "firebow", "monkattack1", "monkattack2", "monkspecial", "primaryblunt", "primaryslash", "primarystab", "punch",
    "roundhouse", "secondaryblunt", "secondaryslash", "secondarystab", "swimattack", "twohandedblunt",
    "twohandedslash", "twohandedstab", "secondarypunch", "jumpacross", "walkbackwards", "crouchwalk",
};

} // namespace

std::string_view race_sound_kind_name(std::size_t kind) {
    return kind < kRaceSoundKinds ? kRaceSoundKindNames[kind] : std::string_view();
}

std::optional<std::size_t> race_sound_kind(std::string_view name) {
    std::string want(name);
    for (char& c : want)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    for (std::size_t i = 0; i < kRaceSoundKinds; ++i)
        if (kRaceSoundKindNames[i] == want) return i;
    return std::nullopt;
}

std::array<std::vector<std::string>, kRaceSoundKinds> extra_look_sound_files(std::int32_t look) {
    for (const ActorModelSource& s : sources().entries()) {
        if (!s.look_sound_files) continue;
        try {
            auto files = s.look_sound_files(look);
            for (const auto& f : files)
                if (!f.empty()) return files;
        } catch (const std::exception& e) {
            log::warn("look {}: an extension's sounds failed: {}", look, e.what());
        }
    }
    return {};
}

std::optional<ActorSound> find_extra_look_sound(std::int32_t look, std::uint8_t kind, std::uint32_t roll) {
    for (const ActorModelSource& s : sources().entries()) {
        if (!s.look_sound) continue;
        try {
            if (auto sound = s.look_sound(look, kind, roll)) return sound;
        } catch (const std::exception& e) {
            log::warn("look {}: an extension's sound failed: {}", look, e.what());
        }
    }
    return std::nullopt;
}

std::uint64_t extra_race_sound_kinds(std::uint32_t race) {
    for (const ActorModelSource& s : sources().entries()) {
        if (!s.sound_kinds) continue;
        try {
            if (const std::uint64_t kinds = s.sound_kinds(race)) return kinds;
        } catch (const std::exception& e) {
            log::warn("race {}: an extension's sounds failed: {}", race, e.what());
        }
    }
    return 0;
}

std::optional<ActorSound> find_extra_race_sound(std::uint32_t race, std::uint8_t kind, std::uint32_t roll) {
    for (const ActorModelSource& s : sources().entries()) {
        if (!s.sound_kinds || !s.sound) continue;
        try {
            if (s.sound_kinds(race) == 0) continue;
            return s.sound(race, kind, roll);
        } catch (const std::exception& e) {
            log::warn("race {}: an extension's sound failed: {}", race, e.what());
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::shared_ptr<const CharacterModel> find_extra_actor_look(std::int32_t look, const ActorLookTry& how,
                                                            std::uint32_t race, std::string_view eq_code,
                                                            std::string* why) {
    if (why) *why = "no extension gives models by look (the m2 extension is not built in, or not started)";
    for (const ActorModelSource& s : sources().entries()) {
        if (!s.look) continue;
        try {
            if (auto model = s.look(look, how, race, eq_code, why)) return model;
        } catch (const std::exception& e) {
            if (why) *why = e.what();
            log::warn("look {}: an extension's model failed: {}", look, e.what());
        }
    }
    return nullptr;
}

} // namespace hailstone::assets
