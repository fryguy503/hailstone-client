#pragma once

// bzip2 for MPQ sectors (assets/mpq/mpq.cpp), behind a header of our own: bzlib.h includes <windows.h> on Windows, so
// only bzip2_glue.c, built with the library (cmake/extensions/m2.cmake), includes it.

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Decompresses `src` into `dst`, which holds `*dst_size` bytes; on success *dst_size is the size written. 0 on
// success, else bzip2's (negative) error code; BZ_OUTBUFF_FULL (-8) when the data does not fit.
int hailstone_bzip2_decompress(void* dst, size_t* dst_size, const void* src, size_t src_size);

// Compresses `src` into `dst` (block size 9), for tests and tools; the same results.
int hailstone_bzip2_compress(void* dst, size_t* dst_size, const void* src, size_t src_size);

#ifdef __cplusplus
}
#endif
