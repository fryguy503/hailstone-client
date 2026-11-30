#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#endif

#include "platform/process.h"
#include "platform/shared_file.h"
#include "scratch_dir.h"

#if !defined(_WIN32)
#include <grp.h>
#include <pwd.h>
#include <string>
#include <unistd.h>
#endif

using namespace hailstone;
namespace fs = std::filesystem;

namespace {
std::span<const std::byte> bytes(std::string_view text) {
    return std::as_bytes(std::span(text.data(), text.size()));
}

std::string mapped_text(const platform::ReadOnlyMapping& mapping) {
    const auto data = mapping.bytes();
    return {reinterpret_cast<const char*>(data.data()), data.size()};
}

fs::path private_cache(const test::ScratchDir& dir) {
    // macOS's system temp path may itself start with the /var -> /private/var alias.
    return fs::canonical(dir.path()) / "cache";
}

std::size_t temporary_count(const fs::path& directory) {
    std::size_t count = 0;
    for (const auto& entry : fs::directory_iterator(directory))
        if (entry.path().filename().string().starts_with(".tmp-")) ++count;
    return count;
}

void write_file(const fs::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    REQUIRE(static_cast<bool>(out));
}

#if defined(_WIN32)
// Creates the directory `path` with a protected DACL granting the current user and each of `others` full access.
// The descriptor goes on at creation, as the client's own: Wine keeps it then, but reports a DACL set later from
// the directory's Unix mode instead.
bool create_with_dacl(const fs::path& path, std::initializer_list<WELL_KNOWN_SID_TYPE> others) {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD size = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<std::byte> user(size);
    const bool got = size != 0 && ::GetTokenInformation(token, TokenUser, user.data(), size, &size);
    ::CloseHandle(token);
    if (!got) return false;
    const PSID user_sid = reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
    std::vector<std::vector<std::byte>> sids;
    std::vector<EXPLICIT_ACCESS_W> entries;
    auto grant = [&](PSID sid) {
        EXPLICIT_ACCESS_W entry{};
        entry.grfAccessPermissions = FILE_ALL_ACCESS;
        entry.grfAccessMode = GRANT_ACCESS;
        entry.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        entry.Trustee.ptstrName = static_cast<LPWSTR>(sid);
        entries.push_back(entry);
    };
    grant(user_sid);
    for (const auto type : others) {
        DWORD sid_size = SECURITY_MAX_SID_SIZE;
        auto& sid = sids.emplace_back(sid_size);
        if (!::CreateWellKnownSid(type, nullptr, sid.data(), &sid_size)) return false;
    }
    for (auto& sid : sids) grant(sid.data());
    PACL acl = nullptr;
    if (::SetEntriesInAclW(static_cast<ULONG>(entries.size()), entries.data(), nullptr, &acl) != ERROR_SUCCESS)
        return false;
    SECURITY_DESCRIPTOR descriptor{};
    bool ok = ::InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) &&
              ::SetSecurityDescriptorOwner(&descriptor, user_sid, FALSE) &&
              ::SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE) &&
              ::SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED);
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
    ok = ok && ::CreateDirectoryW(path.c_str(), &attributes);
    ::LocalFree(acl);
    return ok;
}
#endif
} // namespace

TEST_CASE("shared_file: a published mapping survives moves and independent opens") {
    test::ScratchDir scratch("shared_mapping");
    const fs::path cache = private_cache(scratch);
    REQUIRE(platform::prepare_private_cache_directory(cache));
    const fs::path blob = cache / "asset.blob";
    auto temporary = platform::CacheTempFile::create(cache);
    REQUIRE(temporary);
    REQUIRE(temporary->write(bytes("asset bytes")));
    REQUIRE(temporary->publish(blob) == platform::PublishResult::Published);
    CHECK(temporary_count(cache) == 0);
    CHECK_FALSE(temporary->write(bytes("late write")));

    platform::ReadOnlyMapping owner;
    const std::byte* original = nullptr;
    {
        auto initial = platform::ReadOnlyMapping::open(blob);
        REQUIRE(initial);
        original = initial->bytes().data();
        owner = std::move(*initial);
        CHECK(initial->bytes().empty());
    }
    CHECK(owner.bytes().data() == original);
    CHECK(mapped_text(owner) == "asset bytes");
    auto other = platform::ReadOnlyMapping::open(blob);
    REQUIRE(other);
    CHECK(mapped_text(*other) == "asset bytes");
    platform::ReadOnlyMapping moved(std::move(owner));
    CHECK(owner.bytes().empty());
    CHECK(moved.bytes().data() == original);
    CHECK(mapped_text(moved) == "asset bytes");
}

