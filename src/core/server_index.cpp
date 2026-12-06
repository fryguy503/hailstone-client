#include "core/server_index.h"

#include <algorithm>
#include <charconv>
#include <system_error>

#include "core/addon_manifest.h"
#include "core/update_manifest.h"

namespace hailstone {

namespace {

constexpr std::size_t kMaxServers = 1000;
constexpr std::size_t kMaxAddons = 16;   // a server's
constexpr std::size_t kMaxName = 64;     // bytes
constexpr std::size_t kMaxDesc = 200;    // characters
constexpr std::size_t kMaxDescBytes = 800;
constexpr std::size_t kMaxUrl = 200;     // bytes
constexpr std::string_view kSignature = "signature ";

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// The next space-separated field of `line` from `at`; `at` moves past it.
std::string_view next_field(std::string_view line, std::size_t& at) {
    while (at < line.size() && line[at] == ' ') ++at;
    const std::size_t start = at;
    while (at < line.size() && line[at] != ' ') ++at;
    return line.substr(start, at - start);
}

// A login server's host: letters, digits, '-' and '.', as a server profile's address is typed.
bool host_ok(std::string_view s) {
    if (s.empty() || s.size() > 253) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.'))
            return false;
    return true;
}

bool printable(std::string_view s) {
    for (char c : s)
        if (static_cast<unsigned char>(c) < ' ' || c == 0x7f) return false;
    return true;
}

// UTF-8 characters: every byte but the continuation bytes.
std::size_t characters(std::string_view s) {
    return static_cast<std::size_t>(std::count_if(s.begin(), s.end(), [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    }));
}

// A link the list may open: https, one field, printable, not too long.
bool url_ok(std::string_view s) {
    constexpr std::string_view kHttps = "https://";
    if (s.size() <= kHttps.size() || s.size() > kMaxUrl || !s.starts_with(kHttps)) return false;
    for (char c : s)
        if (static_cast<unsigned char>(c) <= ' ' || c == 0x7f) return false;
    return true;
}

std::nullopt_t fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return std::nullopt;
}

} // namespace

bool server_index_id_ok(std::string_view id) {
    if (id.empty() || id.size() > 32) return false;
    for (std::size_t i = 0; i < id.size(); ++i) {
        const char c = id[i];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!alnum && (i == 0 || c != '-')) return false;
    }
    return true;
}

