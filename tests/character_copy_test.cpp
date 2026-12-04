// Copying one character's settings to others (core/character_copy.h): the parts chosen, the backup and its list,
// and undo putting every target back as it was.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "core/character_copy.h"
#include "core/character_files.h"
#include "core/config.h"
#include "scratch_dir.h"
#include "ui/dev_screens.h"

namespace fs = std::filesystem;
using namespace hailstone;
using hailstone::test::ScratchDir;

namespace {

void write(const fs::path& file, std::string_view text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// Every file under `root` with its contents, to compare before and after.
std::map<std::string, std::string> snapshot(const fs::path& root) {
    std::map<std::string, std::string> out;
    if (!fs::exists(root)) return out;
    for (const auto& e : fs::recursive_directory_iterator(root))
        if (e.is_regular_file()) out[fs::relative(e.path(), root).generic_string()] = read(e.path());
    return out;
}

struct Setup {
    ScratchDir scratch{"charcopy"};
    fs::path servers = scratch.path() / "servers";
    fs::path backups = scratch.path() / "backups";
    fs::path dir(const char* world, const char* character) const {
        return character_files("box", world, character, servers).dir;
    }
    Setup() {
        const fs::path src = dir("World One", "Alpha");
        write(src / "UI.ini", "alpha ui");
        write(src / "hailstone-windows.ini", "alpha imgui");
        write(src / "ui-modern.txt", "alpha modern");
        write(src / "hotbuttons.ini", "alpha hot");
        write(src / "HB_2.ini", "alpha set 2");
        write(src / "chat.ini", "alpha chat");
        write(src / "options.ini", "alpha options");
        write(src / "hailstone.ini", "alpha settings");
        write(src / "BZR.ini", "alpha prices"); // never copied
        // scripts.ini missing in the source

        const fs::path beta = dir("World One", "Beta");
        write(beta / "UI.ini", "beta ui");
        write(beta / "hotbuttons.ini", "beta hot");
        write(beta / "chat.ini", "beta chat");
        write(beta / "scripts.ini", "beta scripts");
        write(beta / "BZR.ini", "beta prices");

        const fs::path gamma = dir("World Two", "Gamma");
        write(gamma / "options.ini", "gamma options");
    }
};

} // namespace

TEST_CASE("Character copy: copy_part_files picks the parts' files") {
    Setup s;
    const fs::path src = s.dir("World One", "Alpha");
    CHECK(copy_part_files(src, static_cast<unsigned>(CopyPart::Layout)) ==
          std::vector<std::string>{"UI.ini", "hailstone-windows.ini", "ui-modern.txt"});
    CHECK(copy_part_files(src, static_cast<unsigned>(CopyPart::HotButtons)) ==
          std::vector<std::string>{"HB_2.ini", "hotbuttons.ini"});
    CHECK(copy_part_files(src, CopyPart::Chat | CopyPart::Scripts) == std::vector<std::string>{"chat.ini"});
    CHECK(copy_part_files(src, kCopyAll).size() == 8);
    write(src / "HB_x.ini", "not a set");
    write(src / "UI.INI.bak", "no");
    CHECK(copy_part_files(src, kCopyAll).size() == 8);
    CHECK(copy_part_files(s.scratch.path() / "nowhere", kCopyAll).empty());
}

TEST_CASE("Character copy: copies the chosen parts and leaves the rest") {
    Setup s;
    const auto source_before = snapshot(s.dir("World One", "Alpha"));
    const unsigned parts = CopyPart::Layout | CopyPart::HotButtons | CopyPart::Scripts;
    const std::vector<CopyTarget> to = {
        {"World One", "Beta"}, {"World Two", "Gamma"}, {"World Two", "Delta"}, {"World One", "Alpha"}, {"World One", "Beta"}};
    const CopyReport r = copy_character_settings("box", {"World One", "Alpha"}, to, parts, s.backups, "20261129-153000",
                                                 s.servers);
    CHECK(r.failed.empty());
    CHECK(r.characters == 3); // the source and the repeated Beta skipped
    CHECK(r.files == 15);
    CHECK(r.backup == s.backups / "20261129-153000");
    CHECK(snapshot(s.dir("World One", "Alpha")) == source_before);

    const fs::path beta = s.dir("World One", "Beta");
    CHECK(read(beta / "UI.ini") == "alpha ui");
    CHECK(read(beta / "ui-modern.txt") == "alpha modern");
    CHECK(read(beta / "hotbuttons.ini") == "alpha hot");
    CHECK(read(beta / "HB_2.ini") == "alpha set 2");
    CHECK(read(beta / "chat.ini") == "beta chat");       // not chosen
    CHECK(read(beta / "scripts.ini") == "beta scripts"); // chosen, but the source has none
    CHECK(read(beta / "BZR.ini") == "beta prices");

    const fs::path gamma = s.dir("World Two", "Gamma");
    CHECK(read(gamma / "options.ini") == "gamma options");
    CHECK(read(gamma / "hailstone-windows.ini") == "alpha imgui");

    const fs::path delta = s.dir("World Two", "Delta"); // had no folder
    CHECK(snapshot(delta).size() == 5);
    CHECK(read(delta / "UI.ini") == "alpha ui");

    // The backup holds what Beta had; the targets that had none of the files have nothing there.
    const auto saved = snapshot(r.backup);
    CHECK(saved.size() == 3);
    CHECK(saved.at("World One/Beta/UI.ini") == "beta ui");
    CHECK(saved.at("World One/Beta/hotbuttons.ini") == "beta hot");
    CHECK(saved.count("manifest.txt") == 1);

    CHECK(last_copy_backup(s.backups) == r.backup);
    CHECK(describe_copy_backup(r.backup) == "3 characters, 15 files, 2026-11-29 15:30");
}

TEST_CASE("Character copy: nothing to copy makes no backup") {
    Setup s;
    CopyReport r = copy_character_settings("box", {"World One", "Alpha"}, {{"World One", "Alpha"}}, kCopyAll, s.backups,
                                           "20261129-153000", s.servers);
    CHECK(r.characters == 0);
    CHECK(r.backup.empty());
    CHECK_FALSE(fs::exists(s.backups / "20261129-153000"));

    r = copy_character_settings("box", {"World One", "Alpha"}, {{"World One", "Beta"}},
                                static_cast<unsigned>(CopyPart::Scripts), s.backups, "20261129-153000", s.servers);
    CHECK(r.characters == 0);
    CHECK(r.backup.empty());
    CHECK(last_copy_backup(s.backups).empty());
}

TEST_CASE("Character copy: undo puts the targets back and removes the backup") {
    Setup s;
    const auto before = snapshot(s.servers);
    const CopyReport r = copy_character_settings("box", {"World One", "Alpha"},
                                                 {{"World One", "Beta"}, {"World Two", "Gamma"}, {"World Two", "Delta"}},
                                                 kCopyAll, s.backups, "20261129-153000", s.servers);
    REQUIRE(r.characters == 3);
    CHECK(snapshot(s.servers) != before);

    // Beta: 3 put back + 5 removed; Gamma: 1 put back + 7 removed; Delta: 8 removed
    CHECK(undo_character_copy("box", r.backup, s.servers) == 24);
    CHECK(snapshot(s.servers) == before);
    CHECK_FALSE(fs::exists(r.backup));
    CHECK(last_copy_backup(s.backups).empty());
}

TEST_CASE("Character copy: undo without a manifest changes nothing") {
    Setup s;
    const CopyReport r = copy_character_settings("box", {"World One", "Alpha"}, {{"World One", "Beta"}}, kCopyAll,
                                                 s.backups, "20261129-153000", s.servers);
    REQUIRE(r.characters == 1);
    fs::remove(r.backup / "manifest.txt");
    const auto servers_before = snapshot(s.servers);
    const auto backup_before = snapshot(r.backup);
    CHECK(undo_character_copy("box", r.backup, s.servers) == -1);
    CHECK(snapshot(s.servers) == servers_before);
    CHECK(snapshot(r.backup) == backup_before);
    CHECK(describe_copy_backup(r.backup).empty());
    CHECK(last_copy_backup(s.backups).empty());

    // A backed-up file gone: nothing is touched either.
    const CopyReport r2 = copy_character_settings("box", {"World One", "Alpha"}, {{"World One", "Beta"}}, kCopyAll,
                                                  s.backups, "20261129-160000", s.servers);
    REQUIRE(r2.characters == 1);
    fs::remove(r2.backup / "World One" / "Beta" / "UI.ini");
    const auto servers_before2 = snapshot(s.servers);
    CHECK(undo_character_copy("box", r2.backup, s.servers) == -1);
    CHECK(snapshot(s.servers) == servers_before2);

    // A manifest naming a file a copy never writes is refused.
    write(r2.backup / "manifest.txt", "hailstone character copy 1\ntarget\tWorld One\tBeta\nnew\tBZR.ini\n");
    CHECK(undo_character_copy("box", r2.backup, s.servers) == -1);
    CHECK(fs::exists(s.dir("World One", "Beta") / "BZR.ini"));
}

TEST_CASE("Character copy: a taken stamp gets a number, and the newest backup is found") {
    Setup s;
    const std::vector<CopyTarget> to = {{"World One", "Beta"}};
    const CopyReport a = copy_character_settings("box", {"World One", "Alpha"}, to,
                                                 static_cast<unsigned>(CopyPart::Chat), s.backups, "20261129-153000",
                                                 s.servers);
    const CopyReport b = copy_character_settings("box", {"World One", "Alpha"}, to,
                                                 static_cast<unsigned>(CopyPart::Chat), s.backups, "20261129-153000",
                                                 s.servers);
    CHECK(a.backup == s.backups / "20261129-153000");
    CHECK(b.backup == s.backups / "20261129-153000-2");
    CHECK(last_copy_backup(s.backups) == b.backup);
    CHECK(describe_copy_backup(b.backup) == "1 character, 1 file, 2026-11-29 15:30");

    // Undoing the newest leaves the older one next in line.
    CHECK(undo_character_copy("box", b.backup, s.servers) == 1);
    CHECK(read(s.dir("World One", "Beta") / "chat.ini") == "alpha chat"); // as the first copy left it
    CHECK(last_copy_backup(s.backups) == a.backup);
    CHECK(undo_character_copy("box", a.backup, s.servers) == 1);
    CHECK(read(s.dir("World One", "Beta") / "chat.ini") == "beta chat");
}

TEST_CASE("Character copy: the server's last copy can still be undone when the login screen opens again") {
    Setup s;
    CHECK(copy_backups_dir("box", s.servers) == s.servers / "box" / "copy-backups");
    const CopyReport r = copy_character_settings("box", {"World One", "Alpha"}, {{"World One", "Beta"}},
                                                 CopyPart::Layout | CopyPart::Chat, copy_backups_dir("box", s.servers),
                                                 "20261129-153000", s.servers);
    REQUIRE(r.characters == 1);
    ui::LoginView v;
    v.servers_dir = s.servers;
    ServerProfile p;
    p.id = "box";
    p.name = "Box";
    v.profiles = {p};
    ui::select_profile(v, 0); // as at a start
    CHECK(v.box.copy_backup == describe_copy_backup(r.backup));
    CHECK_FALSE(v.box.copy_backup.empty());
    REQUIRE(undo_character_copy("box", r.backup, s.servers) >= 0);
    ui::select_profile(v, 0);
    CHECK(v.box.copy_backup.empty()); // undone: nothing left to undo
}

TEST_CASE("Character copy: Window and frame rate merges those keys into each target's own settings") {
    Setup s;
    const fs::path src = s.dir("World One", "Alpha");
    write(src / "hailstone.ini", "window.x=100\nwindow.y=200\nwindow.width=1600\nwindow.height=900\n"
                                 "window.maximized=0\ndisplay.window_mode=windowed\ndisplay.resolution=1600x900\n"
                                 "display.max_fps=60\ndisplay.background_fps=10\ngraphics.render_scale=0.5\n"
                                 "keys.forward=W\n");
    // Beta has settings of its own; Delta has never played (no folder at all)
    const fs::path beta = s.dir("World One", "Beta");
    write(beta / "hailstone.ini", "window.x=5\ndisplay.max_fps=144\ngraphics.render_scale=1\nkeys.forward=Up\n");
    const fs::path shared = s.scratch.path() / "hailstone.ini";
    write(shared, "assets.dir=/games/eq\ngraphics.render_scale=0.75\nkeys.forward=E\ndisplay.max_fps=30\n");

    const auto before_beta = read(beta / "hailstone.ini");
    const CopyReport r = copy_character_settings("box", {"World One", "Alpha"},
                                                 {{"World One", "Beta"}, {"World One", "Delta"}},
                                                 static_cast<unsigned>(CopyPart::Window), s.backups,
                                                 "20261203-120000", s.servers, shared);
    CHECK(r.failed.empty());
    CHECK(r.characters == 2);
    CHECK(r.files == 2);

    Config b;
    REQUIRE(b.load(beta / "hailstone.ini"));
    CHECK(b.get_int("window.x", 0) == 100); // the place too
    CHECK(b.get_int("window.y", 0) == 200);
    CHECK(b.get_int("window.width", 0) == 1600);
    CHECK(b.get_string("display.resolution") == "1600x900");
    CHECK(b.get_string("display.window_mode") == "windowed");
    CHECK(b.get_int("display.max_fps", 0) == 60);
    CHECK(b.get_int("display.background_fps", 0) == 10);
    CHECK(b.get_string("graphics.render_scale") == "1"); // its other settings and keys stay its own
    CHECK(b.get_string("keys.forward") == "Up");

    // a character with no file yet starts from the shared settings that are not shared keys, as a first entry would
    Config d;
    REQUIRE(d.load(s.dir("World One", "Delta") / "hailstone.ini"));
    CHECK(d.get_string("graphics.render_scale") == "0.75");
    CHECK(d.get_string("keys.forward") == "E");
    CHECK_FALSE(d.get("assets.dir").has_value());
    CHECK(d.get_int("display.max_fps", 0) == 60);
    CHECK(d.get_int("window.x", 0) == 100);

    // nothing else of Alpha's went
    CHECK(read(beta / "UI.ini") == "beta ui");
    CHECK_FALSE(fs::exists(s.dir("World One", "Delta") / "UI.ini"));

    // undo: Beta's file as it was, Delta's made file gone
    REQUIRE(undo_character_copy("box", r.backup, s.servers) == 2);
    CHECK(read(beta / "hailstone.ini") == before_beta);
    CHECK_FALSE(fs::exists(s.dir("World One", "Delta") / "hailstone.ini"));
}

TEST_CASE("Character copy: with Client settings, Window and frame rate adds nothing more") {
    Setup s;
    const CopyReport r = copy_character_settings(
        "box", {"World One", "Alpha"}, {{"World One", "Beta"}},
        CopyPart::Settings | CopyPart::Window, s.backups, "20261203-120000", s.servers);
    CHECK(r.files == 1);
    CHECK(read(s.dir("World One", "Beta") / "hailstone.ini") == "alpha settings");
    // a source with no window keys copies nothing for Window alone
    write(s.dir("World One", "Alpha") / "hailstone.ini", "graphics.render_scale=0.5\n");
    const CopyReport none = copy_character_settings("box", {"World One", "Alpha"}, {{"World Two", "Gamma"}},
                                                    static_cast<unsigned>(CopyPart::Window), s.backups,
                                                    "20261203-120001", s.servers);
    CHECK(none.characters == 0);
    CHECK(none.backup.empty());
    CHECK_FALSE(fs::exists(s.dir("World Two", "Gamma") / "hailstone.ini"));
}

TEST_CASE("Character copy: a character not among the targets keeps every file as it was") {
    Setup s;
    // Gamma and an Epsilon with settings of its own are in the same set, but only Beta and the new Delta are picked
    const fs::path epsilon = s.dir("World One", "Epsilon");
    write(epsilon / "UI.ini", "epsilon ui");
    write(epsilon / "hailstone.ini", "window.x=7\ndisplay.max_fps=30\n");
    write(s.dir("World One", "Alpha") / "hailstone.ini", "window.x=100\ndisplay.max_fps=60\n");
    const fs::path shared = s.scratch.path() / "hailstone.ini";
    write(shared, "graphics.render_scale=0.75\n");
    const auto gamma_before = snapshot(s.dir("World Two", "Gamma"));
    const auto epsilon_before = snapshot(epsilon);
    for (const unsigned parts : {kCopyAll, static_cast<unsigned>(CopyPart::Window)}) {
        const CopyReport r = copy_character_settings("box", {"World One", "Alpha"},
                                                     {{"World One", "Beta"}, {"World One", "Delta"}}, parts, s.backups,
                                                     "20261203-130000", s.servers, shared);
        CHECK(r.characters == 2);
        CHECK(snapshot(s.dir("World Two", "Gamma")) == gamma_before);
        CHECK(snapshot(epsilon) == epsilon_before);
    }
}
