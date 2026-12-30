#pragma once

#include <array>
#include <cstddef>
#include <optional>

#include "app/settings_profile.h"

namespace hailstone::app {

class SettingsProfilesUi {
public:
    static constexpr const char* kWindowName = "Settings Profiles###settings_profiles";
    enum class Source { Current, Saved, Character, Code };
    struct Row {
        ProfileGroup group{};
        std::string id;
        std::string label;
        std::string current;
        std::string incoming;
        bool portable = false;
        bool automatic = false;
        bool selected = true;
    };
    struct View {
        std::string character;
        std::vector<std::string> profiles;
        std::vector<std::string> characters;
        ProfilePreferences preferences;
        Source source = Source::Current;
        std::string name; // profile name or character label
        std::vector<Row> rows;
        bool can_undo = false;
        std::string message;
        bool error = false;
        std::string code; // non-empty after Share
        bool prompted = false; // trigger awaiting consent
    };
    enum class Action {
        Current, SelectProfile, SelectCharacter, PreviewCode, Save, Remove, Apply, Undo,
        Share, SaveGroup, RemoveGroup, SaveRule, RemoveRule, TestRule
    };
    struct Request {
        Action action{};
        std::string text; // saved profile/group name, or pasted code
        std::size_t index = 0; // character index or rule index for test
        ProfileSelection ids;
        bool overwrite = false;
        ProfileEvent event = ProfileEvent::Login;
        ProfileMode mode = ProfileMode::Ask;
    };

    void open(View view);
    void close();
    bool visible() const { return open_; }
    std::optional<Request> draw();

private:
    enum class Page { Settings, Save, Group, Triggers, Import, Share, Code };
    struct Category {
        std::vector<std::size_t> rows;
        std::size_t selected = 0;
        std::size_t changes = 0;
        std::size_t portable = 0;
        bool expanded = false;
    };

    void recount();
    void select(const ProfileSelection& ids);
    void change_page(Page page);
    void choose_event(ProfileEvent event);
    std::optional<std::size_t> rule_index() const;
    void request(Action action, std::string text = {}, std::size_t index = 0);
    void draw_sources();
    void draw_editor();
    void draw_rules();
    void draw_fields();
    void draw_footer();

    bool open_ = false;
    View view_;
    Page page_ = Page::Settings;
    std::array<Category, static_cast<std::size_t>(ProfileGroup::Count)> categories_;
    std::size_t selected_ = 0, changes_ = 0, portable_ = 0, automatic_ = 0;
    std::array<char, 128> name_{}, group_name_{};
    std::vector<char> paste_;
    ProfileEvent event_ = ProfileEvent::Login;
    ProfileMode mode_ = ProfileMode::Ask;
    std::vector<bool> before_rules_;
    std::optional<Request> confirm_;
    std::optional<Request> submitted_;
};

} // namespace hailstone::app
