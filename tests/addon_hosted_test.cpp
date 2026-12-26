// Hosted add-ons (docs/addons.md "Hosted add-ons"): the manifest's host, slot and hosts records, the platform package
// taken before "any", a .NET assembly told from native code by its header, and a hosted add-on installed into, kept in
// and removed from its host plugin's slot; and a plugin's bundled folders (`bundles`), whose libraries are sorted the
// same way.

#include <doctest/doctest.h>

#include <span>

#include "addon_test_util.h"
#include "app/addon_hosted.h"
#include "app/addon_install.h"
#include "core/addon_manifest.h"
#include "core/binary_header.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::app;
using namespace hailstone::addon_test;
namespace fs = std::filesystem;

namespace {

std::optional<AddonManifest> parse(const std::string& text, std::string* why = nullptr) {
    return parse_addon_manifest(text, why);
}

// A hosted add-on's manifest: its packages for "any" and, when `platform` is given, for that platform too.
std::string hosted_text(const std::string& extra, const std::string& platform = {}) {
    std::string text = manifest_for("e3", "hosted", "1.0.0", "none", "any", "x", "e3-any.zip", extra);
    if (!platform.empty()) text += "package " + platform + " 1 " + to_hex(sha256(std::string("y"))) + " e3-p.zip\n";
    return text;
}

AddonManifest hosted(const std::string& extra = "host hsmono\nslot apps\n", const std::string& platform = {}) {
    std::string why;
    auto m = parse(hosted_text(extra, platform), &why);
    REQUIRE_MESSAGE(m, why);
    return *m;
}

// Installs the plugin hsmono, offering `hosts` ("apps managed,native" ...).
void install_host(const fs::path& dir, const std::vector<std::string>& hosts, const std::string& version = "1.0.0") {
    std::string extra;
    for (const auto& h : hosts) extra += "hosts " + h + "\n";
    std::string why;
    auto m = parse(manifest_for("hsmono", "plugin", version, "read,ui", this_platform(), "x", "p.zip", extra), &why);
    REQUIRE_MESSAGE(m, why);
    const fs::path zip = dir / "host.zip";
    put_file(zip, zip_of({{"hsmono" + lib_ext(), library_for(this_platform())}, {"hsmono.ini", "[hsmono]\n"}}));
    auto files = unpack_addon(dir, *m, zip, this_platform(), &why);
    REQUIRE_MESSAGE(files, why);
    InstalledAddon a;
    a.name = m->name;
    a.kind = m->kind;
    a.source = "owner/hsmono";
    a.version = m->version_text;
    a.caps = plugin::kCapRead | plugin::kCapUi;
    a.hosts = m->hosts;
    a.files = std::move(*files);
    REQUIRE_MESSAGE(apply_addon(dir, a, &why), why);
}

std::optional<std::vector<AddonFile>> unpack(const fs::path& dir, const AddonManifest& m,
                                             const std::map<std::string, std::string>& files, std::string* why) {
    const fs::path zip = dir / "hosted.zip";
    put_file(zip, zip_of(files));
    return unpack_addon(dir, m, zip, this_platform(), why);
}

InstalledAddon record(const AddonManifest& m, std::vector<AddonFile> files) {
    InstalledAddon a;
    a.name = m.name;
    a.kind = m.kind;
    a.source = "owner/e3";
    a.version = m.version_text;
    a.host = m.host->name;
    a.slot = m.slot;
    a.files = std::move(files);
    return a;
}

} // namespace

