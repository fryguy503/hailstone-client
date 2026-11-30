#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ui/clipped_rows.h"

namespace hailstone::app {

class CharacterImportUi {
public:
    static constexpr const char* kWindowName = "Import character settings###character_import";
    enum class Outcome { Add, Replace, Preserve, Match };

    struct File {
        std::string name;
        std::string label;
    };

    struct Source {
        std::string label;
        std::vector<File> files;
    };

    struct Choice {
        std::size_t source = 0;
    };

    struct Row {
        std::string group;
        std::string label;
        std::string incoming;
        std::string current;
        Outcome outcome = Outcome::Add;
    };

    struct Preview {
        // Rows from the same source file are contiguous.
        std::vector<Row> rows;
        std::string error;
    };

    struct Selection {
        // Indices refer to the most recent successful Preview in its original order.
        std::vector<std::size_t> rows;
        bool overwrite = false;
    };

    struct Result {
        bool ok = false;
        std::string message;
        bool can_restore = false;
    };

    struct Callbacks {
        std::function<Preview(const Choice&)> preview;
        std::function<Result(const Selection&)> apply;
        std::function<Result()> restore;
    };

    void open(std::string target, std::vector<Source> sources, std::string scan_error = {}, bool can_restore = false);
    void close();
    bool visible() const { return open_; }
    void draw(const Callbacks& callbacks);

private:
    enum class Page { Source, Review, Overwrite, Result, Restore };

    struct Group {
        std::size_t first;
        std::size_t end;
        bool expanded;
        ui::ClippedRows rows;  // the file's table draws only the rows in view
    };

    struct Counts {
        std::size_t add = 0;
        std::size_t replace = 0;
        std::size_t preserve = 0;
        std::size_t match = 0;
        std::size_t skip = 0;
        std::size_t changes() const { return add + replace + preserve; }
    };

    const Source* source() const;
    void show(Page page);
    void draw_source();
    void draw_review();
    void draw_overwrite();
    void draw_footer(const Callbacks& callbacks);
    bool start_preview(const Callbacks& callbacks);
    Counts counts() const;
    Selection selection(bool overwrite) const;
    void show_result(Result result);

    bool open_ = false;
    bool reset_scroll_ = false;
    bool can_restore_ = false;
    Page page_ = Page::Source;
    std::string target_;
    std::vector<Source> sources_;
    std::string scan_error_;
    std::string preview_error_;
    Choice choice_;
    Preview preview_;
    std::vector<Group> groups_;
    std::vector<bool> included_;
    Result result_;
    // Bumped on every page change: a page's lists measure their rows again.
    std::uint64_t revision_ = 0;
    ui::ClippedRows overwrite_rows_;
};

} // namespace hailstone::app
