// Add-on dependencies (core/addon_dependency.h, docs/addons.md "Dependencies"): the records' words, and what is unmet
// against what is installed. What waits while the client runs is tests/addon_dependency_gate_test.cpp. The manifest's requires and wants records are in
// tests/addon_manifest_test.cpp, installed.txt's in tests/addon_install_test.cpp.

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "core/addon_dependency.h"

using namespace hailstone;

namespace {

AddonDependency dep(const std::string& text, bool required = true) {
    auto d = parse_addon_dependency(text, required);
    REQUIRE(d);
    return *d;
}

AddonNode node(const std::string& name, const char* version) {
    AddonNode n;
    n.name = name;
    if (version) n.version = parse_version(version);
    return n;
}

} // namespace

TEST_CASE("addon_dependency: the record's words") {
    auto d = dep("buffcore");
    CHECK(d.name == "buffcore");
    CHECK_FALSE(d.min_version);
    CHECK(d.source.empty());

    d = dep("buffcore v1.2.0 github.com/owner/buffcore/tree/dev");
    CHECK(d.min_version_text == "v1.2.0");
    CHECK(d.source == "owner/buffcore#dev");
    CHECK(addon_dependency_text(d) == "buffcore v1.2.0 owner/buffcore#dev");
    CHECK(addon_dependency_text(dep(addon_dependency_text(d))) == addon_dependency_text(d));

    CHECK_FALSE(dep("x", false).required);
    for (const char* bad : {"", "  ", "-x", "x 1.0.0 owner/x more", "x owner/x 1.0.0", "x notalink", "x 1.0"})
        CHECK_FALSE(parse_addon_dependency(bad, true));
}

TEST_CASE("addon_dependency: unmet against what is installed") {
    const std::vector<AddonNode> present{node("BuffCore", "1.2.0"), node("byhand", nullptr)};
    CHECK_FALSE(addon_dependency_unmet(dep("buffcore"), present));
    CHECK_FALSE(addon_dependency_unmet(dep("buffcore 1.2.0"), present));
    CHECK_FALSE(addon_dependency_unmet(dep("buffcore 1.2.0-beta"), present));
    CHECK(addon_dependency_unmet(dep("buffcore 1.3.0"), present) == AddonDependencyProblem::TooOld);
    CHECK(addon_dependency_unmet(dep("other"), present) == AddonDependencyProblem::Missing);
    // One put in by hand has no version: it meets a record that asks for none.
    CHECK_FALSE(addon_dependency_unmet(dep("byhand"), present));
    CHECK(addon_dependency_unmet(dep("byhand 0.0.1"), present) == AddonDependencyProblem::TooOld);

    CHECK(addon_unmet_text(dep("buffcore 1.3.0"), AddonDependencyProblem::TooOld) == "needs buffcore 1.3.0 or later");
    CHECK(addon_unmet_text(dep("other"), AddonDependencyProblem::Missing) == "needs other, which is not installed");
}

TEST_CASE("addon_dependency: a switched-off one is there, but not met") {
    std::vector<AddonNode> present{node("buffcore", "1.2.0")};
    present[0].switched_off = true;
    CHECK(addon_dependency_unmet(dep("buffcore"), present) == AddonDependencyProblem::SwitchedOff);
    // TooOld comes first: an update is offered for it, and switching on would not meet it.
    CHECK(addon_dependency_unmet(dep("buffcore 1.3.0"), present) == AddonDependencyProblem::TooOld);
    CHECK(addon_unmet_text(dep("buffcore"), AddonDependencyProblem::SwitchedOff) ==
          "needs buffcore, which is switched off in Add-ons");
    present[0].switched_off = false;
    CHECK_FALSE(addon_dependency_unmet(dep("buffcore"), present));
}