TEST_CASE("addon_hosted: the manifest names a host and a slot, and a plugin offers slots") {
    const AddonManifest m = hosted("requires buffcore\nhost hsmono 10.2.0 owner/hsmono\nslot apps\n");
    CHECK(m.kind == AddonKind::Hosted);
    REQUIRE(m.host);
    CHECK(m.host->name == "hsmono");
    CHECK(m.host->min_version_text == "10.2.0");
    CHECK(m.slot == "apps");
    CHECK(m.caps.empty());
    // The host is a requires, first, wherever its record is.
    REQUIRE(m.dependencies.size() == 2);
    CHECK(m.dependencies[0].name == "hsmono");
    CHECK(m.dependencies[0].required);
    CHECK(m.dependencies[1].name == "buffcore");

    std::string why;
    auto host = parse(manifest_for("hsmono", "plugin", "1.0.0", "read", "linux-x64", "x", "p.zip",
                                   "hosts apps managed,native\nhosts extras native\n"),
                      &why);
    REQUIRE_MESSAGE(host, why);
    REQUIRE(host->hosts.size() == 2);
    CHECK(host->hosts[0].slot == "apps");
    CHECK(host->hosts[0].managed);
    CHECK(host->hosts[0].native);
    CHECK_FALSE(host->hosts[1].managed);
    CHECK(addon_host_slot(host->hosts, "APPS") == &host->hosts[0]);
    CHECK(addon_host_slot(host->hosts, "other") == nullptr);
    CHECK(addon_host_slot_text(host->hosts[0]) == "apps managed,native");
    CHECK(addon_host_slot_text(host->hosts[1]) == "extras native");

    struct Case {
        std::string text;
        const char* why;
    };
    const std::string plugin = manifest_for("p", "plugin", "1.0.0", "read", "linux-x64", "x", "p.zip");
    const std::string script = manifest_for("s", "script", "1.0.0", "read", "any", "x", "s.zip");
    for (const Case& c : std::vector<Case>{
             {hosted_text("slot apps\n"), "names its host"},
             {hosted_text("host hsmono\n"), "names its host"},
             {manifest_for("e3", "hosted", "1.0.0", "read", "any", "x", "e.zip", "host h\nslot s\n"), "caps none"},
             {hosted_text("host hsmono\nhost other\nslot apps\n"), "bad host"},
             {hosted_text("host hsmono\nslot apps\nslot other\n"), "bad slot"},
             {hosted_text("host hsmono\nslot ../up\n"), "bad slot"},
             {hosted_text("host e3\nslot apps\n"), "itself"},
             {hosted_text("host hsmono\nrequires hsmono\nslot apps\n"), "again"},
             {hosted_text("requires hsmono\nhost hsmono\nslot apps\n"), "again"},
             {plugin + "host hsmono\n", "only a hosted"},
             {plugin + "slot apps\n", "only a hosted"},
             {script + "hosts apps managed\n", "only a plugin"},
             {plugin + "hosts apps\n", "bad hosts"},
             {plugin + "hosts apps managed,lua\n", "bad hosts"},
             {plugin + "hosts apps managed,managed\n", "bad hosts"},
             {plugin + "hosts apps managed\nhosts APPS native\n", "repeats the slot"},
             {plugin + "hosts a managed\nhosts b managed\nhosts c managed\nhosts d managed\nhosts e managed\n",
              "too many slots"},
         }) {
        CAPTURE(c.text);
        CHECK_FALSE(parse(c.text, &why));
        CHECK_MESSAGE(why.find(c.why) != std::string::npos, why);
    }
}

TEST_CASE("addon_hosted: a hosted add-on's own platform's package is taken before \"any\"") {
    const AddonManifest both = hosted("host hsmono\nslot apps\n", "linux-x64");
    REQUIRE(addon_package_to_install(both, "linux-x64"));
    CHECK(addon_package_to_install(both, "linux-x64")->platform == "linux-x64");
    REQUIRE(addon_package_to_install(both, "windows-x64"));
    CHECK(addon_package_to_install(both, "windows-x64")->platform == "any");
    CHECK(addon_package_to_install(both, "")->platform == "any");

    // The other kinds as before: a plugin only its own platform's, a script only "any".
    auto plugin = parse(manifest_for("p", "plugin", "1.0.0", "read", "linux-x64", "x", "p.zip"));
    REQUIRE(plugin);
    CHECK(addon_package_to_install(*plugin, "linux-x64"));
    CHECK_FALSE(addon_package_to_install(*plugin, "windows-x64"));
    auto script = parse(manifest_for("s", "script", "1.0.0", "read", "any", "x", "s.zip"));
    REQUIRE(script);
    CHECK(addon_package_to_install(*script, "windows-x64")->platform == "any");
}

