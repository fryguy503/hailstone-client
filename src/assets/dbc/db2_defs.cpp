#include "assets/dbc/db2_defs.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>

#include "assets/file_ids.h"
#include "assets/mpq/mpq_archive_set.h"
#include "core/path_utf8.h"
#include "platform/paths.h"

namespace hailstone::assets {

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}

std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const auto nl = text.find('\n');
        out.push_back(trim(text.substr(0, nl)));
        if (nl == std::string_view::npos) break;
        text.remove_prefix(nl + 1);
    }
    return out;
}

bool number(std::string_view s, std::uint32_t& out) {
    if (s.empty() || s.size() > 9) return false;
    out = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') return false;
        out = out * 10 + static_cast<std::uint32_t>(c - '0');
    }
    return true;
}

// An entry line: [$annotations$]Name[<size>][[n]][ // comment].
bool parse_entry(std::string_view line, Db2Column& c) {
    if (const auto comment = line.find("//"); comment != std::string_view::npos) line = trim(line.substr(0, comment));
    if (!line.empty() && line.front() == '$') {
        const auto end = line.find('$', 1);
        if (end == std::string_view::npos) return false;
        std::string_view notes = line.substr(1, end - 1);
        while (!notes.empty()) {
            const auto comma = notes.find(',');
            const std::string_view note = notes.substr(0, comma);
            if (note == "id") c.id = true;
            else if (note == "noninline") c.noninline = true;
            else if (note == "relation") c.relation = true;
            if (comma == std::string_view::npos) break;
            notes.remove_prefix(comma + 1);
        }
        line.remove_prefix(end + 1);
    }
    if (const auto open = line.find('['); open != std::string_view::npos) {
        const auto close = line.find(']', open);
        if (close == std::string_view::npos || !number(line.substr(open + 1, close - open - 1), c.array) ||
            c.array == 0)
            return false;
        line = line.substr(0, open);
    }
    if (const auto open = line.find('<'); open != std::string_view::npos) {
        const auto close = line.find('>', open);
        if (close == std::string_view::npos) return false;
        std::string_view size = line.substr(open + 1, close - open - 1);
        if (!size.empty() && size.front() == 'u') {
            c.is_signed = false;
            size.remove_prefix(1);
        }
        if (!number(size, c.bits) || (c.bits != 8 && c.bits != 16 && c.bits != 32 && c.bits != 64)) return false;
        line = line.substr(0, open);
    }
    c.name = std::string(trim(line));
    return !c.name.empty();
}

} // namespace

const Db2Column* Db2Layout::column(std::string_view name) const {
    for (const Db2Column& c : columns)
        if (c.name == name) return &c;
    return nullptr;
}

std::optional<Db2Layout> parse_dbd(std::string_view text, std::uint32_t layout_hash, std::string* error) {
    char want[16];
    std::snprintf(want, sizeof want, "%08X", layout_hash);
    const auto lines = lines_of(text);
    // Definition blocks are separated by blank lines; the one whose LAYOUT line names the hash is read.
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!lines[i].starts_with("LAYOUT ")) continue;
        bool found = false;
        std::string_view hashes = lines[i].substr(7);
        while (!hashes.empty()) {
            const auto comma = hashes.find(',');
            if (upper(trim(hashes.substr(0, comma))) == want) found = true;
            if (comma == std::string_view::npos) break;
            hashes.remove_prefix(comma + 1);
        }
        if (!found) continue;
        std::size_t at = i;
        while (at > 0 && !lines[at - 1].empty()) --at; // the block's first line
        Db2Layout layout;
        std::int32_t field = 0;
        for (std::size_t j = at; j < lines.size() && !lines[j].empty(); ++j) {
            const std::string_view l = lines[j];
            if (l.starts_with("LAYOUT") || l.starts_with("BUILD") || l.starts_with("COMMENT")) continue;
            Db2Column c;
            if (!parse_entry(l, c)) {
                if (error) *error = "a .dbd entry that does not read: " + std::string(l);
                return std::nullopt;
            }
            if (!c.noninline) c.field = field++;
            layout.columns.push_back(std::move(c));
        }
        return layout;
    }
    if (error) *error = std::string("no layout for hash ") + want;
    return std::nullopt;
}

std::optional<std::uint32_t> db2_manifest_file_id(std::string_view manifest, std::string_view table) {
    // Each table is an object: "tableName": "<name>", ..., "db2FileDataID": <n>, ... }.
    constexpr std::string_view kName = "\"tableName\"";
    std::size_t at = 0;
    while ((at = manifest.find(kName, at)) != std::string_view::npos) {
        at += kName.size();
        std::string_view rest = manifest.substr(at);
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == ':' || rest.front() == '\t'))
            rest.remove_prefix(1);
        if (rest.empty() || rest.front() != '"') continue;
        rest.remove_prefix(1);
        const auto quote = rest.find('"');
        if (quote == std::string_view::npos || rest.substr(0, quote) != table) continue;
        const std::size_t end = rest.find('}');
        const std::string_view object = rest.substr(0, end);
        constexpr std::string_view kId = "\"db2FileDataID\":";
        const auto id_at = object.find(kId);
        if (id_at == std::string_view::npos) return std::nullopt;
        std::string_view digits = trim(object.substr(id_at + kId.size()));
        std::size_t n = 0;
        while (n < digits.size() && digits[n] >= '0' && digits[n] <= '9') ++n;
        std::uint32_t id = 0;
        if (!number(digits.substr(0, n), id)) return std::nullopt;
        return id;
    }
    return std::nullopt;
}

