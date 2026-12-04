/* bzip2 for MPQ sectors (assets/mpq/bzip2_glue.h). Built with the bzip2 library (cmake/extensions/m2.cmake), which
 * gives it bzlib.h. bzip2's buffer calls take an unsigned int size; larger buffers are refused. */

#include "bzip2_glue.h"

#include <limits.h>

#include <bzlib.h>

int hailstone_bzip2_decompress(void* dst, size_t* dst_size, const void* src, size_t src_size) {
    unsigned int out = 0;
    int r = 0;
    if (*dst_size > UINT_MAX || src_size > UINT_MAX) return BZ_PARAM_ERROR;
    out = (unsigned int)*dst_size;
    r = BZ2_bzBuffToBuffDecompress((char*)dst, &out, (char*)src, (unsigned int)src_size, 0, 0);
    if (r == BZ_OK) *dst_size = out;
    return r;
}

int hailstone_bzip2_compress(void* dst, size_t* dst_size, const void* src, size_t src_size) {
    unsigned int out = 0;
    int r = 0;
    if (*dst_size > UINT_MAX || src_size > UINT_MAX) return BZ_PARAM_ERROR;
    out = (unsigned int)*dst_size;
    r = BZ2_bzBuffToBuffCompress((char*)dst, &out, (char*)src, (unsigned int)src_size, 9, 0, 0);
    if (r == BZ_OK) *dst_size = out;
    return r;
}