TEST_CASE("addon_hosted: a .NET assembly of IL alone is told from native code by its header") {
    const std::string il = managed_assembly();
    const BinaryHeader h = read_binary_header(std::as_bytes(std::span(il.data(), il.size())));
    CHECK(h.format == BinaryFormat::Pe);
    CHECK(h.library);
    CHECK(h.managed);

    const std::string mixed = managed_assembly(false);
    CHECK_FALSE(read_binary_header(std::as_bytes(std::span(mixed.data(), mixed.size()))).managed);
    for (const char* platform : {"windows-x64", "linux-x64", "macos-arm64"}) {
        const std::string native = library_for(platform);
        CHECK_FALSE(read_binary_header(std::as_bytes(std::span(native.data(), native.size()))).managed);
    }
    // A CLI header past the end of the file, or a section that does not hold it, is not read.
    std::string cut = il.substr(0, 0x210);
    CHECK_FALSE(read_binary_header(std::as_bytes(std::span(cut.data(), cut.size()))).managed);
    std::string moved = il;
    moved[0x98 + 0xe0 + 12 + 1] = 0x40; // the section at 0x4000: the CLI header's RVA is in none
    CHECK_FALSE(read_binary_header(std::as_bytes(std::span(moved.data(), moved.size()))).managed);
}

TEST_CASE("addon_hosted: what a hosted package may hold is what its host's slot takes") {
    if (this_platform().empty()) return; // a platform with no plugin builds
    test::ScratchDir dir("addon_hosted_unpack");
    std::string why;
    const AddonManifest any = hosted();
    // No host yet.
    CHECK_FALSE(unpack(dir.path(), any, {{"E3.dll", managed_assembly()}}, &why));
    CHECK_MESSAGE(why.find("install hsmono") != std::string::npos, why);

    install_host(dir.path(), {"apps managed"});
    auto files = unpack(dir.path(), any,
                        {{"E3.dll", managed_assembly()},
                         {"Dapper.dll", managed_assembly()},
                         {"E3.dll.config", "<configuration/>"},
                         {"data/zones.txt", "x"}},
                        &why);
    REQUIRE_MESSAGE(files, why);
    CHECK(files->size() == 4);

    const std::string native = "libs/64bit/sqlite3" + lib_ext();
    struct Case {
        std::map<std::string, std::string> files;
        const char* why;
    };
    for (const Case& c : std::vector<Case>{
             {{{native, library_for(this_platform())}}, "native code"},
             {{{"E3.dll", managed_assembly(false)}}, "native code"},
             {{{"E3.dll", managed_assembly()}, {"E3Discord.exe", program_for("windows-x64")}}, "no programs"},
             {{{"E3.dll", managed_assembly()}, {"run.sh", "#!/bin/sh\n"}}, "no programs"},
             {{{"E3.dll", managed_assembly()}, {"init.lua", "return 1\n"}}, "no Lua"},
             {{{"E3.dll", managed_assembly()}, {"e3.DLL", managed_assembly()}}, "twice"},
         }) {
        std::string names;
        for (const auto& [n, _] : c.files) names += n + " ";
        CAPTURE(names);
        CHECK_FALSE(unpack(dir.path(), any, c.files, &why));
        CHECK_MESSAGE(why.find(c.why) != std::string::npos, why);
    }

    // A slot the host does not offer.
    CHECK_FALSE(unpack(dir.path(), hosted("host hsmono\nslot other\n"), {{"E3.dll", managed_assembly()}}, &why));
    CHECK_MESSAGE(why.find("does not take add-ons in other") != std::string::npos, why);
}