TEST_CASE("shared_file: publication never replaces a content key and abandoned files are removed") {
    test::ScratchDir scratch("shared_publish");
    const fs::path cache = private_cache(scratch);
    REQUIRE(platform::prepare_private_cache_directory(cache));
    const fs::path blob = cache / "same-key.blob";
    {
        auto first = platform::CacheTempFile::create(cache);
        REQUIRE(first);
        REQUIRE(first->write(bytes("original")));
        REQUIRE(first->publish(blob) == platform::PublishResult::Published);
    }
    auto existing = platform::ReadOnlyMapping::open(blob);
    REQUIRE(existing);
    {
        auto competitor = platform::CacheTempFile::create(cache);
        REQUIRE(competitor);
        REQUIRE(competitor->write(bytes("replacement")));
        CHECK(competitor->publish(blob) == platform::PublishResult::Exists);
        CHECK(mapped_text(*existing) == "original");
        auto winner = platform::ReadOnlyMapping::open(blob);
        REQUIRE(winner);
        CHECK(mapped_text(*winner) == "original");
    }
    CHECK(temporary_count(cache) == 0);
    {
        auto abandoned = platform::CacheTempFile::create(cache);
        REQUIRE(abandoned);
        REQUIRE(abandoned->write(bytes("partial")));
        CHECK(temporary_count(cache) == 1);
        platform::CacheTempFile moved(std::move(*abandoned));
        CHECK_FALSE(abandoned->write(bytes("moved")));
        CHECK(temporary_count(cache) == 1);
    }
    CHECK(temporary_count(cache) == 0);
    {
        auto wrong_folder = platform::CacheTempFile::create(cache);
        REQUIRE(wrong_folder);
        REQUIRE(wrong_folder->write(bytes("outside")));
        CHECK(wrong_folder->publish(fs::canonical(scratch.path()) / "outside.blob") == platform::PublishResult::Error);
    }
    CHECK(temporary_count(cache) == 0);
    CHECK_FALSE(fs::exists(scratch.path() / "outside.blob"));
}

TEST_CASE("shared_file: an ordinary-folder lock works where a private one is refused") {
    test::ScratchDir scratch("shared_lock_ordinary");
    const fs::path dir = scratch.path() / "update";
    fs::create_directories(dir);
    fs::permissions(dir, fs::perms::others_read | fs::perms::others_exec, fs::perm_options::add);
    const fs::path lock = dir / "install.lock";
#if !defined(_WIN32)
    // The cache's lock wants a folder only this user may enter; the install's update/ is not one.
    CHECK_FALSE(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive));
#endif
    {
        auto first = platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive,
                                                           platform::LockFolder::Ordinary);
        REQUIRE(first);
        CHECK_FALSE(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive,
                                                          platform::LockFolder::Ordinary));
    }
    CHECK(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive,
                                                platform::LockFolder::Ordinary));
}

#if !defined(_WIN32)
namespace {
// True when this user's primary group is a user-private one: named like the user, with no other members (listed or
// by primary group).
bool own_group_is_private() {
    const passwd* user = ::getpwuid(::geteuid());
    const struct group* group = ::getgrgid(::getegid());
    if (!user || !group || std::string(group->gr_name) != user->pw_name) return false;
    for (char** member = group->gr_mem; member && *member; ++member)
        if (std::string(*member) != user->pw_name) return false;
    const uid_t me = ::geteuid();
    const gid_t gid = ::getegid();
    bool shared = false;
    ::setpwent();
    while (const passwd* account = ::getpwent())
        if (account->pw_uid != me && account->pw_gid == gid) shared = true;
    ::endpwent();
    return !shared;
}
}  // namespace

TEST_CASE("shared_file: a group-writable folder in the user's own private group is accepted") {
    if (!own_group_is_private()) {
        MESSAGE("skipped: this user's primary group is shared with other users");
        return;
    }
    test::ScratchDir scratch("shared_lock_private_group");
    const fs::path dir = scratch.path() / "update";
    fs::create_directories(dir);
    // What the default umask 002 of Debian, Ubuntu and Fedora gives a new folder: rwxrwxr-x.
    fs::permissions(dir, fs::perms::owner_all | fs::perms::group_all | fs::perms::others_read | fs::perms::others_exec,
                    fs::perm_options::replace);
    auto lock = platform::ScopedFileLock::try_acquire(dir / "install.lock", platform::FileLockMode::Exclusive,
                                                      platform::LockFolder::Ordinary);
    CHECK(lock);
}

