#include "assets/item_model_hooks.h"

#include <exception>

#include "core/hook_list.h"
#include "core/log.h"

namespace hailstone::assets {

namespace {

core::HookList<ItemModelSource, 8>& sources() {
    static core::HookList<ItemModelSource, 8> list;
    return list;
}

} // namespace

bool register_item_model_source(const ItemModelSource& source) { return source.find && sources().add(source); }

std::size_t item_model_source_count() { return sources().size(); }

void truncate_item_model_sources_for_tests(std::size_t count) { sources().truncate_for_tests(count); }

std::optional<ExtraItemModel> find_extra_item_model(std::uint32_t number) {
    for (const ItemModelSource& s : sources().entries()) {
        try {
            if (auto model = s.find(number)) return model;
        } catch (const std::exception& e) {
            log::warn("IT{}: an extension's item model failed: {}", number, e.what());
        }
    }
    return std::nullopt;
}

bool has_extra_item_model(std::uint32_t number) {
    for (const ItemModelSource& s : sources().entries()) {
        try {
            if (s.has ? s.has(number) : s.find(number).has_value()) return true;
        } catch (const std::exception& e) {
            log::warn("IT{}: an extension's item model failed: {}", number, e.what());
        }
    }
    return false;
}

std::optional<std::vector<std::byte>> read_extra_item_file(std::string_view name) {
    for (const ItemModelSource& s : sources().entries()) {
        if (!s.read_file) continue;
        try {
            if (auto bytes = s.read_file(name)) return bytes;
        } catch (const std::exception& e) {
            log::warn("{}: an extension's item file failed: {}", name, e.what());
        }
    }
    return std::nullopt;
}

std::vector<ItemGlow> extra_item_glows(std::uint32_t number) {
    for (const ItemModelSource& s : sources().entries()) {
        if (!s.glows) continue;
        try {
            if (auto glows = s.glows(number); !glows.empty()) return glows;
        } catch (const std::exception& e) {
            log::warn("IT{}: an extension's item glows failed: {}", number, e.what());
        }
    }
    return {};
}

HeldKind extra_held_kind(std::uint32_t number) {
    for (const ItemModelSource& s : sources().entries()) {
        if (!s.held_kind) continue;
        try {
            if (const HeldKind k = s.held_kind(number); k != HeldKind::Default) return k;
        } catch (const std::exception& e) {
            log::warn("IT{}: an extension's item kind failed: {}", number, e.what());
        }
    }
    return HeldKind::Default;
}

std::uint32_t try_extra_item_look(std::string_view keys, std::string* why) {
    std::string reason = "no extension tries item looks";
    for (const ItemModelSource& s : sources().entries()) {
        if (!s.try_look) continue;
        try {
            if (const std::uint32_t number = s.try_look(keys, &reason)) return number;
        } catch (const std::exception& e) {
            reason = e.what();
        }
    }
    if (why) *why = reason;
    return 0;
}

} // namespace hailstone::assets
