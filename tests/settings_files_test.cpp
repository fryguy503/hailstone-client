// Writing the settings files and the log (core/atomic_file.h, core/config.h, core/log.h): whole files only, two
// clients sharing one hailstone.ini, and the earlier runs' logs kept.
#include <doctest/doctest.h>

#include <chrono>
#include <ctime>
#include <format>
#include <filesystem>
#include <fstream>
#include <future>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "app/camera_fade_options.h"
#include "app/group_indicator_options.h"
#include "app/ui_refresh_option.h"
#include "core/atomic_file.h"
#include "core/config.h"
#include "core/file_writer.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "platform/crash_log.h"
#include "platform/local_time.h"
#include "platform/process.h"
#include "scratch_dir.h"

namespace fs = std::filesystem;
using namespace hailstone;

namespace hailstone {
struct ConfigTestAccess {
    static void queue(Config& config, core::FileWriter& writer, const fs::path& path) {
        config.save_on(writer, path);
    }
};
} // namespace hailstone

namespace {
struct TempDir {
    fs::path path;
    explicit TempDir(const char* tag) {
        auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / (std::string("hailstone_settings_") + tag + "_" + std::to_string(stamp));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::string read(const fs::path& file) { return read_text_file(file).value_or("<missing>"); }

// The folder's entries, to see that no temporary file is left.
int entries(const fs::path& dir) {
    return static_cast<int>(std::distance(fs::directory_iterator(dir), fs::directory_iterator()));
}
} // namespace

TEST_CASE("Settings files: a number setting that is NaN or an infinity reads as its default") {
    Config c;
    c.parse("a = 1.5\nb = 2x\nc = nan\nd = inf\ne = -INFINITY\nf =\ng = word\nh = 1e39\n");
    CHECK(c.get_float("a", 9.0f) == 1.5f);
    CHECK(c.get_float("b", 9.0f) == 2.0f); // the number the value starts with
    CHECK(c.get_float("c", 9.0f) == 9.0f);
    CHECK(c.get_float("d", 9.0f) == 9.0f);
    CHECK(c.get_float("e", 9.0f) == 9.0f);
    CHECK(c.get_float("f", 9.0f) == 9.0f);
    CHECK(c.get_float("g", 9.0f) == 9.0f);
    CHECK(c.get_float("h", 9.0f) == 9.0f); // past float's range: strtof's HUGE_VALF
    CHECK(c.get_float("missing", 9.0f) == 9.0f);
}

TEST_CASE("Settings files: the UI refresh rate defaults to 30 and is shared across characters") {
    auto refresh_rate = [](const Config& config) {
        return app::normalize_ui_refresh_fps(config.get_int("ui.refresh_fps", app::kDefaultUiRefreshFps));
    };
    test::ScratchDir tmp("ui_refresh_rate");
    const auto shared_path = tmp.path() / "hailstone.ini";
    const auto char_path = tmp.path() / "character" / "hailstone.ini";
    Config config;
    CHECK(refresh_rate(config) == 30);
    Config character;
    character.set_int("display.render_scale", 75);
    REQUIRE(character.save(char_path));
    REQUIRE(config.attach_character(char_path));
    CHECK(refresh_rate(config) == 30);
    config.set_int("ui.refresh_fps", 0);
    REQUIRE(config.save(shared_path));
    REQUIRE(character.load(char_path));
    CHECK_FALSE(character.get("ui.refresh_fps"));
    character.set_int("ui.refresh_fps", 60);
    REQUIRE(character.save(char_path));
    Config reloaded;
    REQUIRE(reloaded.load(shared_path));
    REQUIRE(reloaded.attach_character(char_path));
    CHECK(refresh_rate(reloaded) == 0);
    constexpr std::pair<int, int> rates[] = {{-1, 30}, {1, 15}, {15, 15}, {120, 120}, {121, 120}};
    for (auto [stored, expected] : rates) {
        reloaded.set_int("ui.refresh_fps", stored);
        CHECK(refresh_rate(reloaded) == expected);
    }
    reloaded.set("ui.refresh_fps", "invalid");
    CHECK(refresh_rate(reloaded) == 30);
}

TEST_CASE("Settings files: camera fading defaults, bounds and per-character options") {
    test::ScratchDir tmp("camera_fading");
    const auto shared = tmp.path() / "hailstone.ini";
    const auto first = tmp.path() / "first" / "hailstone.ini";
    Config config;
    config.set_int("display.max_camera_distance", 60);
    REQUIRE(config.save(shared));
    REQUIRE(config.attach_character(first));
    auto fade = app::load_camera_fade_settings(config);
    CHECK(fade.enabled);
    CHECK_FALSE(fade.equipment);
    CHECK(fade.self);
    CHECK_FALSE(fade.allies);
    CHECK_FALSE(fade.pets);
    CHECK(fade.minimum == 15);
    CHECK_FALSE(app::camera_fade_option(fade, "camera_fade_unknown"));
    CHECK_FALSE(app::set_camera_fade_option(fade, config, "camera_fade_unknown", 1));
    for (const auto& item : app::kCameraFadeSwitches) {
        CAPTURE(item.option);
        const int value = fade.*item.field ? 0 : 1;
        CHECK(app::set_camera_fade_option(fade, config, item.option, value));
        CHECK(app::camera_fade_option(fade, item.option) == value);
        CHECK(config.get_int(item.key, -1) == value);
    }
    CHECK(app::set_camera_fade_option(fade, config, "camera_fade_minimum", 0));
    CHECK(app::camera_fade_option(fade, "camera_fade_minimum") == 5);
    CHECK(app::set_camera_fade_option(fade, config, "camera_fade_minimum", 99));
    CHECK(config.get_int("camera.fade_minimum", -1) == 80);
    REQUIRE(config.save(shared));

    Config reloaded;
    REQUIRE(reloaded.load(shared));
    REQUIRE(reloaded.attach_character(tmp.path() / "second" / "hailstone.ini"));
    CHECK(app::load_camera_fade_settings(reloaded).enabled);
    CHECK_FALSE(app::load_camera_fade_settings(reloaded).equipment);
    CHECK(app::load_camera_fade_settings(reloaded).minimum == 15);
    REQUIRE(reloaded.attach_character(first));
    const auto saved = app::load_camera_fade_settings(reloaded);
    CHECK_FALSE(saved.enabled);
    CHECK(saved.equipment);
    CHECK_FALSE(saved.self);
    CHECK(saved.allies);
    CHECK(saved.pets);
    CHECK(saved.minimum == 80);
    reloaded.set_int("camera.fade_minimum", -4);
    CHECK(app::load_camera_fade_settings(reloaded).minimum == 5);
    reloaded.set("camera.fade_minimum", "invalid");
    CHECK(app::load_camera_fade_settings(reloaded).minimum == 15);
}

TEST_CASE("Settings files: written whole, through a temporary file") {
    TempDir tmp("atomic");
    const fs::path file = tmp.path / "sub" / "a.ini";
    REQUIRE(write_file_atomic(file, "one\n"));
    CHECK(read(file) == "one\n");
    REQUIRE(write_file_atomic(file, "two\n"));
    CHECK(read(file) == "two\n");
    CHECK(entries(file.parent_path()) == 1);
    // A folder in the way: nothing written, the old file as it was.
    fs::create_directories(tmp.path / "dir.ini");
    CHECK_FALSE(write_file_atomic(tmp.path / "dir.ini", "x"));
    CHECK(fs::is_directory(tmp.path / "dir.ini"));

    IniFile ini;
    ini.set("S", "k", "v");
    REQUIRE(ini.save(file));
    CHECK(read(file) == "[S]\nk=v\n");
    CHECK(entries(file.parent_path()) == 1);
}

TEST_CASE("Settings files: two clients with one hailstone.ini keep each other's changes") {
    TempDir tmp("merge");
    const fs::path file = tmp.path / "hailstone.ini";
    {
        Config first;
        first.set("ui.name", "classic");
        first.set("assets.path", "/hs");
        first.set("keys.jump", "space");
        REQUIRE(first.save(file));
    }
    Config a, b;
    REQUIRE(a.load(file));
    REQUIRE(b.load(file));
    // A changes the asset folder and saves; B, started before, changes a key binding and the server.
    a.set("assets.path", "/rof2");
    REQUIRE(a.save(file));
    b.set("keys.jump", "j");
    b.set("login.profile", "nms");
    b.set("ui.name", "classic"); // the same value: not a change
    b.erase("missing.key");
    REQUIRE(b.save(file));
    Config disk;
    REQUIRE(disk.load(file));
    CHECK(disk.get_string("assets.path") == "/rof2"); // A's change is not undone
    CHECK(disk.get_string("keys.jump") == "j");
    CHECK(disk.get_string("login.profile") == "nms");
    CHECK(disk.get_string("ui.name") == "classic");
    // B now holds the merged keys, and erasing works through a merge too.
    CHECK(b.get_string("assets.path") == "/rof2");
    a.erase("keys.jump"); // A never saw "j": its erase still goes over it
    a.set("audio.volume", "5");
    REQUIRE(a.save(file));
    REQUIRE(disk.load(file));
    CHECK_FALSE(disk.get("keys.jump"));
    CHECK(disk.get_string("login.profile") == "nms");
    CHECK(disk.get_string("audio.volume") == "5");

    // One program alone writes everything it holds, as always: an erase removes the key.
    Config alone;
    REQUIRE(alone.load(file));
    alone.erase("audio.volume");
    REQUIRE(alone.save(file));
    REQUIRE(disk.load(file));
    CHECK_FALSE(disk.get("audio.volume"));
    // A Config never read from the file replaces it.
    Config fresh;
    fresh.set("only", "1");
    REQUIRE(fresh.save(file));
    REQUIRE(disk.load(file));
    CHECK(disk.entries().size() == 1);
}

TEST_CASE("Settings files: queued saves keep other clients' edits through the next save") {
    test::ScratchDir tmp("settings_queue");
    const auto file = tmp.path() / "hailstone.ini";
    const auto character = tmp.path() / "character.ini";
    Config a, b;
    a.set("assets.path", "old");
    a.set("window.width", "800");
    a.set("window.y", "1");
    a.set("keys.jump", "space");
    REQUIRE(a.save_now(file));
    REQUIRE(a.attach_character(character));
    REQUIRE(b.load(file));
    REQUIRE(b.attach_character(character));
    a.set("assets.path", "new");
    a.set("keys.jump", "j");
    REQUIRE(a.save_now(file));

    // Both snapshots must be in the queue before the first can merge the other client's keys.
    core::FileWriter writer;
    std::promise<void> start;
    writer.post([gate = start.get_future().share()] { gate.wait(); });
    b.set("login.profile", "new");
    b.set("gamepad.bind.a", "jump");
    ConfigTestAccess::queue(b, writer, file);
    b.set("window.width", "1200");
    b.erase("window.y");
    b.set("display.render_scale", "75");
    ConfigTestAccess::queue(b, writer, file);
    start.set_value();
    writer.flush();

    auto check_disk = [&] {
        Config disk;
        REQUIRE(disk.load(file));
        CHECK(disk.get_string("assets.path") == "new");
        CHECK(disk.get_string("login.profile") == "new");
        CHECK(disk.get_string("window.width") == "1200");
        CHECK_FALSE(disk.get("window.y"));
        CHECK(disk.get_string("keys.jump") == "space");
        REQUIRE(disk.load(character));
        CHECK(disk.get_string("keys.jump") == "j");
        CHECK(disk.get_string("gamepad.bind.a") == "jump");
        CHECK(disk.get_string("display.render_scale") == "75");
        CHECK_FALSE(disk.get("assets.path"));
    };
    check_disk();
    b.set("window.height", "900");
    REQUIRE(b.save_now(file));
    check_disk();
    CHECK(b.get_string("assets.path") == "new");
    CHECK(b.get_string("window.width") == "1200");
    CHECK(b.get_string("keys.jump") == "j");
    CHECK(b.get_string("display.render_scale") == "75");
}

TEST_CASE("Settings files: the next queued save retries failed keys over another client's file") {
    test::ScratchDir tmp("settings_retry");
    const auto parent = tmp.path() / "settings";
    const auto file = parent / "hailstone.ini";
    Config config;
    REQUIRE(write_file_atomic(file, "a=old\nb=old\nc=old\n"));
    REQUIRE(config.load(file));
    // A file in place of the directory makes the first save fail on all platforms.
    REQUIRE(fs::remove(file));
    REQUIRE(fs::remove(parent));
    REQUIRE(write_file_atomic(parent, "blocked"));
    core::FileWriter writer;
    std::promise<void> start;
    writer.post([gate = start.get_future().share()] { gate.wait(); });
    config.set("a", "ours");
    config.erase("b");
    config.set("c", "first");
    ConfigTestAccess::queue(config, writer, file);
    auto restored = writer.run([&] {
        return fs::remove(parent) && write_file_atomic(file, "a=old\nb=old\nc=old\nd=theirs\n");
    });
    config.set("c", "second");
    ConfigTestAccess::queue(config, writer, file);
    start.set_value();
    writer.flush();
    REQUIRE(restored.get());
    CHECK(writer.stats().failed == 1);
    CHECK(config.refresh());
    CHECK(config.get_string("a") == "ours");
    CHECK_FALSE(config.get("b"));
    CHECK(config.get_string("c") == "second");
    CHECK(config.get_string("d") == "theirs");
    CHECK(read(file) == config.to_string());
}

TEST_CASE("Settings files: a failed save to another file retries the full replacement until it succeeds") {
    test::ScratchDir tmp("settings_save_as");
    const auto source = tmp.path() / "source.ini";
    const auto parent = tmp.path() / "target";
    const auto file = parent / "hailstone.ini";
    Config config;
    REQUIRE(write_file_atomic(source, "a=mine\n"));
    REQUIRE(config.load(source));
    REQUIRE(write_file_atomic(parent, "blocked"));
    auto restore = [&] { return fs::remove(parent) && write_file_atomic(file, "b=old\n"); };
    SUBCASE("retry with no edits") {
        REQUIRE_FALSE(config.save_now(file));
        REQUIRE(restore());
        REQUIRE(config.save_now(file));
        CHECK(read(file) == "# Hailstone settings\na=mine\n");
    }
    SUBCASE("retry with a character attached") {
        REQUIRE(config.attach_character(tmp.path() / "character.ini"));
        REQUIRE_FALSE(config.save_now(file));
        REQUIRE(restore());
        CHECK_FALSE(config.refresh());
        REQUIRE(config.save_now(file));
        CHECK(read(file) == "# Hailstone settings\na=mine\n");
    }
    SUBCASE("both attempts queued before the first runs") {
        core::FileWriter writer;
        std::promise<void> start;
        writer.post([gate = start.get_future().share()] { gate.wait(); });
        ConfigTestAccess::queue(config, writer, file);
        auto restored = writer.run(restore);
        config.set("c", "second");
        ConfigTestAccess::queue(config, writer, file);
        start.set_value();
        writer.flush();
        REQUIRE(restored.get());
        CHECK(writer.stats().failed == 1);
        CHECK(read(file) == "# Hailstone settings\na=mine\nc=second\n");
    }
    // Once the destination was saved, further saves merge other writers' changes as usual.
    REQUIRE(write_file_atomic(file, "a=latest\nd=theirs\n"));
    config.set("window.width", "800");
    REQUIRE(config.save_now(file));
    CHECK(read(file) == "# Hailstone settings\na=latest\nd=theirs\nwindow.width=800\n");
    CHECK(read(source) == "a=mine\n");
}

TEST_CASE("Settings files: a missing file at load is shared when another client creates it") {
    test::ScratchDir tmp("settings_created");
    const auto file = tmp.path() / "hailstone.ini";
    Config config;
    REQUIRE_FALSE(config.load(file));
    config.set("a", "ours");
    REQUIRE(write_file_atomic(file, "b=theirs\n"));
    REQUIRE(config.save_now(file));
    CHECK(read(file) == "# Hailstone settings\nb=theirs\na=ours\n");
}

TEST_CASE("Settings files: a character save failure retries on a save with no new edits") {
    test::ScratchDir tmp("character_retry");
    const auto file = tmp.path() / "hailstone.ini";
    const auto parent = tmp.path() / "character";
    const auto character = parent / "hailstone.ini";
    Config config;
    REQUIRE(config.save_now(file));
    REQUIRE(config.attach_character(character));
    REQUIRE(fs::remove(character));
    REQUIRE(fs::remove(parent));
    REQUIRE(write_file_atomic(parent, "blocked"));
    config.set("keys.jump", "j");
    CHECK_FALSE(config.save_now(file));
    REQUIRE(fs::remove(parent));
    REQUIRE(write_file_atomic(character, "keys.duck=d\n"));
    REQUIRE(config.save_now(file));
    Config disk;
    REQUIRE(disk.load(character));
    CHECK(disk.get_string("keys.jump") == "j");
    CHECK(disk.get_string("keys.duck") == "d");
}

TEST_CASE("Settings files: refresh and reload retire a completed merge before the next save") {
    test::ScratchDir tmp("settings_reload");
    const auto file = tmp.path() / "hailstone.ini";
    Config config;
    REQUIRE(write_file_atomic(file, "a=old\n"));
    REQUIRE(config.load(file));
    REQUIRE(write_file_atomic(file, "a=merged\n"));
    core::FileWriter writer;
    std::promise<void> start;
    writer.post([gate = start.get_future().share()] { gate.wait(); });
    config.set("b", "ours");
    ConfigTestAccess::queue(config, writer, file);
    start.set_value();
    writer.flush();
    REQUIRE(write_file_atomic(file, "a=latest\nb=ours\n"));
    SUBCASE("refresh") { REQUIRE(config.refresh()); }
    SUBCASE("load") { REQUIRE(config.load(file)); }
    config.set("c", "next");
    REQUIRE(config.save_now(file));
    CHECK(config.get_string("a") == "latest");
    CHECK(read(file) == "# Hailstone settings\na=latest\nb=ours\nc=next\n");
}

TEST_CASE("Settings files: a character's settings over hailstone.ini") {
    test::ScratchDir tmp("character_settings");
    const fs::path shared_file = tmp.path() / "hailstone.ini";
    const fs::path one = tmp.path() / "servers" / "s" / "characters" / "w" / "One" / "hailstone.ini";
    const fs::path two = tmp.path() / "servers" / "s" / "characters" / "w" / "Two" / "hailstone.ini";
    Config c;
    c.set("display.render_scale", "100");
    c.set("assets.path", "/hs");
    c.set("window.width", "1280");
    c.set("gamepad.bind.a", "jump");
    REQUIRE(c.save(shared_file));

    // The first entry: the character's file starts as a copy of the settings that are not shared.
    REQUIRE(c.attach_character(one));
    CHECK(c.character_path() == one);
    REQUIRE(fs::exists(one));
    Config disk;
    REQUIRE(disk.load(one));
    CHECK(disk.get_string("display.render_scale") == "100");
    CHECK(disk.get_string("gamepad.bind.a") == "jump");
    CHECK_FALSE(disk.get("assets.path"));
    CHECK_FALSE(disk.get("window.width"));

    // While it plays, its settings change only its file; the shared keys still go to hailstone.ini.
    c.set("display.render_scale", "50");
    c.erase("gamepad.bind.a");
    c.set("assets.path", "/rof2");
    c.set("window.width", "800");
    REQUIRE(c.save(shared_file));
    CHECK(c.get_string("display.render_scale") == "50");
    CHECK_FALSE(c.get("gamepad.bind.a"));
    REQUIRE(disk.load(one));
    CHECK(disk.get_string("display.render_scale") == "50");
    CHECK_FALSE(disk.get("gamepad.bind.a"));
    CHECK_FALSE(disk.get("assets.path"));
    REQUIRE(disk.load(shared_file));
    CHECK(disk.get_string("display.render_scale") == "100");
    CHECK(disk.get_string("gamepad.bind.a") == "jump");
    CHECK(disk.get_string("assets.path") == "/rof2");
    CHECK(disk.get_string("window.width") == "800");
    // entries() is what get() sees: the shared keys and the character's.
    std::vector<std::string> keys;
    for (const auto& e : c.entries()) keys.push_back(e.first);
    CHECK(keys == std::vector<std::string>{"assets.path", "window.width", "display.render_scale"});

    // Back to the login: hailstone.ini's settings again.
    c.detach_character();
    CHECK(c.character_path().empty());
    CHECK(c.get_string("display.render_scale") == "100");
    CHECK(c.get_string("gamepad.bind.a") == "jump");

    // A second character starts from the shared settings, not the first one's.
    c.set("display.render_scale", "75");
    REQUIRE(c.save(shared_file));
    REQUIRE(c.attach_character(two));
    CHECK(c.get_string("display.render_scale") == "75");
    // The first one keeps its own when it comes back; a later change to the shared ones does not reach it.
    REQUIRE(c.attach_character(one));
    CHECK(c.get_string("display.render_scale") == "50");
    CHECK_FALSE(c.get("gamepad.bind.a"));

    // A save with only the character's keys changed leaves hailstone.ini alone (another client's changes stay).
    Config other;
    REQUIRE(other.load(shared_file));
    other.set("update.skip", "1.0");
    REQUIRE(other.save(shared_file));
    c.set("display.render_scale", "60");
    REQUIRE(c.save(shared_file));
    REQUIRE(disk.load(shared_file));
    CHECK(disk.get_string("update.skip") == "1.0");
    REQUIRE(disk.load(one));
    CHECK(disk.get_string("display.render_scale") == "60");
}

TEST_CASE("Settings files: a box window keeps its window's mode, size and place per character, never in hailstone.ini") {
    test::ScratchDir tmp("box_window_settings");
    const fs::path shared_file = tmp.path() / "hailstone.ini";
    const fs::path one = tmp.path() / "servers" / "s" / "characters" / "w" / "One" / "hailstone.ini";
    const fs::path two = tmp.path() / "servers" / "s" / "characters" / "w" / "Two" / "hailstone.ini";
    {
        Config shared;
        shared.set("display.window_mode", "borderless");
        shared.set("window.width", "1920");
        shared.set("window.height", "1080");
        shared.set("display.msaa", "4");
        REQUIRE(shared.save(shared_file));
    }
    CHECK(Config::is_display_key("display.window_mode"));
    CHECK(Config::is_display_key("display.resolution"));
    CHECK(Config::is_display_key("window.maximized"));
    CHECK_FALSE(Config::is_display_key("display.msaa"));

    Config c;
    REQUIRE(c.load(shared_file));
    c.set_display_per_character(true);
    // At the login screen: hailstone.ini's, and a change stays in this window (it is not written there).
    CHECK(c.get_string("display.window_mode") == "borderless");
    c.set("window.width", "800");
    CHECK(c.get_int("window.width", 0) == 800);
    REQUIRE(c.save(shared_file));
    {
        Config disk;
        REQUIRE(disk.load(shared_file));
        CHECK(disk.get_int("window.width", 0) == 1920);
    }

    // The first character: what this window set goes to it; the rest still reads hailstone.ini's.
    REQUIRE(c.attach_character(one));
    CHECK_FALSE(c.character_has("display.window_mode"));
    CHECK(c.character_has("window.width"));
    CHECK(c.get_int("window.width", 0) == 800);
    CHECK(c.get_int("window.height", 0) == 1080);
    c.set("display.window_mode", "windowed");
    c.set("window.height", "600");
    c.set("display.msaa", "2"); // not a window key: shared as before
    REQUIRE(c.save(shared_file));
    {
        Config disk;
        REQUIRE(disk.load(shared_file));
        CHECK(disk.get_string("display.window_mode") == "borderless");
        CHECK(disk.get_int("window.width", 0) == 1920);
        CHECK(disk.get_int("window.height", 0) == 1080);
        CHECK(disk.get_int("display.msaa", 0) == 2);
        Config own;
        REQUIRE(own.load(one));
        CHECK(own.get_string("display.window_mode") == "windowed");
        CHECK(own.get_int("window.width", 0) == 800);
        CHECK(own.get_int("window.height", 0) == 600);
    }

    // Another character with none of its own: hailstone.ini's; back to the first: its own again.
    REQUIRE(c.attach_character(two));
    CHECK(c.get_string("display.window_mode") == "borderless");
    CHECK(c.get_int("window.width", 0) == 1920);
    REQUIRE(c.attach_character(one));
    CHECK(c.get_string("display.window_mode") == "windowed");
    CHECK(c.get_int("window.height", 0) == 600);

    // A window that is not a box window writes them to hailstone.ini as always.
    Config plain;
    REQUIRE(plain.load(shared_file));
    REQUIRE(plain.attach_character(one));
    plain.set("window.width", "1024");
    REQUIRE(plain.save(shared_file));
    Config disk;
    REQUIRE(disk.load(shared_file));
    CHECK(disk.get_int("window.width", 0) == 1024);
}

TEST_CASE("Settings files: a command-line flag's value holds for the run and is never saved") {
    test::ScratchDir tmp("run_override");
    const fs::path shared_file = tmp.path() / "hailstone.ini";
    const fs::path one = tmp.path() / "servers" / "s" / "characters" / "w" / "One" / "hailstone.ini";
    Config c;
    c.set("display.lighting", "modern");
    c.set("display.msaa", "4");
    c.set("display.upscaler", "off");
    REQUIRE(c.save(shared_file));

    // --lighting classic, --msaa 2, --upscaler taa: read over hailstone.ini's.
    c.set_run_override("display.lighting", "classic");
    c.set_run_override("display.msaa", "2");
    c.set_run_override("display.upscaler", "taa");
    CHECK(c.get_string("display.lighting") == "classic");
    CHECK(c.get_int("display.msaa", 0) == 2);
    REQUIRE(c.load(shared_file)); // the file read again keeps them
    CHECK(c.get_int("display.msaa", 0) == 2);

    // Over a character's settings too, the shared keys and the character's alike.
    REQUIRE(c.attach_character(one));
    CHECK(c.get_string("display.lighting") == "classic");
    CHECK(c.get_string("display.upscaler") == "taa");

    // Never written: not to hailstone.ini, nor to the character's file, nor when another key's change is saved.
    c.set("display.bloom", "0.3");
    REQUIRE(c.save(shared_file));
    Config disk;
    REQUIRE(disk.load(shared_file));
    CHECK(disk.get_string("display.lighting") == "modern");
    CHECK(disk.get_string("display.msaa") == "4");
    CHECK(disk.get_string("display.upscaler") == "off");
    REQUIRE(disk.load(one));
    CHECK(disk.get_string("display.lighting") == "modern");
    CHECK(disk.get_string("display.bloom") == "0.3");

    // Another program's change to hailstone.ini merged in on save leaves the flag's value out too.
    Config other;
    REQUIRE(other.load(shared_file));
    other.set("update.skip", "1.0");
    REQUIRE(other.save(shared_file));
    c.set("display.msaa", "8"); // the player's own change in the Options window: it takes over, and is saved
    CHECK(c.get_int("display.msaa", 0) == 8);
    REQUIRE(c.save(shared_file));
    REQUIRE(disk.load(shared_file));
    CHECK(disk.get_string("display.msaa") == "8");
    CHECK(disk.get_string("display.lighting") == "modern");
    CHECK(disk.get_string("update.skip") == "1.0");
    CHECK(c.get_string("display.lighting") == "classic"); // the others still hold
    c.erase("display.lighting");
    CHECK_FALSE(c.get("display.lighting"));
}

TEST_CASE("Settings files: the keys a character's settings leave in hailstone.ini") {
    for (const char* key : {"assets.path", "addons.index", "update.skip", "login.profile", "login.last_world.x",
                            "window.x", "display.window_mode", "display.resolution", "display.renderer", "display.msaa",
                            "display.smaa", "display.upscaler", "display.ray_light", "ui.name",
                            "ui.scale", "audio.pregame_music", "plugins.autoload", "scripts.autoload", "news.last_read"})
        CHECK_MESSAGE(Config::is_shared_key(key), key);
    for (const char* key : {"display.render_scale", "display.shadows", "display.max_fps", "display.clip_plane",
                            "display.find_trail_style", "display.shoulder_offset",
                            "audio.master", "mouse.sensitivity", "KEYMAPPING_JUMP_1", "gamepad.deadzone",
                            "combat.auto_target_xtarget", "ui.font_face", "game.fast_camp"})
        CHECK_MESSAGE(!Config::is_shared_key(key), key);
}

TEST_CASE("Settings files: ray lighting is opt-in and shared across character switches and restarts") {
    test::ScratchDir tmp("ray_light_settings");
    const auto shared = tmp.path() / "hailstone.ini";
    Config config;
    config.set_int("display.render_preset", 3);
    REQUIRE(config.save_now(shared));
    Config startup;
    REQUIRE(startup.load(shared));
    CHECK_FALSE(startup.get_bool("display.ray_light", false));
    REQUIRE(startup.attach_character(tmp.path() / "One" / "hailstone.ini"));
    startup.set_bool("display.ray_light", true);
    REQUIRE(startup.save_now(shared));
    REQUIRE(startup.attach_character(tmp.path() / "Two" / "hailstone.ini"));
    CHECK(startup.get_bool("display.ray_light", false));
    Config next;
    REQUIRE(next.load(shared));
    CHECK(next.get_bool("display.ray_light", false));
    next.set_bool("display.ray_light", false);
    REQUIRE(next.save_now(shared));
    Config off;
    REQUIRE(off.load(shared));
    CHECK_FALSE(off.get_bool("display.ray_light", true));
    CHECK(off.get_int("display.render_preset", 0) == 3);
}

TEST_CASE("Settings files: the next renderer is shared by login and every character") {
    test::ScratchDir tmp("next_renderer");
    const auto shared = tmp.path() / "hailstone.ini";
    Config config;
    config.set("display.renderer", "dx12");
    REQUIRE(config.save_now(shared));
    REQUIRE(config.attach_character(tmp.path() / "One" / "hailstone.ini"));
    CHECK(config.get_string("display.renderer") == "dx12");
    config.set("display.renderer", "opengl");
    REQUIRE(config.save_now(shared));
    REQUIRE(config.attach_character(tmp.path() / "Two" / "hailstone.ini"));
    CHECK(config.get_string("display.renderer") == "opengl");
    Config next;
    REQUIRE(next.load(shared));
    CHECK(next.get_string("display.renderer") == "opengl");
}

TEST_CASE("Settings files: Find trail choice is restored independently for each character") {
    test::ScratchDir tmp("find_trail_settings");
    const auto shared = tmp.path() / "hailstone.ini";
    const auto one = tmp.path() / "One" / "hailstone.ini";
    const auto two = tmp.path() / "Two" / "hailstone.ini";
    Config config;
    REQUIRE(config.save(shared));
    REQUIRE(config.attach_character(one));
    CHECK(config.get_int("display.find_trail_style", 0) == 0);
    config.set_int("display.find_trail_style", 1);
    REQUIRE(config.save(shared));
    REQUIRE(config.attach_character(two));
    CHECK(config.get_int("display.find_trail_style", 0) == 0);
    REQUIRE(config.attach_character(one));
    CHECK(config.get_int("display.find_trail_style", 0) == 1);
    config.detach_character();
    CHECK(config.get_int("display.find_trail_style", 0) == 0);
}

TEST_CASE("Settings files: offscreen group indicators start disabled and follow each character") {
    using app::GroupIndicatorOptions;
    test::ScratchDir tmp("group_indicator_settings");
    const auto shared = tmp.path() / "hailstone.ini";
    const auto one = tmp.path() / "One" / "hailstone.ini";
    const auto two = tmp.path() / "Two" / "hailstone.ini";
    Config config;
    REQUIRE(config.save_now(shared));
    REQUIRE(config.attach_character(one));
    auto options = GroupIndicatorOptions::load(config);
    CHECK_FALSE(options.enabled);
    CHECK(options.numbers);
    CHECK_FALSE(options.compact);
    CHECK(options.height == 4);
    CHECK(options.inset == 10);
    CHECK_FALSE(options.option("unrelated"));
    CHECK_FALSE(options.set(config, "unrelated", 1));
    REQUIRE(options.set(config, "group_indicators", 1));
    REQUIRE(options.set(config, "group_indicator_numbers", 0));
    REQUIRE(options.set(config, "group_indicator_compact", 1));
    REQUIRE(options.set(config, "group_indicator_height", 31));
    REQUIRE(options.set(config, "group_indicator_inset", -1));
    const std::pair<std::string_view, int> custom[] = {
        {"group_indicator_all", 1}, {"group_indicator_name", 0}, {"group_indicator_elevation", 0},
        {"group_indicator_rear", 0}, {"group_indicator_distance", 1}, {"group_indicator_health", 1},
        {"group_indicator_background", 0}, {"group_indicator_placement", GroupIndicatorOptions::Top},
        {"group_indicator_shape", GroupIndicatorOptions::Chevron}, {"group_indicator_size", 125},
        {"group_indicator_opacity", 90}, {"group_indicator_fade", 50}, {"group_indicator_fade_span", 300},
        {"group_indicator_fade_min", 0}, {"group_indicator_color_text", 0}, {"group_indicator_color_panel", 0xaabbee},
        {"group_indicator_color_above", 0x123456}, {"group_indicator_color_level", 0xabcdef},
        {"group_indicator_color_below", 0xffffff},
    };
    for (const auto& [key, value] : custom) {
        CHECK(options.option(key) != value);
        REQUIRE(options.set(config, key, value));
        CHECK(options.option(key) == value);
    }
    CHECK(options.enabled);
    CHECK(options.height == 30);
    CHECK(options.inset == 4);
    REQUIRE(config.save_now(shared));
    REQUIRE(config.attach_character(two));
    options = GroupIndicatorOptions::load(config);
    for (const auto& setting : custom)
        CHECK(options.option(setting.first) == GroupIndicatorOptions{}.option(setting.first));
    CHECK_FALSE(options.enabled);
    CHECK(options.numbers);
    CHECK_FALSE(options.compact);
    CHECK(options.height == 4);
    CHECK(options.inset == 10);

    Config restarted;
    REQUIRE(restarted.load(shared));
    REQUIRE(restarted.attach_character(one));
    options = GroupIndicatorOptions::load(restarted);
    CHECK(options.option("group_indicators") == 1);
    CHECK(options.option("group_indicator_numbers") == 0);
    CHECK(options.option("group_indicator_compact") == 1);
    CHECK(options.option("group_indicator_height") == 30);
    CHECK(options.option("group_indicator_inset") == 4);
    for (const auto& [key, value] : custom) CHECK(options.option(key) == value);
    REQUIRE(options.set(restarted, "group_indicator_color_below", -1));
    CHECK(options.color_below == GroupIndicatorOptions{}.color_below);
    CHECK(options.color_text == 0);
    // Hand-edited values go through the same limits as live edits.
    restarted.set_int("display.group_indicator_height", -5);
    restarted.set_int("display.group_indicator_inset", 100);
    restarted.set_int("display.group_indicator_fade_span", 0);
    restarted.set_int("display.group_indicator_placement", 7);
    restarted.set_int("display.group_indicator_opacity", -30);
    restarted.set_int("display.group_indicator_color_panel", 0x1000000);
    options = GroupIndicatorOptions::load(restarted);
    CHECK(options.height == 0);
    CHECK(options.inset == 80);
    CHECK(options.fade_span == 10);
    CHECK(options.placement == GroupIndicatorOptions::Bottom);
    CHECK(options.opacity == 20);
    CHECK(options.color_panel == GroupIndicatorOptions{}.color_panel);
    restarted.detach_character();
    CHECK_FALSE(GroupIndicatorOptions::load(restarted).enabled);
}

TEST_CASE("Settings files: each line of the log file starts with its time") {
    TempDir tmp("log_time");
    const fs::path file = tmp.path / "logs" / "test.log";
    REQUIRE(log::open_file(file));
    log::info("timed line");
    log::close_file();
    const std::string text = read(file);
    CAPTURE(text);
    CHECK(std::regex_search(text, std::regex(R"((^|\n)\[\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}\] )"
                                             R"(\[info\] timed line\n)")));
}

TEST_CASE("Settings files: the log file stops at its limit with a line saying so") {
    TempDir tmp("log_limit");
    const fs::path file = tmp.path / "logs" / "test.log";
    log::set_file_limit(300);
    REQUIRE(log::open_file(file));
    for (int i = 0; i < 100; ++i) log::info("line {} of a run that logs a lot", i);
    log::close_file();
    log::set_file_limit(0);
    const std::string text = read(file);
    CHECK(text.size() < 500);
    CHECK(text.find("line 0 ") != std::string::npos);
    CHECK(text.find("line 99 ") == std::string::npos);
    CHECK(text.find("reached its limit of 300 bytes") != std::string::npos);
    // The next open starts a new file with the limit back to the default.
    REQUIRE(log::open_file(file));
    for (int i = 0; i < 100; ++i) log::info("line {} again", i);
    log::close_file();
    CHECK(read(file).find("line 99 again") != std::string::npos);
}

namespace {
bool has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }
std::size_t count_of(const std::string& text, std::string_view part) {
    std::size_t n = 0;
    for (std::size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++n;
    return n;
}
} // namespace

TEST_CASE("Settings files: a run's log is named by its start time and process id") {
    TempDir tmp("log_run_name");
    const fs::path logs = tmp.path / "logs";
    const std::time_t start = 1765980022; // 2025-12-17 14:00:22 UTC
    const auto tm = platform::local_time(start);
    REQUIRE(tm);
    const std::string prefix = std::format("{:04}{:02}{:02}-{:02}{:02}{:02}-{}", tm->tm_year + 1900, tm->tm_mon + 1,
                                           tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, platform::process_id());
    REQUIRE(log::open_run_log(logs, "test", start));
    CHECK(log::file_path() == logs / (prefix + "-test.log"));
    log::info("first");
    log::close_file();
    CHECK(has(read(logs / (prefix + "-test.log")), "first"));
}

TEST_CASE("Settings files: the log moves to the character's file with the start copied in") {
    TempDir tmp("log_switch");
    const fs::path logs = tmp.path / "logs";
    REQUIRE(log::open_run_log(logs, "hailstone"));
    const fs::path start = log::file_path();
    const std::string prefix = path_utf8(start.filename()).substr(0, path_utf8(start.filename()).size() - 14);
    CHECK(path_utf8(start.filename()).ends_with("-hailstone.log"));
    const fs::path mine = logs / (prefix + "_Bob_srv.log");
    log::info("before the world");
    REQUIRE(log::switch_run_log("Bob_srv"));
    CHECK(log::file_path() == mine);
    platform::update_crash_log_path(); // the crash report's "log:" line follows
    CHECK(fs::path(platform::crash_log_path()) == mine);
    log::info("in the world");
    REQUIRE(log::switch_run_log("Bob_srv")); // the same character's next zone-in: nothing happens
    log::info("next zone");
    CHECK(log::run_files() == std::vector<fs::path>{mine, start});
    log::close_file();
    const std::string text = read(mine);
    CAPTURE(text);
    CHECK(text.find("before the world") < text.find("the lines above were copied from " + path_utf8(start.filename())));
    CHECK(text.find("the lines above were copied from") < text.find("in the world"));
    CHECK(count_of(text, "copied from") == 1);
    CHECK(has(text, "next zone"));
    const std::string first = read(start);
    CHECK(has(first, "before the world"));
    CHECK(has(first, "this run's log goes on in " + path_utf8(mine.filename())));
    CHECK_FALSE(has(first, "in the world"));
    // A plain file is not a run: there is nothing to move to.
    REQUIRE(log::open_file(logs / "plain.log"));
    CHECK_FALSE(log::switch_run_log("Bob_srv"));
    CHECK(log::file_path() == logs / "plain.log");
    log::close_file();
}

TEST_CASE("Settings files: a second character in one run gets its own log, each naming the other") {
    TempDir tmp("log_switch_two");
    const fs::path logs = tmp.path / "logs";
    REQUIRE(log::open_run_log(logs, "hailstone"));
    const fs::path start = log::file_path();
    log::info("start");
    REQUIRE(log::switch_run_log("Ann_srv"));
    const fs::path ann = log::file_path();
    log::info("ann first");
    REQUIRE(log::switch_run_log("Bob_srv"));
    const fs::path bob = log::file_path();
    log::info("bob");
    REQUIRE(log::switch_run_log("Ann_srv")); // back to the first: written on, not started again
    CHECK(log::file_path() == ann);
    log::info("ann again");
    CHECK(log::run_files() == std::vector<fs::path>{ann, start, bob});
    log::close_file();
    const std::string a = read(ann), b = read(bob);
    const std::string ann_name = path_utf8(ann.filename()), bob_name = path_utf8(bob.filename());
    CAPTURE(a);
    CAPTURE(b);
    CHECK(has(a, "start"));
    CHECK(a.find("ann first") < a.find("this run's log goes on in " + bob_name));
    CHECK(a.find("this run logged to " + bob_name + " until now") < a.find("ann again"));
    CHECK_FALSE(has(b, "start"));
    CHECK(b.find("this run logged to " + ann_name + " until now") < b.find("bob"));
    CHECK(has(b, "this run's log goes on in " + ann_name));
}

TEST_CASE("Settings files: switching characters preserves the log limit, including handoff lines") {
    test::ScratchDir tmp("log_switch_limit");
    struct ResetLog {
        ~ResetLog() {
            log::close_file();
            log::set_file_limit(0);
        }
    } reset;
    log::set_file_limit(512);
    REQUIRE(log::open_run_log(tmp.path(), "hailstone"));
    REQUIRE(log::switch_run_log("Ann_srv"));
    const auto ann = log::file_path();
    SUBCASE("a full file gets no more messages or handoffs") {
        for (int i = 0; i < 10; ++i) log::info("{}", std::string(100, 'x'));
    }
    SUBCASE("many short visits count toward one limit") {
        for (int i = 0; i < 6; ++i) {
            REQUIRE(log::switch_run_log("Bob_srv"));
            REQUIRE(log::switch_run_log("Ann_srv"));
        }
    }
    const std::string full = read(ann);
    CHECK(count_of(full, "reached its limit") == 1);
    CHECK(full.size() < 800);
    REQUIRE(log::switch_run_log("Bob_srv"));
    REQUIRE(log::switch_run_log("Ann_srv"));
    log::info("after returning");
    CHECK(read(ann) == full);
}

TEST_CASE("Settings files: a run's other logs and a character's last run are found by their names") {
    TempDir tmp("log_run_files");
    const fs::path logs = tmp.path / "logs";
    fs::create_directories(logs);
    const auto now = fs::file_time_type::clock::now();
    auto make = [&](const char* name, int hours_ago) {
        std::ofstream(logs / name) << name;
        fs::last_write_time(logs / name, now - std::chrono::hours(hours_ago));
        return logs / name;
    };
    const fs::path ann_old = make("20261201-100000-111_Ann_srv.log", 30);
    make("20261201-100000-111-hailstone.log", 31);
    make("20261130-080000-2222_Ann_srv.log", 50);
    const fs::path start = make("20261202-090000-222-hailstone.log", 3);
    const fs::path ann = make("20261202-090000-222_Ann_srv.log", 1);
    const fs::path bob = make("20261202-090000-222_Bob_srv.log", 2);
    make("20261202-090001-222_Ann_srv.log", 40); // another run: a second later
    for (const char* other : {"hailstone.log", "hailstone.1.log", "20261202-090000-x_Ann.log", "2026120-090000-1_a.log",
                              "20261202-0900-1_a.log", "20261202-090000-1_.log", "20261202-090000-1.log",
                              "20261202-090000-1_a.txt"})
        make(other, 100);
    make("20261202-090000-222-backup.log", 100);
    make("20261202-090000-222_Ann.log", 100);
    CHECK(log::files_of_run(bob) == std::vector<fs::path>{bob, ann, start});
    CHECK(log::previous_run_file(ann) == ann_old);
    CHECK(log::previous_run_file(bob).empty());
    for (const char* other : {"hailstone.log", "20261202-090000-x_Ann.log", "2026120-090000-1_a.log",
                              "20261202-0900-1_a.log", "20261202-090000-1_.log", "20261202-090000-1.log",
                              "20261202-090000-1_a.txt"}) {
        CHECK_MESSAGE(log::files_of_run(logs / other).empty(), other);
        CHECK_MESSAGE(log::previous_run_file(logs / other).empty(), other);
    }
}

TEST_CASE("Settings files: of each log name the newest runs stay, and the recent ones") {
    TempDir tmp("log_cleanup");
    const fs::path logs = tmp.path / "logs";
    fs::create_directories(logs);
    const auto now = fs::file_time_type::clock::now();
    auto make = [&](const std::string& name, int hours_ago) {
        std::ofstream(logs / name) << "old";
        fs::last_write_time(logs / name, now - std::chrono::hours(hours_ago));
    };
    // Eight of Ann's, days old, the newest first, and one an hour old; seven start-up files, days old. Files named
    // otherwise (an earlier version's) are left alone.
    for (int i = 0; i < 8; ++i) make("20261201-100000-" + std::to_string(100 + i) + "_Ann_srv.log", 24 * (2 + i));
    make("20261210-100000-200_Ann_srv.log", 1);
    for (int i = 0; i < 7; ++i) {
        const auto prefix = "20261201-100000-" + std::to_string(400 + i);
        for (const char* suffix : {"-backup.log", "_Ann.log", "_Ann_.log", "-viewer.log", "-box.log"})
            make(prefix + suffix, 24 * (2 + i));
    }
    for (int i = 0; i < 7; ++i) make("20261201-100000-" + std::to_string(300 + i) + "-hailstone.log", 24 * (2 + i));
    for (const char* other : {"hailstone.log", "hailstone.1.log", "hailstone.1234.log", "viewer.log"})
        make(other, 24 * 30);
    REQUIRE(log::open_run_log(logs, "hailstone"));
    const fs::path mine = log::file_path();
    log::close_file();
    CHECK(fs::exists(mine));
    CHECK(fs::exists(logs / "20261210-100000-200_Ann_srv.log"));
    for (int i = 0; i < 7; ++i) {
        const auto prefix = "20261201-100000-" + std::to_string(400 + i);
        for (const char* suffix : {"-backup.log", "_Ann.log", "_Ann_.log"})
            CHECK(fs::exists(logs / (prefix + suffix)));
        CHECK(fs::exists(logs / (prefix + "-viewer.log")) == (i < 5));
        CHECK(fs::exists(logs / (prefix + "-box.log")) == (i < 5));
    }
    for (int i = 0; i < 8; ++i)
        CHECK_MESSAGE(fs::exists(logs / ("20261201-100000-" + std::to_string(100 + i) + "_Ann_srv.log")) == (i < 4), i);
    for (int i = 0; i < 7; ++i)
        CHECK_MESSAGE(fs::exists(logs / ("20261201-100000-" + std::to_string(300 + i) + "-hailstone.log")) == (i < 5),
                      i);
    for (const char* other : {"hailstone.log", "hailstone.1.log", "hailstone.1234.log", "viewer.log"})
        CHECK_MESSAGE(fs::exists(logs / other), other);
}

TEST_CASE("Settings files: a shared key a character's file still holds moves to hailstone.ini when it has none") {
    test::ScratchDir tmp("shared_key_moves");
    const auto one = tmp.path() / "One" / "hailstone.ini";
    {
        Config old; // a character's file from before display.upscaler was shared
        old.set("display.upscaler", "fsr3");
        old.set("display.render_scale", "67");
        std::filesystem::create_directories(one.parent_path());
        REQUIRE(old.save(one));
    }
    Config config;
    REQUIRE(config.attach_character(one));
    CHECK(config.get_string("display.upscaler") == "fsr3");
    config.detach_character();
    CHECK(config.get_string("display.upscaler") == "fsr3"); // kept in the shared settings
    CHECK_FALSE(config.get("display.render_scale"));       // a character's own stays its own

    Config set_globally; // hailstone.ini's own value wins over a stale one in the character's file
    set_globally.set("display.upscaler", "taa");
    REQUIRE(set_globally.attach_character(one));
    CHECK(set_globally.get_string("display.upscaler") == "taa");
}

TEST_CASE("Settings files: a key hailstone.ini gained since a character's first entry is copied into its file") {
    test::ScratchDir tmp("new_key_copied");
    const fs::path shared_file = tmp.path() / "hailstone.ini";
    const fs::path one = tmp.path() / "One" / "hailstone.ini";
    Config c;
    c.set("display.render_scale", "100");
    c.set("gamepad.bind.a", "jump");
    REQUIRE(c.save(shared_file));
    REQUIRE(c.attach_character(one)); // the first entry: a copy of hailstone.ini's keys as they are now
    c.erase("gamepad.bind.a");        // cleared by the character: back to its default
    REQUIRE(c.save(shared_file));
    c.detach_character();

    // Set in hailstone.ini after the character's file was made (the animation packs, say), and a key the file has.
    c.set("display.animation_packs", "animation_test");
    c.set("display.render_scale", "75");
    REQUIRE(c.save(shared_file));

    REQUIRE(c.attach_character(one));
    CHECK(c.get_string("display.animation_packs") == "animation_test"); // new to the character: hailstone.ini's
    CHECK(c.get_string("display.render_scale") == "100");               // its own value stays
    CHECK_FALSE(c.get("gamepad.bind.a"));                               // cleared stays cleared
    for (const auto& e : c.entries()) CHECK(e.first != Config::kCleared);
    Config disk;
    REQUIRE(disk.load(one));
    CHECK(disk.get_string("display.animation_packs") == "animation_test"); // written into the file: its own now
    CHECK_FALSE(disk.get("gamepad.bind.a"));

    // Copied once: a later change in hailstone.ini does not reach it.
    c.detach_character();
    c.set("display.animation_packs", "");
    REQUIRE(c.save(shared_file));
    REQUIRE(c.attach_character(one));
    CHECK(c.get_string("display.animation_packs") == "animation_test");

    // Setting a cleared key again takes it off the list; cleared again, it stays cleared.
    c.set("gamepad.bind.a", "duck");
    c.erase("gamepad.bind.a");
    REQUIRE(c.save(shared_file));
    c.detach_character();
    REQUIRE(c.attach_character(one));
    CHECK_FALSE(c.get("gamepad.bind.a"));
}