TEST_CASE("addon_hosted: native code only from a platform's own package, into a slot that takes it") {
    if (this_platform().empty()) return;
    test::ScratchDir dir("addon_hosted_native");
    std::string why;
    const std::string native = "libs/64bit/sqlite3" + lib_ext();
    const std::string other = this_platform().starts_with("linux") ? "windows-x64" : "linux-x64";
    const AddonManifest own = hosted("host hsmono\nslot apps\n", this_platform());

    install_host(dir.path(), {"apps managed"});
    CHECK_FALSE(unpack(dir.path(), own, {{native, library_for(this_platform())}}, &why));
    CHECK_MESSAGE(why.find("takes none") != std::string::npos, why);

    install_host(dir.path(), {"apps managed,native"}, "1.1.0");
    auto files = unpack(dir.path(), own, {{"E3.dll", managed_assembly()}, {native, library_for(this_platform())}}, &why);
    REQUIRE_MESSAGE(files, why);
    CHECK(files->size() == 2);
    CHECK_FALSE(unpack(dir.path(), own, {{native, library_for(other)}}, &why));
    CHECK_MESSAGE(why.find("not a library for") != std::string::npos, why);
    // Only native: no .NET assemblies.
    install_host(dir.path(), {"apps native"}, "1.2.0");
    CHECK_FALSE(unpack(dir.path(), own, {{"E3.dll", managed_assembly()}}, &why));
    CHECK_MESSAGE(why.find(".NET assembly") != std::string::npos, why);
}

TEST_CASE("addon_hosted: installed in its host's slot, kept there, and removed before its host") {
    if (this_platform().empty()) return;
    test::ScratchDir dir("addon_hosted_install");
    std::string why;
    install_host(dir.path(), {"apps managed"});
    const AddonManifest m = hosted();
    auto files = unpack(dir.path(), m, {{"E3.dll", managed_assembly()}, {"E3.dll.config", "<configuration/>"}}, &why);
    REQUIRE_MESSAGE(files, why);
    REQUIRE_MESSAGE(apply_addon(dir.path(), record(m, *files), &why), why);
    const fs::path folder = dir.path() / "plugins" / "hsmono" / "apps" / "e3";
    CHECK(fs::is_regular_file(folder / "E3.dll"));
    CHECK(fs::is_regular_file(folder / "E3.dll.config"));
    CHECK(fs::is_regular_file(dir.path() / "plugins" / "hsmono" / ("hsmono" + lib_ext())));

    // installed.txt keeps the host's slots and the hosted add-on's place.
    const auto installed = read_installed_addons(dir.path());
    const InstalledAddon* e3 = find_addon(installed, "e3");
    REQUIRE(e3);
    CHECK(e3->kind == AddonKind::Hosted);
    CHECK(e3->host == "hsmono");
    CHECK(e3->slot == "apps");
    CHECK(addon_folder(dir.path(), *e3) == folder);
    CHECK(addon_owns_folder(dir.path(), "plugins/hsmono/apps/e3"));
    CHECK(modified_addon_files(dir.path(), *e3).empty());
    const InstalledAddon* host = find_addon(installed, "hsmono");
    REQUIRE(host);
    REQUIRE(host->hosts.size() == 1);
    CHECK(host->hosts[0].slot == "apps");
    CHECK(host->hosts[0].managed);
    CHECK_FALSE(host->hosts[0].native);
    // Nothing of it is a script's or a plugin's for the capability ceilings: the client loads none of it.
    for (const auto& c : addon_ceilings(installed, dir.path())) CHECK(c.addon_name != "e3");

    // The host's per-character copies stay the player's.
    put_file(folder / "characters" / "Rekka" / "E3.dll", managed_assembly());

    // A host update keeps the slot; one that drops it waits until the hosted add-on is removed.
    install_host(dir.path(), {"apps managed,native"}, "1.1.0");
    CHECK(fs::is_regular_file(folder / "E3.dll"));
    {
        auto dropped = parse(manifest_for("hsmono", "plugin", "2.0.0", "read,ui", this_platform(), "x", "p.zip"));
        REQUIRE(dropped);
        const fs::path zip = dir.path() / "host2.zip";
        put_file(zip, zip_of({{"hsmono" + lib_ext(), library_for(this_platform())}}));
        auto host_files = unpack_addon(dir.path(), *dropped, zip, this_platform(), &why);
        REQUIRE_MESSAGE(host_files, why);
        InstalledAddon a = *find_addon(read_installed_addons(dir.path()), "hsmono");
        a.version = "2.0.0";
        a.hosts.clear();
        a.files = std::move(*host_files);
        CHECK_FALSE(apply_addon(dir.path(), a, &why));
        CHECK_MESSAGE(why.find("no longer takes add-ons in apps") != std::string::npos, why);
    }

    // The host is not removed while e3 is in it.
    CHECK_FALSE(remove_addon(dir.path(), "hsmono", &why));
    CHECK_MESSAGE(why.find("remove e3 first") != std::string::npos, why);
    REQUIRE_MESSAGE(remove_addon(dir.path(), "e3", &why), why);
    CHECK_FALSE(fs::exists(folder / "E3.dll"));
    CHECK(fs::is_regular_file(folder / "characters" / "Rekka" / "E3.dll"));
    REQUIRE_MESSAGE(remove_addon(dir.path(), "hsmono", &why), why);
    CHECK(read_installed_addons(dir.path()).empty());
}

