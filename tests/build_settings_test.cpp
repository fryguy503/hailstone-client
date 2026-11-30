#include <doctest/doctest.h>

#include <mutex>

// Settings the build has to keep, checked where a compiler would otherwise accept their loss silently.

#if defined(_MSC_VER) && !defined(_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR)
#error "MSVC builds need _DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR (CMakeLists.txt, issue #250)"
#endif

TEST_CASE("build settings: a mutex works with the build's runtime settings") {
    // With MSVC's STL the define above keeps std::mutex's pre-14.40 constructor, so an older system msvcp140.dll
    // does not crash in _Mtx_lock. The lock below is the call that crashed; elsewhere it is only a plain lock.
    static std::mutex m;
    std::lock_guard lock(m);
    CHECK(true);
}
