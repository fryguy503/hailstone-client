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