TEST_CASE("addon_hosted: why one cannot go in its host now") {
    if (this_platform().empty()) return;
    test::ScratchDir dir("addon_hosted_problem");
    const AddonManifest m = hosted("host hsmono 1.1.0\nslot apps\n");
    CHECK(hosted_addon_problem(dir.path(), {}, m).find("install hsmono") != std::string::npos);
    install_host(dir.path(), {"apps managed"});
    auto installed = read_installed_addons(dir.path());
    CHECK(hosted_addon_problem(dir.path(), installed, m).find("1.1.0 or later") != std::string::npos);
    install_host(dir.path(), {"apps managed"}, "1.1.0");
    installed = read_installed_addons(dir.path());
    CHECK(hosted_addon_problem(dir.path(), installed, m).empty());
    CHECK(hosted_addon_problem(dir.path(), installed, hosted("host hsmono\nslot other\n")).find("does not take") !=
          std::string::npos);
    // A folder of its name put there by hand (any case) is in the way; an empty one is not.
    fs::create_directories(dir.path() / "plugins" / "hsmono" / "apps" / "E3");
    CHECK(hosted_addon_problem(dir.path(), installed, m).empty());
    put_file(dir.path() / "plugins" / "hsmono" / "apps" / "E3" / "E3.dll", managed_assembly());
    CHECK(hosted_addon_problem(dir.path(), installed, m).find("installed by hand") != std::string::npos);
    // A plugin of the host's name put in by hand is not the host.
    CHECK(hosted_addon_problem(dir.path(), {}, m).find("install hsmono") != std::string::npos);
    CHECK(addon_name_taken(dir.path(), installed, AddonKind::Hosted, "hsmono").find("installed already") !=
          std::string::npos);
}

TEST_CASE("addon_hosted: one installed starts enabled, keeps the player's switch, and has one") {
    if (this_platform().empty()) return;
    test::ScratchDir dir("addon_hosted_enabled");
    std::string why;
    install_host(dir.path(), {"apps managed"});
    const AddonManifest m = hosted();
    auto files = unpack(dir.path(), m, {{"E3.dll", managed_assembly()}}, &why);
    REQUIRE_MESSAGE(files, why);
    REQUIRE_MESSAGE(apply_addon(dir.path(), record(m, *files), &why), why);
    // The list outlives the pointer find_addon returns into it.
    const std::vector<InstalledAddon> installed = read_installed_addons(dir.path());
    const InstalledAddon* e3 = find_addon(installed, "e3");
    REQUIRE(e3);
    CHECK(e3->enabled);
    CHECK(addon_managed(*e3));
    CHECK_FALSE(addon_managed(*find_addon(read_installed_addons(dir.path()), "hsmono")));

    REQUIRE(set_addon_enabled(dir.path(), "E3", false));
    CHECK_FALSE(find_addon(read_installed_addons(dir.path()), "e3")->enabled);
    // An update keeps it off.
    auto again = unpack(dir.path(), m, {{"E3.dll", managed_assembly()}}, &why);
    REQUIRE_MESSAGE(again, why);
    InstalledAddon update = record(m, *again);
    update.version = "1.1.0";
    REQUIRE_MESSAGE(apply_addon(dir.path(), update, &why), why);
    CHECK_FALSE(find_addon(read_installed_addons(dir.path()), "e3")->enabled);
    // The host (a plugin) has a switch too: off is kept in its `off` line, not in `enabled`.
    REQUIRE(set_addon_enabled(dir.path(), "hsmono", false));
    const std::vector<InstalledAddon> after = read_installed_addons(dir.path());
    CHECK_FALSE(addon_enabled(*find_addon(after, "hsmono")));
}