TEST_CASE("shared_file: a world-writable folder is refused for a lock") {
    test::ScratchDir scratch("shared_lock_world_writable");
    const fs::path dir = scratch.path() / "update";
    fs::create_directories(dir);
    const fs::path lock = dir / "install.lock";
    fs::permissions(dir, fs::perms::all, fs::perm_options::replace);  // rwxrwxrwx, anyone could swap the lock file
    CHECK_FALSE(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive,
                                                      platform::LockFolder::Ordinary));
    fs::permissions(dir, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                             fs::perms::others_read | fs::perms::others_exec,
                    fs::perm_options::replace);  // rwxr-xr-x
    CHECK(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive,
                                                platform::LockFolder::Ordinary));
}
#endif

TEST_CASE("shared_file: a user's private group has no other member, listed or by primary group") {
    using Accounts = std::vector<std::pair<std::uint32_t, std::uint32_t>>;
    const Accounts alone{{0, 0}, {1000, 1000}, {1001, 1001}};
    CHECK(platform::user_private_group("ann", 1000, "ann", 1000, {}, alone));
    CHECK(platform::user_private_group("ann", 1000, "ann", 1000, {"ann"}, alone));
    CHECK_FALSE(platform::user_private_group("ann", 1000, "users", 1000, {}, alone));     // not named like her
    CHECK_FALSE(platform::user_private_group("ann", 1000, "ann", 1000, {"bob"}, alone));  // a listed member
    // Bob's primary group is hers: a member the group's list does not show.
    CHECK_FALSE(platform::user_private_group("ann", 1000, "ann", 1000, {}, Accounts{{1000, 1000}, {1001, 1000}}));
    CHECK_FALSE(platform::user_private_group("", 1000, "", 1000, {}, alone));
}

TEST_CASE("shared_file: shared and exclusive locks are scoped and stable") {
    test::ScratchDir scratch("shared_lock");
    const fs::path cache = private_cache(scratch);
    REQUIRE(platform::prepare_private_cache_directory(cache));
    const fs::path lock = cache / "use.lock";
    {
        auto first = platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Shared);
        auto second = platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Shared);
        REQUIRE(first);
        REQUIRE(second);
        CHECK_FALSE(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive));
        first.reset();
        CHECK_FALSE(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive));
        platform::ScopedFileLock moved(std::move(*second));
        second.reset();
        CHECK_FALSE(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive));
    }
    REQUIRE(fs::is_regular_file(lock));
    {
        auto exclusive = platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive);
        REQUIRE(exclusive);
        CHECK_FALSE(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Shared));
        CHECK_FALSE(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive));
        platform::ScopedFileLock moved;
        moved = std::move(*exclusive);
        exclusive.reset();
        CHECK_FALSE(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Shared));
    }
    CHECK(platform::ScopedFileLock::try_acquire(lock, platform::FileLockMode::Exclusive).has_value());
    CHECK(fs::is_regular_file(lock));
}

TEST_CASE("shared_file: private directories reject existing public leaves and unexpected types") {
    test::ScratchDir scratch("shared_private");
    const fs::path base = fs::canonical(scratch.path());
    const fs::path nested = base / "new" / "private";
    REQUIRE(platform::prepare_private_cache_directory(nested));
    CHECK(platform::prepare_private_cache_directory(nested));
    CHECK_FALSE(platform::ReadOnlyMapping::open(nested));
    CHECK_FALSE(platform::ScopedFileLock::try_acquire(nested, platform::FileLockMode::Shared));
    const fs::path file = nested / "file";
    write_file(file, "x");
    CHECK_FALSE(platform::prepare_private_cache_directory(file));
    CHECK_FALSE(platform::prepare_private_cache_directory(file / "child"));
    CHECK_FALSE(platform::CacheTempFile::create(file));
    write_file(nested / "empty", "");
    CHECK_FALSE(platform::ReadOnlyMapping::open(nested / "empty"));
    CHECK_FALSE(platform::ReadOnlyMapping::open(nested / "missing"));
#if !defined(_WIN32)
    const fs::path public_leaf = base / "public";
    fs::create_directory(public_leaf);
    fs::permissions(public_leaf, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec,
                    fs::perm_options::replace);
    const auto permissions = fs::status(public_leaf).permissions();
    CHECK_FALSE(platform::prepare_private_cache_directory(public_leaf));
    CHECK(fs::status(public_leaf).permissions() == permissions);
    CHECK_FALSE(platform::CacheTempFile::create(public_leaf));
    CHECK_FALSE(platform::ScopedFileLock::try_acquire(public_leaf / "lock", platform::FileLockMode::Shared));
    CHECK((fs::status(nested).permissions() & fs::perms::all) == fs::perms::owner_all);
#else
    // A leaf granting this user and LocalSystem is private (Wine reports such an entry on every DACL); one that
    // also grants Everyone is not.
    REQUIRE(create_with_dacl(base / "system", {WinLocalSystemSid}));
    CHECK(platform::prepare_private_cache_directory(base / "system"));
    REQUIRE(create_with_dacl(base / "public", {WinLocalSystemSid, WinWorldSid}));
    CHECK_FALSE(platform::prepare_private_cache_directory(base / "public"));
    CHECK_FALSE(platform::CacheTempFile::create(base / "public"));
#endif
}

