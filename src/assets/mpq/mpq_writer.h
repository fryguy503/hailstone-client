#pragma once

// Writes an MPQ archive (docs/formats/mpq.md) for m2cache (tools/m2cache.cpp): a version 1 archive (the header the
// reference client reads) of whole files, each compressed with zlib in 4,096-byte sectors where that makes a sector
// smaller and stored as it is where it does not, with a (listfile) naming them all. No encryption, no delete markers,
// no locales: what assets/mpq/mpq.h reads back.

#include <cstddef>
#include <string>
#include <vector>

namespace hailstone::assets {

struct MpqFileToWrite {
    std::string name; // as the archive stores it ("Creature\\Wolf\\Wolf.m2", "fileid\\4036659.blp")
    std::vector<std::byte> data;
};

// The archive's bytes. A name given twice (in any case, '/' or '\\') is stored once, its first. Throws
// std::runtime_error when the archive would pass 4 GiB, which its header cannot say.
std::vector<std::byte> write_mpq(const std::vector<MpqFileToWrite>& files);

} // namespace hailstone::assets