namespace {
InstalledAddon hosted_record(const std::string& name, const std::string& host, bool enabled = true) {
    InstalledAddon a;
    a.name = name;
    a.kind = AddonKind::Hosted;
    a.source = "owner/" + name;
    a.host = host;
    a.slot = "apps";
    a.enabled = enabled;
    return a;
}
} // namespace

TEST_CASE("addon_hosted: what a host may load, and what it says it runs") {
    AddonRegistry reg;
    reg.addons.push_back(hosted_record("e3", "hsmono"));
    reg.addons.push_back(hosted_record("off", "hsmono", false));
    reg.addons.push_back(hosted_record("other", "otherhost"));
    InstalledAddon plugin;
    plugin.name = "buffcore";
    plugin.kind = AddonKind::Plugin;
    reg.addons.push_back(plugin);
    reg.unreadable.push_back({"broken", std::nullopt});
    reg.unreadable.push_back({"brokenscript", AddonKind::Script});
    HostedAddons h;
    h.set_installed(reg);

    std::string why;
    HostedAddons::Checks checks;
    CHECK(h.status("HSMono", "APPS", "E3", checks, why) == HostedState::MayLoad); // any case
    CHECK(why.empty());
    // Not the manager's there: a copy put in by hand, for the host to decide.
    CHECK(h.status("hsmono", "apps", "byhand", checks, why) == HostedState::NotManaged);
    CHECK(h.status("hsmono", "apps", "other", checks, why) == HostedState::NotManaged);  // another host's
    CHECK(h.status("hsmono", "macros", "e3", checks, why) == HostedState::NotManaged);  // another slot
    CHECK(h.status("hsmono", "apps", "buffcore", checks, why) == HostedState::NotManaged); // another kind
    CHECK(h.status("hsmono", "apps", "brokenscript", checks, why) == HostedState::NotManaged);
    // Its record does not read: not loaded until it does.
    CHECK(h.status("hsmono", "apps", "broken", checks, why) == HostedState::MustNotLoad);
    CHECK(why == "its record in installed.txt does not read");
    CHECK(h.status("hsmono", "apps", "off", checks, why) == HostedState::MustNotLoad);
    CHECK(why == "it is switched off in Add-ons");

    checks.server_allows = [](std::string_view source) { return source != "owner/e3"; };
    CHECK(h.status("hsmono", "apps", "e3", checks, why) == HostedState::MustNotLoad);
    CHECK(why == "this server blocks it");
    checks.server_allows = nullptr;
    checks.unmet = [](std::string_view name) {
        return name == "e3" ? std::string("needs buffcore, which is not running") : std::string();
    };
    CHECK(h.status("hsmono", "apps", "e3", checks, why) == HostedState::MustNotLoad);
    CHECK(why == "it needs buffcore, which is not running");

    // Running, while its host is loaded.
    bool host_loaded = true;
    const auto loaded = [&](std::string_view host) { return host_loaded && host == "hsmono"; };
    CHECK_FALSE(h.running("e3", loaded));
    CHECK(h.set_running("hsmono", "apps", "e3", true));
    CHECK(h.running("E3", loaded));
    host_loaded = false;
    CHECK_FALSE(h.running("e3", loaded));
    CHECK(h.reported("e3"));
    host_loaded = true;
    CHECK(h.set_running("hsmono", "apps", "e3", false));
    CHECK_FALSE(h.running("e3", loaded));
    // A hand copy may count as running; one the manager installed elsewhere, or as another kind, may not.
    CHECK(h.set_running("hsmono", "apps", "byhand", true));
    CHECK(h.running("byhand", loaded));
    CHECK_FALSE(h.set_running("hsmono", "apps", "other", true));
    CHECK_FALSE(h.set_running("hsmono", "macros", "e3", true));
    CHECK_FALSE(h.set_running("hsmono", "apps", "buffcore", true));
    CHECK_FALSE(h.set_running("hsmono", "apps", "broken", true));
    // Two hosts cannot both run one name.
    CHECK_FALSE(h.set_running("otherhost", "apps", "byhand", true));
    // The host went: nothing it reported runs.
    h.host_gone("HSMONO");
    CHECK_FALSE(h.reported("byhand"));

    // installed.txt moves it to another host: the old host's report is dropped.
    CHECK(h.set_running("hsmono", "apps", "e3", true));
    reg.addons[0].host = "otherhost";
    h.set_installed(reg);
    CHECK_FALSE(h.reported("e3"));
}

