// tlodump: the TLO registry as the editor's catalogue JSON: every root the client registered (name, its
// description, the type completion follows, built-in or add-on) and every type's members with their declared result
// types. tools/tlo-vscode (the VS Code extension) loads it through hailstoneTlo.registryDump for completion from
// what the client actually has, add-on TLOs included; `python tools/gen_tlo_catalog.py --dump FILE` compares the
// docs catalogue with it.
//
//   tlodump [--out FILE]    the registry as JSON (default: stdout)
#include <cstdio>
#include <exception>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "mq/tlo.h"

using namespace hailstone::mq;

namespace {

std::string quoted(std::string_view s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    out += '"';
    return out;
}

std::string dump(const Registry& registry) {
    std::string out = "{\n  \"version\": 1,\n  \"source\": \"mq::Registry\",\n  \"roots\": [\n";
    const auto roots = registry.tlo_catalog();
    for (std::size_t i = 0; i < roots.size(); ++i) {
        const auto& entry = roots[i];
        const auto gives = registry.root_type(entry.name);
        out += "    {\"name\": " + quoted(entry.name) + ", \"gives\": " +
               (gives.empty() ? "null" : quoted(gives)) + ", \"index\": \"\", \"doc\": " + quoted(entry.description) +
               ", \"origin\": " + quoted(entry.origin == TloOrigin::Addon ? "addon" : "builtin") + "}";
        out += i + 1 < roots.size() ? ",\n" : "\n";
    }
    out += "  ],\n  \"types\": {\n";
    const auto types = registry.types();
    for (std::size_t i = 0; i < types.size(); ++i) {
        const auto& t = *types[i];
        out += "    " + quoted(t.name) + ": {\n      \"doc\": \"\",\n      \"inherits\": [";
        if (t.parent) out += quoted(t.parent->name);
        out += "],\n      \"members\": [\n";
        bool first = true;
        for (const auto& [name, fn] : t.members) {
            const auto declared = t.member_types.find(name);
            out += first ? "        " : ",\n        ";
            first = false;
            out += "{\"name\": " + quoted(name) + ", \"gives\": " +
                   (declared == t.member_types.end() || !declared->second ? "null" : quoted(declared->second->name)) +
                   ", \"index\": false, \"doc\": null}";
        }
        for (const auto& [name, type] : t.member_types) {
            if (t.members.contains(name)) continue;
            out += first ? "        " : ",\n        ";
            first = false;
            out += "{\"name\": " + quoted(name) + ", \"gives\": " +
                   (type ? quoted(type->name) : "null") + ", \"index\": false, \"doc\": null}";
        }
        out += "\n      ]\n    }";
        out += i + 1 < types.size() ? ",\n" : "\n";
    }
    out += "  }\n}\n";
    return out;
}

} // namespace

int main(int argc, char** argv) {
    std::string out_path;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--out" && i + 1 < argc) {
            out_path = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::fputs("usage: tlodump [--out FILE]\n", stdout);
            return 0;
        } else {
            std::fprintf(stderr, "tlodump: unexpected argument %s\n", argv[i]);
            return 2;
        }
    }
    try {
        Registry registry;
        register_game_tlos(registry);
        const std::string text = dump(registry);
        if (out_path.empty()) {
            std::fwrite(text.data(), 1, text.size(), stdout);
            return 0;
        }
        std::ofstream file(out_path, std::ios::binary);
        if (!file || !file.write(text.data(), static_cast<std::streamsize>(text.size()))) {
            std::fprintf(stderr, "tlodump: cannot write %s\n", out_path.c_str());
            return 1;
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "tlodump: %s\n", e.what());
        return 1;
    }
    return 0;
}
