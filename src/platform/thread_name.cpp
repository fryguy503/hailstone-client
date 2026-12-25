#include "platform/thread_name.h"

#include "core/profile.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <pthread.h>
#endif

namespace hailstone::platform {

#ifdef _WIN32

namespace {

// Windows 10 1607 and later only, so looked up instead of linked.
template <class Fn> Fn kernel_function(const char* name) {
    const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    return kernel ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(kernel, name))) : nullptr;
}

} // namespace

void name_thread(const char* name) {
    core::profile::thread_name(name);
    using Set = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static const auto set = kernel_function<Set>("SetThreadDescription");
    if (!set) return;
    std::wstring wide; // the names are ASCII
    for (const char* c = name; *c; ++c) wide.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*c)));
    (void)set(GetCurrentThread(), wide.c_str());
}

std::string thread_name() {
    using Get = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    static const auto get = kernel_function<Get>("GetThreadDescription");
    PWSTR wide = nullptr;
    if (!get || FAILED(get(GetCurrentThread(), &wide)) || !wide) return {};
    std::string out;
    for (const wchar_t* c = wide; *c; ++c) out.push_back(static_cast<char>(*c));
    LocalFree(wide);
    return out;
}

#elif defined(__EMSCRIPTEN__)

// Emscripten declares pthread_setname_np and pthread_getname_np, but its library for programs with threads has neither.
void name_thread(const char* name) { core::profile::thread_name(name); }
std::string thread_name() { return {}; }

#else

void name_thread(const char* name) {
    core::profile::thread_name(name);
    const std::string kept = std::string(name).substr(0, kMaxThreadName); // Linux refuses a longer one whole
#ifdef __APPLE__
    pthread_setname_np(kept.c_str());
#else
    pthread_setname_np(pthread_self(), kept.c_str());
#endif
}

std::string thread_name() {
    char name[64]{};
    return pthread_getname_np(pthread_self(), name, sizeof(name)) == 0 ? name : std::string{};
}

#endif

} // namespace hailstone::platform