TEST_CASE("addon_hosted: a plugin bundles folders of its own libraries") {
    std::string why;
    auto m = parse(manifest_for("hsmono", "plugin", "1.0.0", "read", "linux-x64", "x", "p.zip",
                                "hosts apps managed\nbundles runtime/mono managed,native\nbundles tools native\n"),
                   &why);
    REQUIRE_MESSAGE(m, why);
    REQUIRE(m->bundles.size() == 2);
    CHECK(m->bundles[0].folder == "runtime/mono");
    CHECK(m->bundles[0].managed);
    CHECK(m->bundles[0].native);
    CHECK_FALSE(m->bundles[1].managed);
    CHECK(addon_bundle_of(m->bundles, "Runtime/Mono/lib/mono/4.5/mscorlib.dll") == &m->bundles[0]);
    CHECK(addon_bundle_of(m->bundles, "tools/x.dll") == &m->bundles[1]);
    CHECK(addon_bundle_of(m->bundles, "runtime/mono") == nullptr); // the folder itself is no file in it
    CHECK(addon_bundle_of(m->bundles, "runtime/monox/a.dll") == nullptr);
    CHECK(addon_bundle_of(m->bundles, "hsmono.dll") == nullptr);

    struct Case {
        std::string text;
        const char* why;
    };
    const std::string plugin = manifest_for("p", "plugin", "1.0.0", "read", "linux-x64", "x", "p.zip");
    const std::string script = manifest_for("s", "script", "1.0.0", "read", "any", "x", "s.zip");
    for (const Case& c : std::vector<Case>{
             {script + "bundles rt managed\n", "only a plugin"},
             {plugin + "bundles rt\n", "bad bundles"},
             {plugin + "bundles rt lua\n", "bad bundles"},
             {plugin + "bundles rt native,native\n", "bad bundles"},
             {plugin + "bundles ../rt native\n", "bad bundles"},
             {plugin + "bundles a/b/c/d native\n", "bad bundles"},
             {plugin + "bundles a//b native\n", "bad bundles"},
             {plugin + "bundles rt managed\nbundles RT/mono native\n", "overlaps"},
             {plugin + "bundles UI/x managed\n", "ui/ holds"},
             {plugin + "bundles apps/rt managed\nhosts apps managed\n", "slot for hosted"},
             {plugin + "bundles a native\nbundles b native\nbundles c native\nbundles d native\nbundles e native\n",
              "too many folders"},
         }) {
        CAPTURE(c.text);
        CHECK_FALSE(parse(c.text, &why));
        CHECK_MESSAGE(why.find(c.why) != std::string::npos, why);
    }
}

