#pragma once

// Small key=value settings file. Lines starting with '#' or ';' are comments;
// keys keep their insertion order when saved. Values are stored as text.
// Two clients may run at once with the same hailstone.ini: when the file changed on disk since this Config read or
// wrote it, save() keeps the other program's keys and writes only the keys set or erased here over them.
//
// Hailstone: a character's own settings. While a character layer is attached (attach_character()), every key but the
// shared ones (is_shared_key: the asset folder, add-ons, updates, the login, the window ...) is read from and written
// to the character's file, never hailstone.ini; the file starts as a copy of hailstone.ini's keys the first time the
// character enters. So clients run at once can each play with settings of their own (a lower render scale on a
// second character's client, say).

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hailstone {

namespace core { class FileWriter; }

class Config {
public:
    // Reads the file; returns false (and leaves the config empty) if it cannot be read.
    bool load(const std::filesystem::path& path);
    // Reads key=value lines from text (what load() does with the file's contents).
    void parse(std::string_view text);
    // Hands all keys to the file thread (core/file_writer.h), which writes them through a temporary file renamed
    // over the old one (a crash never leaves half a file; the same text is not written again). When `path` is the
    // file last read or written and another program changed it since, the file thread reads its keys first and only
    // the ones set or erased here since go over them. This config takes the last queued save's merged keys at
    // its next save (or at once, when the file thread is stopped), its own changes since over them.
    // False only when a character layer's save could not be handed over.
    bool save(const std::filesystem::path& path);
    // save(), then waits for the file thread: true once the files hold the keys.
    bool save_now(const std::filesystem::path& path);
    // Reads the file last read or written again when another program wrote it since: its keys, with the ones set or
    // erased here since over them, as save() merges, without writing. False when it did not change (or cannot be read).
    bool refresh();
    std::string to_string() const;

    std::optional<std::string> get(std::string_view key) const;
    std::string get_string(std::string_view key, std::string_view fallback = {}) const;
    int get_int(std::string_view key, int fallback) const;
    bool get_bool(std::string_view key, bool fallback) const;
    // The number the value starts with (strtof, so "1.5x" is 1.5); `fallback` for none, an empty value, NaN or an
    // infinity, which a clamp would not hold.
    float get_float(std::string_view key, float fallback) const;

    void set(std::string_view key, std::string_view value);
    void set_int(std::string_view key, int value) { set(key, std::to_string(value)); }
    void set_bool(std::string_view key, bool value) { set(key, value ? "1" : "0"); }
    void erase(std::string_view key);

    // A value for this run only (a command-line flag of the client: --lighting, --msaa ...): get() gives it over
    // hailstone.ini's and the character's, and save() never writes it. Setting or erasing the key (the Options
    // window) drops it, so the player's own change takes over and is saved as usual.
    void set_run_override(std::string_view key, std::string_view value);

    // The keys as get() sees them: with a character layer, hailstone.ini's shared keys and the character's others
    // (not kCleared).
    std::vector<std::pair<std::string, std::string>> entries() const;

    // The character's settings file over this one (empty `path`: none, as detach_character()). Its keys are read; when
    // it cannot be read (the character's first entry), it starts with this config's keys that are not shared, and is
    // written at once. A key that is not shared and that this config has but the file lacks (one added to
    // hailstone.ini since, and not one the character cleared) is copied into the file, which is then written. Saving
    // the character's keys is save()'s, whatever path it is given. Returns false when the file could not be read or
    // written (the layer is attached all the same).
    bool attach_character(const std::filesystem::path& path);
    void detach_character() { layer_.reset(); layer_path_.clear(); }
    const std::filesystem::path& character_path() const { return layer_path_; }
    // The keys that stay in hailstone.ini with a character layer: those of the client, the login and the window, and
    // those taken only at start.
    static bool is_shared_key(std::string_view key);

    // Hailstone: a box set's other windows (--box-child) keep the window's own settings per character, and never
    // write them to hailstone.ini: display.window_mode, display.resolution and window.* (is_display_key). With it
    // on, those are read from the character's file when it has them, else from hailstone.ini; and written to the
    // character's file, or, before a character is attached, kept in memory (they go to the character's file when it
    // attaches, unless it has its own).
    void set_display_per_character(bool on) { display_per_character_ = on; }
    static bool is_display_key(std::string_view key);
    // The character's file has a value of its own for `key` (false with no character attached).
    bool character_has(std::string_view key) const { return layer_ && layer_->stored(key).has_value(); }

    // In a character's file: the keys the character cleared (erase()), comma-separated, so attach_character does not
    // copy hailstone.ini's value of one back in as a key the file never had.
    static constexpr std::string_view kCleared = "settings.cleared";

    // On a character's file itself, as an attached layer or loaded alone to edit it: adds a key to kCleared, or
    // takes it off. set() and erase() through an attached layer do this on their own.
    void note_cleared(std::string_view key, bool cleared);

private:
    std::vector<std::string> cleared_keys() const;
    Config* layer_for(std::string_view key) const;
    std::optional<std::string> stored(std::string_view key) const; // get() without the run's overrides
    void drop_run_override(std::string_view key);
    void store(std::string_view key, std::string_view value); // set() without dropping a run's override
    std::vector<std::pair<std::string, std::string>> entries_;
    std::vector<std::string> changed_;   // keys set (to a new value) or erased since the last load or save
    std::filesystem::path disk_path_;    // the file last read or written
    std::optional<std::string> disk_text_; // what it held then (or was handed over to hold)
    // Outstanding saves and their result for this file. A load or a change of path starts a new queue.
    struct DiskState;
    std::shared_ptr<DiskState> disk_state_;
    bool adopt_merged();
    bool save_on(core::FileWriter& writer, const std::filesystem::path& path);
    friend struct ConfigTestAccess; // a running file thread while the test suite's shared writer is stopped
    std::unique_ptr<Config> layer_;        // the character's settings (attach_character), none when no character
    std::filesystem::path layer_path_;
    std::vector<std::pair<std::string, std::string>> run_overrides_; // set_run_override's, never saved
    bool display_per_character_ = false;
    bool per_character_display(std::string_view key) const { return display_per_character_ && is_display_key(key); }
    std::vector<std::pair<std::string, std::string>> held_display_; // per_character_display keys with no character yet
};

// The settings file of the client: hailstone.ini in the data folder (platform::config_file()).
std::filesystem::path default_config_path();

} // namespace hailstone
