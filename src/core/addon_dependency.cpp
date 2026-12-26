#include "core/addon_dependency.h"

#include "core/addon_manifest.h"
#include "core/addon_source.h"
#include "core/ascii_case.h"

namespace hailstone {

namespace {

std::vector<std::string_view> words(std::string_view text) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
        std::size_t j = i;
        while (j < text.size() && text[j] != ' ' && text[j] != '\t') ++j;
        if (j > i) out.push_back(text.substr(i, j - i));
        i = j;
    }
    return out;
}

const AddonNode* find_node(const std::vector<AddonNode>& nodes, std::string_view name) {
    for (const auto& n : nodes)
        if (iequals(n.name, name)) return &n;
    return nullptr;
}

} // namespace

std::optional<AddonDependency> parse_addon_dependency(std::string_view text, bool required) {
    const auto w = words(text);
    if (w.empty() || w.size() > 3 || !addon_name_ok(w[0])) return std::nullopt;
    AddonDependency dep;
    dep.name = std::string(w[0]);
    dep.required = required;
    std::size_t i = 1;
    if (i < w.size()) {
        if (auto v = parse_version(w[i])) {
            dep.min_version = std::move(*v);
            dep.min_version_text = std::string(w[i]);
            ++i;
        }
    }
    if (i < w.size()) {
        // Only GitHub sources are taken, as for a pasted link; the manifest's own form is owner/repo[@tag|#branch].
        auto source = parse_addon_link(w[i]);
        if (!source) return std::nullopt;
        dep.source = addon_source_text(*source);
        ++i;
    }
    if (i != w.size()) return std::nullopt;
    return dep;
}

std::string addon_dependency_text(const AddonDependency& dep) {
    std::string text = dep.name;
    if (dep.min_version) text += " " + dep.min_version_text;
    if (!dep.source.empty()) text += " " + dep.source;
    return text;
}

std::optional<AddonDependencyProblem> addon_dependency_unmet(const AddonDependency& dep,
                                                             const std::vector<AddonNode>& present) {
    const AddonNode* n = find_node(present, dep.name);
    if (!n) return AddonDependencyProblem::Missing;
    if (dep.min_version && (!n->version || compare_versions(*n->version, *dep.min_version) < 0))
        return AddonDependencyProblem::TooOld;
    if (n->switched_off) return AddonDependencyProblem::SwitchedOff;
    return std::nullopt;
}

std::string addon_unmet_text(const AddonDependency& dep, AddonDependencyProblem problem) {
    const std::string wanted = dep.min_version ? dep.name + " " + dep.min_version_text + " or later" : dep.name;
    switch (problem) {
    case AddonDependencyProblem::Missing: return "needs " + wanted + ", which is not installed";
    case AddonDependencyProblem::TooOld: return "needs " + wanted;
    case AddonDependencyProblem::NotRunning: return "needs " + dep.name + ", which is not running";
    case AddonDependencyProblem::Cycle: return "names itself";
    case AddonDependencyProblem::SwitchedOff: return "needs " + dep.name + ", which is switched off in Add-ons";
    }
    return "needs " + wanted;
}

} // namespace hailstone