TEST_CASE("addon_hosted: a plugin's bundled folder holds libraries sorted by their header") {
    if (this_platform().empty()) return;
    test::ScratchDir dir("addon_hosted_bundles");
    std::string why;
    const std::string other = this_platform().starts_with("linux") ? "windows-x64" : "linux-x64";
    auto bundling = [&](const std::string& what) {
        auto m = parse(manifest_for("hsmono", "plugin", "1.0.0", "read", this_platform(), "x", "p.zip",
                                    "bundles runtime/mono " + what + "\n"),
                       &why);
        REQUIRE_MESSAGE(m, why);
        return *m;
    };
    const std::string own = "hsmono" + lib_ext();
    const std::string runtime = "runtime/mono/mono-2.0-sgen" + lib_ext();
    const std::string corlib = "runtime/mono/lib/mono/4.5/mscorlib.dll";

    const AddonManifest both = bundling("managed,native");
    auto files = unpack(dir.path(), both,
                        {{own, library_for(this_platform())},
                         {runtime, library_for(this_platform())},
                         {corlib, managed_assembly()},
                         {"runtime/mono/etc/mono/config", "<configuration/>"},
                         {"runtime/mono/LICENSE", "MIT"}},
                        &why);
    REQUIRE_MESSAGE(files, why);
    CHECK(files->size() == 5);
    InstalledAddon a;
    a.name = both.name;
    a.kind = both.kind;
    a.source = "owner/hsmono";
    a.version = both.version_text;
    a.caps = plugin::kCapRead;
    a.files = std::move(*files);
    REQUIRE_MESSAGE(apply_addon(dir.path(), a, &why), why);
    const fs::path folder = addon_folder(dir.path(), AddonKind::Plugin, "hsmono");
    CHECK(fs::exists(folder / fs::path(runtime)));
    CHECK(fs::exists(folder / fs::path(corlib)));
    // Its own library is still the one its permissions are for.
    const auto ceilings = addon_ceilings(read_installed_addons(dir.path()));
    REQUIRE(ceilings.size() == 1);

    struct Case {
        std::string what;
        std::map<std::string, std::string> files;
        const char* why;
    };
    for (const Case& c : std::vector<Case>{
             {"managed", {{runtime, library_for(this_platform())}}, "is native code, and hsmono's runtime/mono"},
             {"managed", {{corlib, managed_assembly(false)}}, "is native code"},
             {"native", {{corlib, managed_assembly()}}, "is a .NET assembly, and hsmono's runtime/mono"},
             {"managed,native", {{runtime, library_for(other)}}, "not a library for"},
             {"managed,native", {{"runtime/mono/bin/mono.exe", "MZ"}}, "no programs"},
             {"managed,native", {{"runtime/mono/x.lua", "return 1\n"}}, "no Lua"},
             // Outside the bundled folder, the one-library rule holds as before.
             {"managed,native", {{"libs/sqlite3" + lib_ext(), library_for(this_platform())}}, "goes at the top"},
         }) {
        CAPTURE(c.what);
        std::map<std::string, std::string> package = c.files;
        package.emplace(own, library_for(this_platform()));
        CHECK_FALSE(unpack(dir.path(), bundling(c.what), package, &why));
        CHECK_MESSAGE(why.find(c.why) != std::string::npos, why);
    }
}

TEST_CASE("addon_hosted: a switched-off one does not count as running, though its host still has it loaded") {
    AddonRegistry reg;
    reg.addons.push_back(hosted_record("e3", "hsmono"));
    HostedAddons h;
    h.set_installed(reg);
    const auto loaded = [](std::string_view host) { return host == "hsmono"; };
    REQUIRE(h.set_running("hsmono", "apps", "e3", true));
    CHECK(h.running("e3", loaded));

    // The player switched it off: its host has not asked again yet, so it is still reported, but not running.
    reg.addons[0].enabled = false;
    h.set_installed(reg);
    CHECK_FALSE(h.running("e3", loaded));
    CHECK(h.reported("e3"));

    reg.addons[0].enabled = true;
    h.set_installed(reg);
    CHECK(h.running("e3", loaded));
}