std::filesystem::path shipped_db2_definitions() {
    std::error_code ec;
    for (const auto& dir : {platform::install_dir() / "m2" / "db2" / "dbdef",
                            platform::install_dir() / ".." / "m2" / "db2" / "dbdef", // from hailstone/tools/
                            platform::install_dir() / "hailstone" / "m2" / "db2" / "dbdef"})
        if (std::filesystem::is_directory(dir, ec)) return dir;
    return {};
}

namespace {

std::optional<std::string> read_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

} // namespace

std::optional<Db2NamedTable> Db2NamedTable::read(const MpqArchiveSet& archives, std::string_view table,
                                                 const std::filesystem::path& definitions, std::string* error) {
    auto fail = [&](const std::string& why) -> std::optional<Db2NamedTable> {
        if (error) *error = std::string(table) + ".db2: " + why;
        return std::nullopt;
    };
    if (definitions.empty()) return fail("no table definitions (m2/db2/dbdef/)");
    std::optional<std::vector<std::byte>> bytes;
    try {
        bytes = archives.read_table("DBFilesClient\\" + std::string(table) + ".db2");
        if (!bytes) {
            const auto manifest = read_text(definitions / "manifest.json");
            if (!manifest) return fail("no manifest.json in " + path_utf8(definitions));
            const auto id = db2_manifest_file_id(*manifest, table);
            if (!id) return fail("manifest.json gives it no file");
            bytes = archives.read_table(file_id_name(*id, "db2"));
            if (!bytes) return fail("not in the archive folder or the CASC install (file " + std::to_string(*id) + ")");
        }
    } catch (const std::exception& e) {
        return fail(e.what());
    }
    std::string why;
    auto t = read_db2(*bytes, &why);
    if (!t) return fail(why);
    const auto dbd = read_text(definitions / (std::string(table) + ".dbd"));
    if (!dbd) return fail("no " + std::string(table) + ".dbd in " + path_utf8(definitions));
    auto layout = parse_dbd(*dbd, t->layout_hash(), &why);
    if (!layout) return fail(why + " (a newer build than the definitions: update m2/db2/dbdef/)");
    std::int32_t fields = 0;
    for (const Db2Column& c : layout->columns)
        if (!c.noninline) ++fields;
    if (static_cast<std::uint32_t>(fields) != t->fields())
        return fail("its layout has " + std::to_string(fields) + " fields, the file " + std::to_string(t->fields()));
    return Db2NamedTable(std::move(*t), std::move(*layout));
}

std::uint32_t Db2NamedTable::u32(std::uint32_t row, const Db2Column* c, std::uint32_t index) const {
    if (!c) return 0;
    if (c->noninline) return c->id ? table_.id(row) : c->relation ? table_.parent(row) : 0;
    const auto field = static_cast<std::uint32_t>(c->field);
    // A field not inline is stored as its own value whatever its size; an inline one as elements of its size.
    if (table_.storage(field).kind != 0) return table_.u32(row, field, index);
    if (c->bits == 64) return table_.u32(row, field, index * 2); // the low half
    return table_.u32(row, field, index, c->bits);
}

std::int32_t Db2NamedTable::i32(std::uint32_t row, const Db2Column* c, std::uint32_t index) const {
    const std::uint32_t v = u32(row, c, index);
    if (!c || !c->is_signed || c->bits >= 32 || c->noninline) return static_cast<std::int32_t>(v);
    const auto field = static_cast<std::uint32_t>(c->field);
    if (table_.storage(field).kind != 0) return static_cast<std::int32_t>(v); // signed storage already extends it
    const std::uint32_t sign = std::uint32_t{1} << (c->bits - 1);
    return static_cast<std::int32_t>((v ^ sign) - sign);
}

float Db2NamedTable::f32(std::uint32_t row, const Db2Column* c, std::uint32_t index) const {
    const std::uint32_t v = u32(row, c, index);
    float f = 0.0f;
    std::memcpy(&f, &v, sizeof f);
    return f;
}

std::string_view Db2NamedTable::string(std::uint32_t row, const Db2Column* c, std::uint32_t index) const {
    if (!c || c->noninline) return {};
    return table_.string(row, static_cast<std::uint32_t>(c->field), index);
}

void Db2NamedTable::index_by(const Db2Column* c) {
    if (!c) return;
    auto& by_value = index_[c];
    by_value.clear();
    for (std::uint32_t r = 0; r < rows(); ++r) by_value[u32(r, c)].push_back(r);
}

const std::vector<std::uint32_t>& Db2NamedTable::rows_with(const Db2Column* c, std::uint32_t value) const {
    static const std::vector<std::uint32_t> kNone;
    const auto it = index_.find(c);
    if (it == index_.end()) return kNone;
    const auto found = it->second.find(value);
    return found == it->second.end() ? kNone : found->second;
}

} // namespace hailstone::assets
