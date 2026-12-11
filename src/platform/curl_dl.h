#pragma once

// The system's libcurl, loaded at run time on Linux and macOS (libcurl.so.4, /usr/lib/libcurl.4.dylib), for
// http_get.cpp and websocket.cpp: Hailstone ships no TLS library and uses the system's certificates. Not built on
// Windows, where WinHTTP does both.

#ifndef _WIN32

#include <SDL3/SDL_loadso.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace hailstone::platform::curl_dl {

// libcurl's API, declared here as the library is loaded at run time. Every value is from curl/curl.h (libcurl
// 8.23.0): an option is its type base (CURLOPTTYPE_LONG 0, OBJECTPOINT 10000, FUNCTIONPOINT 20000) plus its number.
using CurlHandle = void;
constexpr long kGlobalDefault = 3; // CURL_GLOBAL_DEFAULT (CURL_GLOBAL_SSL | CURL_GLOBAL_WINSOCK)
constexpr int kOk = 0;             // CURLE_OK

// curl_version_info_data's first fields (CURLVERSION_FIRST, which every libcurl fills).
struct VersionInfo {
    int age;
    const char* version;
    unsigned int version_num;
    const char* host;
    int features;
    const char* ssl_version;
    long ssl_version_num;
    const char* libz_version;
    const char* const* protocols;
};

// struct curl_ws_frame (curl/websockets.h, libcurl 7.86.0 and later).
struct WsFrame {
    int age;
    int flags;
    std::int64_t offset;    // curl_off_t
    std::int64_t bytesleft; // curl_off_t
    std::size_t len;
};

// struct curl_waitfd (curl/multi.h), an extra descriptor for curl_multi_poll; CURL_WAIT_POLLIN.
struct WaitFd {
    int fd; // curl_socket_t is an int here
    short events;
    short revents;
};
constexpr short kWaitPollIn = 0x0001;

// struct CURLMsg (curl/multi.h): `msg` CURLMSG_DONE (1) carries the transfer's result in the union's first int.
struct MultiMsg {
    int msg;
    CurlHandle* easy;
    union {
        void* whatever;
        int result;
    } data;
};
constexpr int kMsgDone = 1;

struct Curl {
    SDL_SharedObject* lib = nullptr;
    std::string why;
    int (*global_init)(long) = nullptr;
    CurlHandle* (*easy_init)() = nullptr;
    int (*easy_setopt)(CurlHandle*, int, ...) = nullptr;
    int (*easy_perform)(CurlHandle*) = nullptr;
    int (*easy_getinfo)(CurlHandle*, int, ...) = nullptr;
    void (*easy_cleanup)(CurlHandle*) = nullptr;
    const char* (*easy_strerror)(int) = nullptr;
    // Optional: null in a libcurl without them (http_get needs none of them).
    const VersionInfo* (*version_info)(int) = nullptr;
    int (*ws_send)(CurlHandle*, const void*, std::size_t, std::size_t*, std::int64_t, unsigned int) = nullptr;
    int (*ws_recv)(CurlHandle*, void*, std::size_t, std::size_t*, const WsFrame**) = nullptr;
    // The multi interface, for a WebSocket handshake the worker can bound and end itself (websocket.cpp).
    void* (*multi_init)() = nullptr;
    int (*multi_add_handle)(void*, CurlHandle*) = nullptr;
    int (*multi_remove_handle)(void*, CurlHandle*) = nullptr;
    int (*multi_perform)(void*, int*) = nullptr;
    int (*multi_poll)(void*, WaitFd*, unsigned int, int, int*) = nullptr; // libcurl 7.66.0
    MultiMsg* (*multi_info_read)(void*, int*) = nullptr;
    int (*multi_cleanup)(void*) = nullptr;
    int (*multi_setopt)(void*, int, ...) = nullptr; // optional even for WebSocket connections
};

// Loaded and started (curl_global_init) once, on first use from any thread; never unloaded. `lib` is null when it
// could not be, and `why` says why.
const Curl& curl();

} // namespace hailstone::platform::curl_dl

#endif