TEST_CASE("shared_file: symlinks cannot redirect mappings locks directories or publication") {
    test::ScratchDir scratch("shared_links");
    const fs::path cache = private_cache(scratch);
    REQUIRE(platform::prepare_private_cache_directory(cache));
    const fs::path original = cache / "original";
    const fs::path link = cache / "link";
    write_file(original, "untouched");
    std::error_code ec;
    fs::create_symlink(original, link, ec);
    // Wine makes something that is not a link and reports success: the link checks would test nothing real there.
    if (ec || !fs::is_symlink(link)) {
        MESSAGE("This environment cannot create a symlink; link-specific checks did not run: " << ec.message());
        return;
    }
    CHECK_FALSE(platform::ReadOnlyMapping::open(link));
    CHECK_FALSE(platform::ScopedFileLock::try_acquire(link, platform::FileLockMode::Exclusive));
    auto temporary = platform::CacheTempFile::create(cache);
    REQUIRE(temporary);
    REQUIRE(temporary->write(bytes("replacement")));
    CHECK(temporary->publish(link) == platform::PublishResult::Exists);
    CHECK(fs::is_symlink(link));
    auto untouched = platform::ReadOnlyMapping::open(original);
    REQUIRE(untouched);
    CHECK(mapped_text(*untouched) == "untouched");

    const fs::path alias = fs::canonical(scratch.path()) / "alias";
    fs::create_directory_symlink(cache, alias, ec);
    REQUIRE_FALSE(ec);
    REQUIRE(fs::is_symlink(alias));
    CHECK_FALSE(platform::prepare_private_cache_directory(alias));
    CHECK_FALSE(platform::prepare_private_cache_directory(alias / "child"));
    CHECK_FALSE(platform::ReadOnlyMapping::open(alias / "original"));
    CHECK_FALSE(platform::CacheTempFile::create(alias));
}

TEST_CASE("shared_file: stamps describe the opened source and detect size time and identity changes") {
    test::ScratchDir scratch("shared_stamp");
    const fs::path original = scratch.path() / "original";
    const fs::path other = scratch.path() / "other";
    write_file(original, "first");
    write_file(other, "first");
    std::FILE* opened = platform::open_c_file(original, "rb");
    REQUIRE(opened);
    const auto initial = platform::file_stamp(opened);
    const auto repeated = platform::file_stamp(opened);
    std::fclose(opened);
    REQUIRE(initial);
    CHECK(initial == repeated);
    CHECK(initial->size == 5);
    std::FILE* separate = platform::open_c_file(other, "rb");
    REQUIRE(separate);
    const auto different = platform::file_stamp(separate);
    std::fclose(separate);
    REQUIRE(different);
    CHECK(different->size == initial->size);
    CHECK(different != initial);
    const auto time = fs::last_write_time(original);
    fs::last_write_time(original, time + std::chrono::seconds(2));
    opened = platform::open_c_file(original, "rb");
    REQUIRE(opened);
    const auto retimed = platform::file_stamp(opened);
    std::fclose(opened);
    REQUIRE(retimed);
    CHECK(retimed->size == initial->size);
    CHECK(retimed != initial);
    write_file(original, "longer contents");
    opened = platform::open_c_file(original, "rb");
    REQUIRE(opened);
    const auto resized = platform::file_stamp(opened);
    std::fclose(opened);
    REQUIRE(resized);
    CHECK(resized->size == 15);
    CHECK(resized != retimed);
    CHECK_FALSE(platform::file_stamp(nullptr));
}
