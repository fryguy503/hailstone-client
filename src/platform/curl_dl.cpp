#include "platform/curl_dl.h"

#ifndef _WIN32

#include <mutex>

namespace hailstone::platform::curl_dl {

namespace {

template <typename F> bool load(SDL_SharedObject* lib, const char* name, F& out) {
    out = reinterpret_cast<F>(SDL_LoadFunction(lib, name));
    return out != nullptr;
}

} // namespace

const Curl& curl() {
    static Curl c;
    static std::once_flag once;
    std::call_once(once, [] {
#ifdef __APPLE__
        const char* names[] = {"/usr/lib/libcurl.4.dylib", "libcurl.4.dylib"};
#else
        const char* names[] = {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so"};
#endif
        for (const char* name : names) {
            c.lib = SDL_LoadObject(name);
            if (c.lib) break;
        }
        if (!c.lib) {
            c.why = "libcurl is not installed (looked for " + std::string(names[0]) + ")";
            return;
        }
        if (!load(c.lib, "curl_global_init", c.global_init) || !load(c.lib, "curl_easy_init", c.easy_init) ||
            !load(c.lib, "curl_easy_setopt", c.easy_setopt) || !load(c.lib, "curl_easy_perform", c.easy_perform) ||
            !load(c.lib, "curl_easy_getinfo", c.easy_getinfo) ||
            !load(c.lib, "curl_easy_cleanup", c.easy_cleanup) ||
            !load(c.lib, "curl_easy_strerror", c.easy_strerror)) {
            c.why = "the system's libcurl lacks a function Hailstone needs";
            SDL_UnloadObject(c.lib);
            c.lib = nullptr;
            return;
        }
        if (c.global_init(kGlobalDefault) != kOk) {
            c.why = "libcurl could not start";
            SDL_UnloadObject(c.lib);
            c.lib = nullptr;
            return;
        }
        // WebSocket connections only (websocket.cpp says what it needs of them); their absence is not an error here.
        load(c.lib, "curl_version_info", c.version_info);
        load(c.lib, "curl_ws_send", c.ws_send);
        load(c.lib, "curl_ws_recv", c.ws_recv);
        load(c.lib, "curl_multi_init", c.multi_init);
        load(c.lib, "curl_multi_add_handle", c.multi_add_handle);
        load(c.lib, "curl_multi_remove_handle", c.multi_remove_handle);
        load(c.lib, "curl_multi_perform", c.multi_perform);
        load(c.lib, "curl_multi_poll", c.multi_poll);
        load(c.lib, "curl_multi_info_read", c.multi_info_read);
        load(c.lib, "curl_multi_cleanup", c.multi_cleanup);
        load(c.lib, "curl_multi_setopt", c.multi_setopt);
    });
    return c;
}

} // namespace hailstone::platform::curl_dl

#endif