std::optional<ServerIndex> parse_server_index(std::string_view text, const Ed25519PublicKey& key, std::string* error) {
    if (text.size() > kMaxServerIndexBytes) return fail(error, "the server index is too large");
    // The same signature line as the update manifest's (core/update_manifest.h).
    const std::string_view body = update_manifest_signed_part(text);
    if (body.size() == text.size()) return fail(error, "the server index is not signed");
    std::string_view sig_line = text.substr(body.size());
    if (!sig_line.empty() && sig_line.back() == '\n') sig_line.remove_suffix(1);
    if (!sig_line.empty() && sig_line.back() == '\r') sig_line.remove_suffix(1);
    if (sig_line.find('\n') != std::string_view::npos)
        return fail(error, "the server index has lines after its signature");
    auto signature = hex_decode<64>(sig_line.substr(kSignature.size()));
    if (!signature) return fail(error, "the server index's signature is not readable");
    if (!ed25519_verify(*signature, key, body))
        return fail(error, "the server index's signature does not match the release key");

    ServerIndex index;
    bool header = false;
    std::size_t at = 0;
    int line_no = 0;
    while (at < body.size()) {
        std::size_t nl = body.find('\n', at);
        if (nl == std::string_view::npos) nl = body.size();
        std::string_view line = body.substr(at, nl - at);
        at = nl + 1;
        ++line_no;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        std::size_t pos = 0;
        const std::string_view record = next_field(line, pos);
        if (record.empty() || record[0] == '#') continue;
        const std::string where = "line " + std::to_string(line_no) + " of the server index";
        if (!header) {
            const std::string_view kind = next_field(line, pos);
            if (record != "hailstone-server-index" || !trim(line.substr(pos)).empty())
                return fail(error, "this is not a server index");
            if (kind != "1") return fail(error, "the server index is a newer kind (" + std::string(kind) + ")");
            header = true;
            continue;
        }
        if (record == "serial") {
            const std::string_view n = next_field(line, pos);
            std::uint64_t v = 0;
            auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), v);
            if (index.serial || n.empty() || ec != std::errc{} || end != n.data() + n.size() || v == 0 ||
                !trim(line.substr(pos)).empty())
                return fail(error, where + " is not a serial");
            index.serial = v;
            continue;
        }
        if (record == "server") {
            const std::string_view id = next_field(line, pos), host = next_field(line, pos),
                                   port_text = next_field(line, pos);
            int port = 0;
            auto [end, ec] = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
            if (!server_index_id_ok(id) || !host_ok(host) || port_text.empty() || ec != std::errc{} ||
                end != port_text.data() + port_text.size() || port < 1 || port > 65535 ||
                !trim(line.substr(pos)).empty())
                return fail(error, where + " is not a server");
            if (index.servers.size() >= kMaxServers) return fail(error, "the server index has too many servers");
            for (const auto& s : index.servers)
                if (s.id == id) return fail(error, where + " repeats a server");
            ServerIndexEntry e;
            e.id = std::string(id);
            e.host = std::string(host);
            e.port = port;
            index.servers.push_back(std::move(e));
            continue;
        }
        const bool known = record == "name" || record == "desc" || record == "discord" || record == "web" ||
                           record == "addon";
        if (!known) continue; // a later client's
        const std::string_view id = next_field(line, pos);
        ServerIndexEntry* server = nullptr;
        for (auto& s : index.servers)
            if (s.id == id) server = &s;
        if (!server) return fail(error, where + " names a server the index has not listed above it");
        if (record == "name" || record == "desc") {
            const std::string_view value = trim(line.substr(pos));
            const bool name = record == "name";
            std::string& field = name ? server->name : server->description;
            const bool size_ok = name ? value.size() <= kMaxName
                                      : value.size() <= kMaxDescBytes && characters(value) <= kMaxDesc;
            if (value.empty() || !size_ok || !printable(value))
                return fail(error, where + (name ? " is not a server's name" : " is not a server's description"));
            if (!field.empty()) return fail(error, where + " repeats the server's " + std::string(record));
            field = std::string(value);
        } else if (record == "discord" || record == "web") {
            const std::string_view url = next_field(line, pos);
            if (!url_ok(url) || !trim(line.substr(pos)).empty()) return fail(error, where + " is not an https link");
            std::string& field = record == "discord" ? server->discord : server->website;
            if (!field.empty()) return fail(error, where + " repeats the server's " + std::string(record) + " link");
            field = std::string(url);
        } else { // addon
            const std::string_view name = next_field(line, pos), mode = next_field(line, pos);
            if (!addon_name_ok(name) || (mode != "required" && mode != "recommended") ||
                !trim(line.substr(pos)).empty())
                return fail(error, where + " is not an add-on");
            if (server->addons.size() >= kMaxAddons) return fail(error, where + ": the server names too many add-ons");
            for (const auto& a : server->addons)
                if (lower(a.name) == lower(name)) return fail(error, where + " repeats an add-on");
            server->addons.push_back({std::string(name), mode == "required"});
        }
    }
    if (!header) return fail(error, "this is not a server index");
    for (const auto& s : index.servers) {
        if (s.name.empty()) return fail(error, "the server index's " + s.id + " has no name");
        if (s.description.empty()) return fail(error, "the server index's " + s.id + " has no description");
    }
    std::stable_sort(index.servers.begin(), index.servers.end(), [](const ServerIndexEntry& a, const ServerIndexEntry& b) {
        const std::string la = lower(a.name), lb = lower(b.name);
        return la != lb ? la < lb : a.id < b.id;
    });
    return index;
}

} // namespace hailstone
