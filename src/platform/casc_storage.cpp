#include "platform/casc_storage.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include <CascLib.h>

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "core/path_utf8.h"

namespace hailstone::platform {

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

std::string casc_error(std::string_view what) {
    const DWORD code = GetCascError();
    // Not a switch: on POSIX, CascPort.h makes several of these one errno value (ENOENT for both "not found"s).
    static constexpr std::pair<DWORD, std::string_view> kWhy[] = {
        {ERROR_FILE_NOT_FOUND, "not found"},
        {ERROR_PATH_NOT_FOUND, "path not found"},
        {ERROR_ACCESS_DENIED, "access denied"},
        {ERROR_BAD_FORMAT, "not in a format CascLib reads"},
        {ERROR_FILE_CORRUPT, "damaged"},
        {ERROR_FILE_ENCRYPTED, "encrypted with a key not known"},
        {ERROR_NOT_ENOUGH_MEMORY, "out of memory"},
    };
    for (const auto& [c, why] : kWhy)
        if (c == code) return std::string(what) + ": " + std::string(why);
    return std::string(what) + ": CascLib error " + std::to_string(code);
}

struct FileHandle {
    HANDLE h = nullptr;
    ~FileHandle() {
        if (h) CascCloseFile(h);
    }
};

} // namespace

std::optional<std::uint32_t> casc_locale_flag(std::string_view locale) {
    static constexpr std::pair<std::string_view, std::uint32_t> kLocales[] = {
        {"enUS", CASC_LOCALE_ENUS}, {"koKR", CASC_LOCALE_KOKR}, {"frFR", CASC_LOCALE_FRFR},
        {"deDE", CASC_LOCALE_DEDE}, {"zhCN", CASC_LOCALE_ZHCN}, {"esES", CASC_LOCALE_ESES},
        {"zhTW", CASC_LOCALE_ZHTW}, {"enGB", CASC_LOCALE_ENGB}, {"enCN", CASC_LOCALE_ENCN},
        {"enTW", CASC_LOCALE_ENTW}, {"esMX", CASC_LOCALE_ESMX}, {"ruRU", CASC_LOCALE_RURU},
        {"ptBR", CASC_LOCALE_PTBR}, {"itIT", CASC_LOCALE_ITIT}, {"ptPT", CASC_LOCALE_PTPT},
    };
    for (const auto& [name, flag] : kLocales)
        if (iequals(name, locale)) return flag;
    return std::nullopt;
}

CascStorage::~CascStorage() {
    if (handle_) CascCloseStorage(handle_);
}

std::unique_ptr<CascStorage> CascStorage::open(const std::filesystem::path& folder, std::string_view product,
                                               std::string_view locale) {
    const auto flag = casc_locale_flag(locale.empty() ? std::string_view("enUS") : locale);
    if (!flag) throw std::runtime_error("CASC: no locale " + std::string(locale));
    std::unique_ptr<CascStorage> s(new CascStorage());
    s->folder_ = folder;
    s->product_ = product;
    // Narrow strings: CascLib is built for them (not CASC_UNICODE); on Windows the client's manifest makes them UTF-8.
    const std::string path = path_utf8(folder);
    CASC_OPEN_STORAGE_ARGS args = {};
    args.Size = sizeof(args);
    args.szLocalPath = path.c_str();
    args.szCodeName = s->product_.empty() ? nullptr : s->product_.c_str();
    args.dwLocaleMask = *flag;
    // Neither online (false) nor CASC_FEATURE_ALLOW_DOWNLOAD: a file the install lacks is missing, never fetched.
    HANDLE h = nullptr;
    if (!CascOpenStorageEx(nullptr, &args, false, &h)) throw std::runtime_error(casc_error("CASC " + path));
    s->handle_ = h;
    return s;
}

std::optional<std::vector<std::byte>> CascStorage::read_open(const void* what, unsigned flags,
                                                             const std::string& label) const {
    std::lock_guard lock(mutex_);
    FileHandle f;
    if (!CascOpenFile(handle_, what, 0, flags, &f.h)) {
        if (GetCascError() == ERROR_FILE_NOT_FOUND) return std::nullopt;
        throw std::runtime_error(casc_error("CASC " + label));
    }
    ULONGLONG size = 0;
    if (!CascGetFileSize64(f.h, &size)) throw std::runtime_error(casc_error("CASC " + label + " (its size)"));
    if (size > kMaxFileSize)
        throw std::runtime_error("CASC " + label + ": " + std::to_string(size) + " bytes, past the largest read");
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    std::size_t done = 0;
    while (done < bytes.size()) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - done, 1u << 24));
        if (!CascReadFile(f.h, bytes.data() + done, want, &got))
            throw std::runtime_error(casc_error("CASC " + label));
        if (got == 0) throw std::runtime_error("CASC " + label + ": ends before its size");
        done += got;
    }
    return bytes;
}

std::optional<std::vector<std::byte>> CascStorage::read(std::uint32_t id) const {
    return read_open(CASC_FILE_DATA_ID(id), CASC_OPEN_BY_FILEID, "file " + std::to_string(id));
}

std::optional<std::vector<std::byte>> CascStorage::read_zero_filling(std::uint32_t id) const {
    return read_open(CASC_FILE_DATA_ID(id), CASC_OPEN_BY_FILEID | CASC_OVERCOME_ENCRYPTED,
                     "file " + std::to_string(id));
}

bool CascStorage::has(std::uint32_t id) const {
    std::lock_guard lock(mutex_);
    FileHandle f;
    return CascOpenFile(handle_, CASC_FILE_DATA_ID(id), 0, CASC_OPEN_BY_FILEID, &f.h);
}

std::optional<std::vector<std::byte>> CascStorage::read_named(std::string_view name) const {
    std::string n(name);
    for (char& c : n)
        if (c == '/') c = '\\';
    return read_open(n.c_str(), CASC_OPEN_BY_NAME, n);
}

} // namespace hailstone::platform
