#include "assets/look_jobs.h"

#include <algorithm>
#include <charconv>

namespace hailstone::assets {

namespace {

std::string escaped(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\t') out += ' ';
        else if (c != '\r') out += c;
    }
    return out;
}

std::string unescaped(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            const char next = text[++i];
            out += next == 'n' ? '\n' : next;
            continue;
        }
        out += text[i];
    }
    return out;
}

// The look's prefix in the list: none for a creature's.
std::string kind_prefix(LookKind kind) {
    switch (kind) {
    case LookKind::Item: return "item:";
    case LookKind::Spell: return "spell:";
    case LookKind::Creature: break;
    }
    return {};
}

// A file inside the list's folder: relative, with no ".." part and no drive or root.
bool inside(std::string_view file) {
    if (file.empty() || file.front() == '/' || file.front() == '\\' || file.find(':') != std::string_view::npos)
        return false;
    std::size_t at = 0;
    while (at <= file.size()) {
        const std::size_t end = std::min(file.find_first_of("/\\", at), file.size());
        if (file.substr(at, end - at) == "..") return false;
        at = end + 1;
    }
    return true;
}

} // namespace

std::string write_look_jobs(const std::vector<LookJob>& jobs, const std::vector<std::string>& header) {
    std::string text;
    for (const std::string& h : header) text += "# " + h + "\n";
    for (const LookJob& j : jobs)
        text += kind_prefix(j.kind) + std::to_string(j.look) + "\t" + escaped(j.file) + "\t" +
                escaped(j.comment) + "\n";
    return text;
}

std::vector<LookJob> parse_look_jobs(std::string_view text, std::vector<std::string>* problems) {
    std::vector<LookJob> jobs;
    std::size_t line_number = 0;
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = text.find('\n', at);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(at, end - at);
        at = end + 1;
        ++line_number;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty() || line.front() == '#') continue;
        auto bad = [&](std::string_view why) {
            if (problems) problems->push_back("line " + std::to_string(line_number) + ": " + std::string(why));
        };
        const std::size_t tab = line.find('\t');
        LookJob j;
        std::string_view look = line.substr(0, tab);
        for (const LookKind kind : {LookKind::Item, LookKind::Spell})
            if (look.starts_with(kind_prefix(kind))) {
                j.kind = kind;
                look.remove_prefix(kind_prefix(kind).size());
                break;
            }
        const auto [p, ec] = std::from_chars(look.data(), look.data() + look.size(), j.look);
        if (ec != std::errc{} || p != look.data() + look.size() || j.look < 1) {
            bad("the look is a number above 0, or item: or spell: and one");
            continue;
        }
        if (tab == std::string_view::npos) {
            bad("no file");
            continue;
        }
        const std::string_view rest = line.substr(tab + 1);
        const std::size_t tab2 = rest.find('\t');
        j.file = unescaped(rest.substr(0, tab2));
        if (!inside(j.file)) {
            bad("the file is a path inside the list's folder");
            continue;
        }
        if (tab2 != std::string_view::npos) j.comment = unescaped(rest.substr(tab2 + 1));
        jobs.push_back(std::move(j));
    }
    return jobs;
}

} // namespace hailstone::assets
