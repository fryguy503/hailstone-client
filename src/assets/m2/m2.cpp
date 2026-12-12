#include "assets/m2/m2.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/file_ids.h"
#include "core/byte_io.h"

// Format: the community's M2 and skin documentation (docs/formats/m2.md, THIRD_PARTY.md), checked against the models
// of a reference data folder and of archives made for it. Knowledge only; no code is taken from anywhere.

namespace hailstone::assets {

namespace {

struct M2Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// The decoding budget spent: the whole file is refused, not only the part being read.
struct M2BudgetError : M2Error {
    using M2Error::M2Error;
};

// Version 264, and 272 and 274, whose header and skin hold the fields read here at the same places: checked against
// the ten version 272 models of archives made for the reference client (their vertices, normals and textures read
// sensibly, and each skin's arrays tile the file exactly with 48-byte sections and 24-byte batches), and against the
// chunked models (MD21) of two folders, 3,350 of version 274 and 18 of 272 (docs/formats/m2.md "Chunked").
constexpr std::uint32_t kVersions[] = {264, 272, 274};
constexpr std::size_t kHeaderSize = 304;    // version 264's, before the optional texture combiner combos
constexpr std::size_t kMaxEntries = 1u << 24; // more than any real model's, so a damaged count cannot allocate much

// What a model's (or .anim file's) tracks and names may decode to, in bytes: 64 times the file and 16 MiB more, at
// most 512 MiB. Many tracks, sequences or names may point at the same bytes, each decoded apart, so without it a file
// of 64 KiB could ask for gigabytes. A real model decodes to a few times its size: each sequence's 16 bytes of a
// track's arrays become one M2Track::Keys, and its keys grow by at most two (a rotation's 8 bytes to a glm::quat).
constexpr std::uint64_t kBudgetPerByte = 64;
constexpr std::uint64_t kBudgetFloor = std::uint64_t{16} << 20;
constexpr std::uint64_t kBudgetMax = std::uint64_t{512} << 20;

// The budget, and the tracks found with their keys out of order, of one file read.
struct Decoding {
    std::uint64_t left = 0;
    std::uint32_t trimmed = 0;

    explicit Decoding(std::size_t file_size)
        : left(std::min(kBudgetMax, kBudgetFloor + kBudgetPerByte * std::uint64_t{file_size})) {}
    void spend(std::uint64_t bytes) {
        if (bytes > left) throw M2BudgetError("decodes to more than its size allows (docs/formats/m2.md \"Refused\")");
        left -= bytes;
    }
    // Another file decoded with it (a shared skeleton): its own share, as its own read would give it.
    void allow(std::size_t file_size) { left += std::min(kBudgetMax, kBudgetPerByte * std::uint64_t{file_size}); }
};

// The front faces of an M2's triangles in the model's frame (docs/formats/m2.md "Frame and winding"). Checked against
// 447 models of three folders: 224 wind every triangle counter-clockwise from the side its stored normals point to,
// none mostly clockwise; in the 70 others, 97% of the one-sided triangles do (the rest, and the two-sided ones, are
// cards and thin parts whose normals are smoothed or pointed outward).
constexpr bool kFrontCcw = true;

bool starts_with(std::span<const std::byte> data, std::string_view magic) {
    if (data.size() < magic.size()) return false;
    for (std::size_t i = 0; i < magic.size(); ++i)
        if (std::to_integer<char>(data[i]) != magic[i]) return false;
    return true;
}

// An M2Array: a count and an offset from the file's start, of `size`-byte entries. Checked against the file.
struct Array {
    std::uint32_t count = 0, offset = 0;
};

Array read_array(ByteReader& r, std::size_t entry, std::size_t file_size, const char* what) {
    Array a;
    a.count = r.le<std::uint32_t>();
    a.offset = r.le<std::uint32_t>();
    if (a.count > kMaxEntries) throw M2Error(std::string(what) + ": count out of range");
    if (std::uint64_t{a.offset} + std::uint64_t{a.count} * entry > file_size)
        throw M2Error(std::string(what) + ": past the end of the file");
    return a;
}

Array array_at(std::span<const std::byte> data, std::size_t at, std::size_t entry, const char* what) {
    ByteReader r(data);
    r.seek(at);
    return read_array(r, entry, data.size(), what);
}

ByteReader reader_at(std::span<const std::byte> data, std::uint32_t offset) {
    ByteReader r(data);
    r.seek(offset);
    return r;
}

// A float from the file that the client's counts are made from: not a finite number is taken as 0.
float finite(float v) { return std::isfinite(v) ? v : 0.0f; }

glm::vec3 vec3(ByteReader& r) {
    const float x = r.f32(), y = r.f32(), z = r.f32();
    return {x, y, z};
}

std::string string_at(std::span<const std::byte> data, Array a, Decoding& d) {
    if (a.count == 0) return {};
    d.spend(a.count);
    ByteReader r = reader_at(data, a.offset);
    return r.fixed_string(a.count); // up to the first NUL
}

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// ---- animation tracks ----

// A track value as stored: a vec3 as three floats; a rotation as four unsigned 16-bit numbers (x, y, z, w), each
// n / 32767.5 - 1, as the reference client decodes them (M2AnimateTrack<M2CompQuat> @0x00828680). A reference wolf's
// keys come out of unit length to 1/18000, and its rest key (0x7fff, 0x7fff, 0x7fff, 0xffff) as the identity. A
// scalar as its track's M2Stored says.
glm::vec3 decode_value(ByteReader& r, glm::vec3*, M2Stored) { return vec3(r); }
glm::quat decode_value(ByteReader& r, glm::quat*, M2Stored stored) {
    float c[4];
    if (stored == M2Stored::QuatFloats)
        for (float& x : c) x = r.f32();
    else
        for (float& x : c) x = static_cast<float>(r.le<std::uint16_t>()) / 32767.5f - 1.0f;
    return glm::quat(c[3], c[0], c[1], c[2]);
}
float decode_value(ByteReader& r, float*, M2Stored stored) {
    switch (stored) {
    case M2Stored::CompressedGravity: {
        const float x = static_cast<float>(r.le<std::int8_t>()) / 128.0f;
        const float y = static_cast<float>(r.le<std::int8_t>()) / 128.0f;
        float z = std::sqrt(std::max(0.0f, 1.0f - x * x - y * y));
        float strength = static_cast<float>(r.le<std::int16_t>()) * 0.04238648f;
        if (strength < 0.0f) {
            z = -z;
            strength = -strength;
        }
        return -z * strength;
    }
    case M2Stored::Fixed16: return static_cast<float>(r.le<std::int16_t>()) / 32767.0f;
    case M2Stored::UInt16: return static_cast<float>(r.le<std::uint16_t>());
    case M2Stored::UInt8: return static_cast<float>(r.le<std::uint8_t>());
    default: return r.f32();
    }
}
constexpr std::size_t stored_size(glm::vec3*, M2Stored) { return 12; }
constexpr std::size_t stored_size(glm::quat*, M2Stored stored) { return stored == M2Stored::QuatFloats ? 16 : 8; }
constexpr std::size_t stored_size(float*, M2Stored stored) {
    if (stored == M2Stored::Float || stored == M2Stored::CompressedGravity) return 4;
    return stored == M2Stored::UInt8 ? 1 : 2;
}

// Reads the keys `k` points at in `data` (the model, or an .anim file). Times and values of different numbers: as
// many keys as both have (the client reads them apart and checks neither against the other). Times out of order:
// only the keys from the last one out of order on (docs/unknowns.md), counted in `d.trimmed`.
template <class T>
void read_keys(std::span<const std::byte> data, typename M2Track<T>::Keys& k, std::uint16_t interpolation,
               M2Stored stored, Decoding& d) {
    const bool spline = interpolation >= M2Track<T>::kBezier;
    const std::size_t entry = stored_size(static_cast<T*>(nullptr), stored) * (spline ? 3 : 1);
    if (k.time_count > kMaxEntries || k.value_count > kMaxEntries) throw M2Error("track keys: count out of range");
    if (std::uint64_t{k.time_offset} + std::uint64_t{k.time_count} * 4 > data.size() ||
        std::uint64_t{k.value_offset} + std::uint64_t{k.value_count} * entry > data.size())
        throw M2Error("track keys: past the end of the file");
    const std::uint32_t count = std::min(k.time_count, k.value_count);
    d.spend(std::uint64_t{count} * (sizeof(std::uint32_t) + sizeof(T) * (spline ? 3 : 1)));
    k.times.resize(count);
    ByteReader tr = reader_at(data, k.time_offset);
    for (auto& t : k.times) t = tr.le<std::uint32_t>();
    std::size_t first = 0;
    for (std::size_t i = 1; i < k.times.size(); ++i)
        if (k.times[i] < k.times[i - 1]) first = i;
    k.values.resize(count);
    if (spline) {
        k.in_tangents.resize(count);
        k.out_tangents.resize(count);
    }
    ByteReader vr = reader_at(data, k.value_offset);
    for (std::size_t i = 0; i < k.values.size(); ++i) {
        k.values[i] = decode_value(vr, static_cast<T*>(nullptr), stored);
        if (spline) {
            k.in_tangents[i] = decode_value(vr, static_cast<T*>(nullptr), stored);
            k.out_tangents[i] = decode_value(vr, static_cast<T*>(nullptr), stored);
        }
    }
    if (first) {
        const auto drop = static_cast<std::ptrdiff_t>(first);
        k.times.erase(k.times.begin(), k.times.begin() + drop);
        k.values.erase(k.values.begin(), k.values.begin() + drop);
        if (spline) {
            k.in_tangents.erase(k.in_tangents.begin(), k.in_tangents.begin() + drop);
            k.out_tangents.erase(k.out_tangents.begin(), k.out_tangents.begin() + drop);
        }
        ++d.trimmed;
    }
    k.loaded = true;
}

// A 20-byte track: interpolation, global sequence, and the arrays of each sequence's times and values. The keys of a
// sequence kept in an .anim file are left for read_m2_anim.
template <class T>
void read_track(std::span<const std::byte> data, ByteReader& r, M2Track<T>& t, const std::vector<M2Sequence>& seqs,
                Decoding& d, M2Stored stored = M2Stored::Float) {
    t.stored = stored;
    t.interpolation = r.le<std::uint16_t>();
    t.global_sequence = r.le<std::int16_t>();
    const Array times = read_array(r, 8, data.size(), "track times");
    const Array values = read_array(r, 8, data.size(), "track values");
    if (t.interpolation > M2Track<T>::kHermite)
        throw M2Error("track interpolation " + std::to_string(t.interpolation) + " is not known");
    const std::uint32_t count = std::min(times.count, values.count);
    d.spend(std::uint64_t{count} * sizeof(typename M2Track<T>::Keys));
    t.sequences.resize(count);
    ByteReader tr = reader_at(data, times.offset);
    ByteReader vr = reader_at(data, values.offset);
    for (std::size_t i = 0; i < t.sequences.size(); ++i) {
        auto& k = t.sequences[i];
        k.time_count = tr.le<std::uint32_t>();
        k.time_offset = tr.le<std::uint32_t>();
        k.value_count = vr.le<std::uint32_t>();
        k.value_offset = vr.le<std::uint32_t>();
        // A global sequence's keys, and those of a sequence kept in the model, are here.
        const bool here = t.global_sequence >= 0 || i >= seqs.size() || seqs[i].in_model();
        if (here || k.time_count == 0 || k.value_count == 0)
            read_keys<T>(data, k, t.interpolation, t.stored, d);
    }
}

// The keys of sequence `i` from an .anim file, where they are not read yet.
template <class T>
void read_anim_keys(std::span<const std::byte> anim, M2Track<T>& t, std::size_t i, Decoding& d) {
    if (i < t.sequences.size() && !t.sequences[i].loaded)
        read_keys<T>(anim, t.sequences[i], t.interpolation, t.stored, d);
}

// A 16-byte life track (M2PartTrack): times as signed 16-bit fractions of the life, and values.
template <class T, class Decode>
void read_life_track(std::span<const std::byte> data, ByteReader& r, M2LifeTrack<T>& t, std::size_t value_size,
                     Decoding& d, Decode decode) {
    const Array times = read_array(r, 2, data.size(), "life track times");
    const Array values = read_array(r, value_size, data.size(), "life track values");
    d.spend(std::uint64_t{times.count} * sizeof(float) + std::uint64_t{values.count} * sizeof(T));
    t.times.resize(times.count);
    ByteReader tr = reader_at(data, times.offset);
    for (float& x : t.times) x = static_cast<float>(tr.le<std::int16_t>()) / 32767.0f;
    t.values.resize(values.count);
    ByteReader vr = reader_at(data, values.offset);
    for (T& x : t.values) x = decode(vr);
}

// The global sequences' lengths (4 bytes each) and the sequences (64 bytes each) of a model's header, or of a shared
// skeleton's SKS1 chunk (`data` the chunk), in a model of `version`.
void read_sequences(std::span<const std::byte> data, Array loops, Array sequences, std::uint32_t version,
                    std::vector<std::uint32_t>& out_loops, std::vector<M2Sequence>& out) {
    out_loops.resize(loops.count);
    ByteReader lr = reader_at(data, loops.offset);
    for (auto& x : out_loops) x = lr.le<std::uint32_t>();
    out.resize(sequences.count);
    ByteReader sr = reader_at(data, sequences.offset);
    for (M2Sequence& s : out) {
        s.id = sr.le<std::uint16_t>();
        s.variation = sr.le<std::uint16_t>();
        s.duration = sr.le<std::uint32_t>();
        s.move_speed = sr.f32();
        s.flags = sr.le<std::uint32_t>();
        s.frequency = sr.le<std::int16_t>();
        sr.skip(2);
        s.replay_min = sr.le<std::uint32_t>();
        s.replay_max = sr.le<std::uint32_t>();
        // Version 274 keeps two 16-bit times here, blending in and blending out (7 of the 7,773 sequences of 644
        // chunked models have an out time, never above 0xffff in); the in time is the one blended with.
        s.blend_time = version >= 274 ? sr.le<std::uint16_t>() : sr.le<std::uint32_t>();
        if (version >= 274) sr.skip(2);
        s.bounds_min = vec3(sr);
        s.bounds_max = vec3(sr);
        s.bounds_radius = sr.f32();
        s.next_variation = sr.le<std::int16_t>();
        s.alias_next = sr.le<std::uint16_t>();
    }
}

// The bones (88 bytes each) of a model's header, or of a shared skeleton's SKB1 chunk (`data` the chunk), their
// tracks' keys in `data` for the sequences of `sequences` kept there.
void read_bones(std::span<const std::byte> data, Array bones, const std::vector<M2Sequence>& sequences,
                std::vector<M2Bone>& out, Decoding& d) {
    out.resize(bones.count);
    for (std::size_t i = 0; i < out.size(); ++i) {
        M2Bone& b = out[i];
        ByteReader br = reader_at(data, static_cast<std::uint32_t>(bones.offset + i * 88));
        b.key_bone = br.le<std::int32_t>();
        b.flags = br.le<std::uint32_t>();
        b.parent = br.le<std::int16_t>();
        b.submesh = br.le<std::uint16_t>();
        br.skip(4); // a CRC of the bone's name, or distances along its chain
        read_track(data, br, b.translation, sequences, d);
        read_track(data, br, b.rotation, sequences, d);
        read_track(data, br, b.scale, sequences, d);
        b.pivot = vec3(br);
    }
}

// Attachments (40 bytes: id, bone, a pad, the place, and an animated on / off track not read) and their id lookup, of
// a model's header (240, 248: M2Data m_attachments, m_attachmentIndicesById) or a shared skeleton's SKA1 chunk.
void read_attachments(std::span<const std::byte> data, Array attachments, Array lookup,
                      std::vector<M2Attachment>& out, std::vector<std::uint16_t>& out_lookup) {
    for (std::uint32_t i = 0; i < attachments.count; ++i) {
        ByteReader ar = reader_at(data, static_cast<std::uint32_t>(attachments.offset + i * 40));
        M2Attachment a;
        a.id = ar.le<std::uint32_t>();
        a.bone = ar.le<std::uint16_t>();
        ar.skip(2);
        const float x = ar.f32(), y = ar.f32(), z = ar.f32();
        a.position = {x, y, z};
        out.push_back(a);
    }
    ByteReader kr = reader_at(data, lookup.offset);
    for (std::uint32_t i = 0; i < lookup.count; ++i) out_lookup.push_back(kr.le<std::uint16_t>());
}

// ---- shared skeletons (.skel) ----

// A shared skeleton (docs/formats/m2.md "Shared skeletons"), its parents merged in: what a model naming it by SKID
// takes in place of its own sequences, bones and attachments.
struct Skeleton {
    std::vector<std::uint32_t> loops;
    std::vector<M2Sequence> sequences;
    std::vector<M2Bone> bones;
    std::vector<M2Attachment> attachments;
    std::vector<std::uint16_t> attachment_lookup;
    std::vector<M2AnimFile> anim_files;
    std::uint32_t parent = 0; // SKPD: the skeleton it builds on, or 0
};

// AFID: 8 bytes an .anim file (the sequence's id and variation, the file), in a model or a skeleton.
void read_anim_files(std::span<const std::byte> chunk, std::vector<M2AnimFile>& out) {
    if (chunk.size() > kMaxEntries * 8) throw M2Error("AFID: count out of range");
    ByteReader a(chunk);
    while (a.remaining() >= 8) {
        M2AnimFile f;
        f.id = a.le<std::uint16_t>();
        f.variation = a.le<std::uint16_t>();
        f.file_id = a.le<std::uint32_t>();
        out.push_back(f);
    }
}

// A .skel file: chunks as a chunked model's, each array's offsets from its own chunk's start. SKS1: the global
// sequences at 0 and the sequences at 8 (a sequence lookup at 16, not read); SKB1: the bones at 0 (a key bone lookup
// at 8, not read); SKA1: the attachments at 0 and their lookup at 8; AFID: the .anim files, as a model's; SKPD: its
// parent, the number at 8 of its 16 bytes (the 8 before it 0 in every file seen). SKL1 (16 bytes) and BFID (bone
// files) are not read. The sequences are laid out as the model's `version`'s.
Skeleton read_skeleton(std::span<const std::byte> file, std::uint32_t version, Decoding& d) {
    std::span<const std::byte> chunks[5];
    bool seen[5] = {};
    static constexpr const char* kTags[] = {"SKS1", "SKB1", "SKA1", "AFID", "SKPD"};
    ByteReader r(file);
    while (r.remaining() > 0) {
        if (r.remaining() < 8) throw M2Error("skeleton: a chunk's header cut short");
        const std::span<const std::byte> tag = file.subspan(r.position(), 4);
        r.skip(4);
        const std::uint32_t size = r.le<std::uint32_t>();
        if (size > r.remaining()) throw M2Error("skeleton: a chunk past the end of the file");
        const std::span<const std::byte> body = file.subspan(r.position(), size);
        r.skip(size);
        for (std::size_t i = 0; i < 5; ++i) {
            if (!starts_with(tag, kTags[i])) continue;
            if (seen[i]) throw M2Error(std::string("skeleton: two ") + kTags[i] + " chunks");
            seen[i] = true;
            chunks[i] = body;
        }
    }
    if (!seen[0] || !seen[1]) throw M2Error("skeleton: no sequences or no bones (SKS1, SKB1)");
    const auto [sks, skb, ska, afid, skpd] = chunks;
    Skeleton s;
    read_sequences(sks, array_at(sks, 0, 4, "skeleton global sequences"), array_at(sks, 8, 64, "skeleton sequences"),
                   version, s.loops, s.sequences);
    read_bones(skb, array_at(skb, 0, 88, "skeleton bones"), s.sequences, s.bones, d);
    if (seen[2])
        read_attachments(ska, array_at(ska, 0, 40, "skeleton attachments"),
                         array_at(ska, 8, 2, "skeleton attachment lookup"), s.attachments, s.attachment_lookup);
    read_anim_files(afid, s.anim_files);
    if (seen[4]) {
        if (skpd.size() < 12) throw M2Error("skeleton: SKPD cut short");
        ByteReader k(skpd);
        k.skip(8);
        s.parent = k.le<std::uint32_t>();
    }
    return s;
}

// A track's keys of sequence `i`: a sequence past the track's list plays its first (keys_at), kept so as it grows.
template <class T>
typename M2Track<T>::Keys keys_of(const M2Track<T>& t, std::size_t i) {
    if (!t.sequences.empty()) return t.sequences[i < t.sequences.size() ? i : 0];
    typename M2Track<T>::Keys none;
    none.loaded = true;
    return none;
}

// Track `child` of a skeleton with its parent's track `parent` merged in, the merged sequences each the child's own
// (-1 in `from_parent`) or the parent's at that index. A child track on a global sequence keeps its own; one with no
// keys takes a parent's track on a global sequence whole, its global sequence `loop_shift` on (the parent's global
// sequences after the child's). Otherwise the parent's sequences take the parent's keys, unless the child's keys are
// of another interpolation: those sequences leave the track at rest.
template <class T>
void inherit_track(M2Track<T>& child, const M2Track<T>& parent, const std::vector<std::int64_t>& from_parent,
                   std::int16_t loop_shift) {
    if (child.global_sequence >= 0) return;
    if (parent.global_sequence >= 0) {
        if (!child.animated() && parent.animated()) {
            child = parent;
            child.global_sequence = static_cast<std::int16_t>(parent.global_sequence + loop_shift);
        }
        return;
    }
    const bool take = !child.animated() || child.interpolation == parent.interpolation;
    if (!child.animated()) child.interpolation = parent.interpolation;
    const M2Track<T> own = child;
    child.sequences.resize(from_parent.size());
    for (std::size_t j = 0; j < from_parent.size(); ++j) {
        if (from_parent[j] < 0) child.sequences[j] = keys_of(own, j);
        else if (take) child.sequences[j] = keys_of(parent, static_cast<std::size_t>(from_parent[j]));
        else child.sequences[j] = keys_of(M2Track<T>{}, 0);
    }
}

// A skeleton with its parent merged in (SKPD). The child's sequences come first; the parent's whose id and variation
// the child has not follow, their aliases and next variations pointing into the merged list (an alias of a sequence
// the child has plays the child's). The bones must be the same in number and order; each track merged by
// inherit_track. The child's attachments, or the parent's when it has none; the parent's .anim files of the
// sequences taken from it.
void merge_parent(Skeleton& child, const Skeleton& parent) {
    if (child.bones.size() != parent.bones.size())
        throw M2Error("skeleton: " + std::to_string(child.bones.size()) + " bones, its parent " +
                      std::to_string(parent.bones.size()));
    for (std::size_t i = 0; i < child.bones.size(); ++i)
        if (child.bones[i].parent != parent.bones[i].parent)
            throw M2Error("skeleton: its bones are not its parent's (bone " + std::to_string(i) + ")");
    if (child.loops.size() + parent.loops.size() > 0x7fff) throw M2Error("skeleton: too many global sequences");
    const auto identity = [](const M2Sequence& s) { return std::pair{s.id, s.variation}; };
    std::map<std::pair<std::uint16_t, std::uint16_t>, std::size_t> index;
    for (std::size_t i = 0; i < child.sequences.size(); ++i) index.emplace(identity(child.sequences[i]), i);
    const std::size_t own = child.sequences.size();
    std::vector<std::int64_t> from_parent(own, -1);
    std::vector<std::size_t> place(parent.sequences.size());
    for (std::size_t p = 0; p < parent.sequences.size(); ++p) {
        const auto [at, fresh] = index.emplace(identity(parent.sequences[p]), child.sequences.size());
        if (fresh) {
            child.sequences.push_back(parent.sequences[p]);
            from_parent.push_back(static_cast<std::int64_t>(p));
        }
        place[p] = at->second;
    }
    if (child.sequences.size() > 0xffff) throw M2Error("skeleton: too many sequences");
    for (std::size_t j = own; j < child.sequences.size(); ++j) {
        M2Sequence& s = child.sequences[j];
        if (s.alias() && s.alias_next < place.size()) s.alias_next = static_cast<std::uint16_t>(place[s.alias_next]);
        if (s.next_variation >= 0)
            s.next_variation = static_cast<std::size_t>(s.next_variation) < place.size()
                                   ? static_cast<std::int16_t>(place[static_cast<std::size_t>(s.next_variation)])
                                   : std::int16_t{-1};
    }
    const auto shift = static_cast<std::int16_t>(child.loops.size());
    child.loops.insert(child.loops.end(), parent.loops.begin(), parent.loops.end());
    for (std::size_t i = 0; i < child.bones.size(); ++i) {
        inherit_track(child.bones[i].translation, parent.bones[i].translation, from_parent, shift);
        inherit_track(child.bones[i].rotation, parent.bones[i].rotation, from_parent, shift);
        inherit_track(child.bones[i].scale, parent.bones[i].scale, from_parent, shift);
    }
    if (child.attachments.empty()) {
        child.attachments = parent.attachments;
        child.attachment_lookup = parent.attachment_lookup;
    }
    for (const M2AnimFile& f : parent.anim_files)
        if (std::none_of(child.anim_files.begin(), child.anim_files.end(),
                         [&](const M2AnimFile& c) { return c.id == f.id && c.variation == f.variation; }))
            child.anim_files.push_back(f);
}

// More than any real chain (one parent at most in two folders' 39 skeletons), so a loop or a crafted chain ends.
constexpr std::size_t kMaxSkeletonParents = 8;

// Skeleton `id` with its parents merged in, read with `read`; `chain` gets each file read, the model's first.
Skeleton load_skeleton(std::uint32_t id, const M2FileReader& read, std::uint32_t version, Decoding& d,
                       std::vector<std::uint32_t>& chain) {
    if (std::find(chain.begin(), chain.end(), id) != chain.end())
        throw M2Error("skeleton: " + file_id_name(id, "skel") + " is its own parent");
    if (chain.size() > kMaxSkeletonParents) throw M2Error("skeleton: more than 8 parents");
    chain.push_back(id);
    const auto bytes = read(id);
    if (!bytes) throw M2Error("skeleton: " + file_id_name(id, "skel") + " is not there");
    d.allow(bytes->size());
    Skeleton s = read_skeleton(*bytes, version, d);
    if (s.parent) merge_parent(s, load_skeleton(s.parent, read, version, d, chain));
    return s;
}

// The model's animation: its sequences and bones from its header, or from its shared skeleton when it has one read
// (`skeleton`), and the tracks of its batches.
void read_animation(std::span<const std::byte> data, M2Model& m, Decoding& d, const Skeleton* skeleton) {
    if (skeleton) {
        m.global_loops = skeleton->loops;
        m.sequences = skeleton->sequences;
        m.bones = skeleton->bones;
    } else {
        read_sequences(data, array_at(data, 20, 4, "global sequences"), array_at(data, 28, 64, "sequences"),
                       m.version, m.global_loops, m.sequences);
        read_bones(data, array_at(data, 44, 88, "bones"), m.sequences, m.bones, d);
    }
    // The batches' colours (40 bytes), texture weights (20), texture transforms (60) and the lookups.
    const Array colors = array_at(data, 72, 40, "colours");
    const Array weights = array_at(data, 88, 20, "texture weights");
    const Array transforms = array_at(data, 96, 60, "texture transforms");
    const Array uv_lookup = array_at(data, 136, 2, "texture unit lookup");
    const Array transparency_lookup = array_at(data, 144, 2, "transparency lookup");
    const Array transform_lookup = array_at(data, 152, 2, "texture transform lookup");
    m.colors.resize(colors.count);
    ByteReader cr = reader_at(data, colors.offset);
    for (M2Color& c : m.colors) {
        read_track(data, cr, c.color, m.sequences, d);
        read_track(data, cr, c.alpha, m.sequences, d, M2Stored::Fixed16);
    }
    m.texture_weights.resize(weights.count);
    ByteReader wr = reader_at(data, weights.offset);
    for (auto& w : m.texture_weights) read_track(data, wr, w, m.sequences, d, M2Stored::Fixed16);
    m.texture_transforms.resize(transforms.count);
    ByteReader xr = reader_at(data, transforms.offset);
    for (M2TextureTransform& x : m.texture_transforms) {
        read_track(data, xr, x.translation, m.sequences, d);
        read_track(data, xr, x.rotation, m.sequences, d, M2Stored::QuatFloats);
        read_track(data, xr, x.scaling, m.sequences, d);
    }
    auto lookup = [&](Array a, auto& out) {
        out.resize(a.count);
        ByteReader ar = reader_at(data, a.offset);
        for (auto& v : out) v = ar.le<std::remove_reference_t<decltype(v)>>();
    };
    lookup(uv_lookup, m.uv_lookup);
    lookup(transparency_lookup, m.transparency_lookup);
    lookup(transform_lookup, m.transform_lookup);
}

// Particle emitters (476 bytes) and ribbons (176 bytes), at the header's 296 and 288 (docs/formats/m2.md "Particles").
// The layout as the reference client reads them (its M2Particle and M2Ribbon). From version 272 an emitter is 492
// bytes, the same 476 followed by 16 not read: checked against every model of that version with two or more emitters
// in four folders (the second emitter's id, -1, is at 492 and not 476).
void read_particles(std::span<const std::byte> data, M2Model& m, Decoding& d) {
    const std::size_t emitter_size = m.version >= 272 ? 492 : 476;
    const Array ribbons = array_at(data, 288, 176, "ribbons");
    const Array emitters = array_at(data, 296, emitter_size, "particle emitters");
    const auto& seqs = m.sequences;
    auto fixed16 = [](ByteReader& r) { return static_cast<float>(r.le<std::int16_t>()) / 32767.0f; };
    auto u16 = [](ByteReader& r) { return static_cast<float>(r.le<std::uint16_t>()); };
    m.particle_emitters.resize(emitters.count);
    for (std::size_t i = 0; i < m.particle_emitters.size(); ++i) {
        M2ParticleEmitter& e = m.particle_emitters[i];
        ByteReader r = reader_at(data, static_cast<std::uint32_t>(emitters.offset + i * emitter_size));
        e.id = r.le<std::uint32_t>();
        e.flags = r.le<std::uint32_t>();
        e.position = vec3(r);
        e.bone = r.le<std::uint16_t>();
        e.texture = r.le<std::uint16_t>();
        // Three textures' indices, 5 bits each, the first lowest: the first is drawn (docs/unknowns.md).
        if (e.flags & M2ParticleFlags::kPackedTextures) e.texture &= 0x1f;
        e.geometry_model = string_at(data, read_array(r, 1, data.size(), "particle model"), d);
        e.recursion_model = string_at(data, read_array(r, 1, data.size(), "particle child model"), d);
        e.blend = r.le<std::uint8_t>();
        e.emitter_type = r.le<std::uint8_t>();
        r.skip(4); // a colour index (replacement colours), unused
        e.priority_plane = r.le<std::int16_t>();
        e.rows = r.le<std::uint16_t>();
        e.cols = r.le<std::uint16_t>();
        for (M2Track<float>* t : {&e.speed, &e.variation, &e.latitude, &e.longitude}) read_track(data, r, *t, seqs, d);
        read_track(data, r, e.gravity, seqs, d,
                   e.flags & M2ParticleFlags::kCompressedGravity ? M2Stored::CompressedGravity : M2Stored::Float);
        read_track(data, r, e.life, seqs, d);
        e.life_variation = r.f32();
        read_track(data, r, e.emission_rate, seqs, d);
        e.emission_rate_variation = finite(r.f32());
        for (M2Track<float>* t : {&e.width, &e.length, &e.zsource}) read_track(data, r, *t, seqs, d);
        read_life_track(data, r, e.color, 12, d, [](ByteReader& v) { return vec3(v); });
        read_life_track(data, r, e.alpha, 2, d, fixed16);
        read_life_track(data, r, e.scale, 8, d, [](ByteReader& v) {
            const float x = v.f32(), y = v.f32();
            return glm::vec2(x, y);
        });
        const float vx = r.f32(), vy = r.f32();
        e.scale_variation = {vx, vy};
        read_life_track(data, r, e.head_cell, 2, d, u16);
        read_life_track(data, r, e.tail_cell, 2, d, u16);
        e.tail_length = r.f32();
        e.twinkle_fps = finite(r.f32());
        e.twinkle_on_off = r.f32();
        e.twinkle_scale_min = r.f32();
        e.twinkle_scale_max = r.f32();
        e.initial_velocity_scale = r.f32();
        e.drag = r.f32();
        e.initial_spin = r.f32();
        e.initial_spin_variation = r.f32();
        e.spin_variation = r.f32(); // the client takes this field as the variation, the next as the rate
        e.spin = r.f32();
        e.tumble_min = vec3(r);
        e.tumble_max = vec3(r);
        e.wind = vec3(r);
        e.wind_time = r.f32();
        e.follow_speed1 = r.f32();
        e.follow_scale1 = r.f32();
        e.follow_speed2 = r.f32();
        e.follow_scale2 = r.f32();
        const Array spline = read_array(r, 12, data.size(), "particle spline");
        e.spline.resize(spline.count);
        ByteReader sr = reader_at(data, spline.offset);
        for (glm::vec3& p : e.spline) p = vec3(sr);
        read_track(data, r, e.visibility, seqs, d, M2Stored::UInt8);
    }
    m.ribbons.resize(ribbons.count);
    for (std::size_t i = 0; i < m.ribbons.size(); ++i) {
        M2Ribbon& b = m.ribbons[i];
        ByteReader r = reader_at(data, static_cast<std::uint32_t>(ribbons.offset + i * 176));
        b.id = r.le<std::uint32_t>();
        b.bone = r.le<std::uint16_t>();
        r.skip(2);
        b.position = vec3(r);
        for (auto* list : {&b.textures, &b.materials}) {
            const Array a = read_array(r, 2, data.size(), "ribbon textures");
            list->resize(a.count);
            ByteReader lr = reader_at(data, a.offset);
            for (auto& x : *list) x = lr.le<std::uint16_t>();
        }
        read_track(data, r, b.color, seqs, d);
        read_track(data, r, b.alpha, seqs, d, M2Stored::Fixed16);
        read_track(data, r, b.height_above, seqs, d);
        read_track(data, r, b.height_below, seqs, d);
        b.edges_per_second = r.f32();
        b.edge_lifetime = r.f32();
        b.gravity = r.f32();
        b.rows = r.le<std::uint16_t>();
        b.cols = r.le<std::uint16_t>();
        read_track(data, r, b.texture_slot, seqs, d, M2Stored::UInt16);
        read_track(data, r, b.visibility, seqs, d, M2Stored::UInt8);
        b.priority_plane = r.le<std::int16_t>();
    }
}

// Where track `t` is at in sequence `seq` at `time` (global sequences at `global_time`): its keys, and the time into
// them, or null.
template <class T>
const typename M2Track<T>::Keys* keys_at(const M2Track<T>& t, const M2Model& m, std::size_t seq, std::uint32_t time,
                                         std::uint32_t global_time, std::uint32_t& at) {
    std::size_t index = 0;
    if (t.global_sequence >= 0 && static_cast<std::size_t>(t.global_sequence) < m.global_loops.size()) {
        const std::uint32_t loop = m.global_loops[static_cast<std::size_t>(t.global_sequence)];
        at = loop ? global_time % loop : 0;
    } else {
        index = m2_keyed_sequence(m, seq);
        at = time;
    }
    // A sequence past the track's list plays its first (CM2Model::FindKey @0x008284D0).
    if (index >= t.sequences.size()) index = 0;
    if (t.sequences.empty()) return nullptr;
    const auto& k = t.sequences[index];
    if (!k.loaded || k.times.empty() || k.values.size() != k.times.size()) return nullptr;
    return &k;
}

// ---- the chunked kind (MD21) ----

// A chunked model's chunks (each a 4-byte tag, a 32-bit size and that many bytes): the model, and the chunks naming
// the files it uses by number. Others (TXAC, LDV1, EXP2 ...) are not read.
struct Chunked {
    std::span<const std::byte> model, skins, textures, anims, skeleton;
};

Chunked read_chunks(std::span<const std::byte> file) {
    Chunked c;
    bool seen[5] = {};
    ByteReader r(file);
    while (r.remaining() > 0) {
        if (r.remaining() < 8) throw M2Error("a chunk's header cut short");
        const std::size_t at = r.position();
        const std::span<const std::byte> tag = file.subspan(at, 4);
        r.skip(4);
        const std::uint32_t size = r.le<std::uint32_t>();
        if (size > r.remaining()) throw M2Error("a chunk past the end of the file");
        const std::span<const std::byte> body = file.subspan(r.position(), size);
        r.skip(size);
        static constexpr const char* kTags[] = {"MD21", "SFID", "TXID", "AFID", "SKID"};
        std::span<const std::byte>* const into[] = {&c.model, &c.skins, &c.textures, &c.anims, &c.skeleton};
        for (std::size_t i = 0; i < 5; ++i) {
            if (!starts_with(tag, kTags[i])) continue;
            if (seen[i]) throw M2Error(std::string("two ") + kTags[i] + " chunks");
            seen[i] = true;
            *into[i] = body;
        }
    }
    if (!seen[0]) throw M2Error("a chunked M2 without its model (no MD21 chunk)");
    return c;
}

// A chunked .anim file's chunks: AFM2, the keys; AFSB, the bones' keys when they are apart. Others are not read.
struct AnimChunks {
    std::span<const std::byte> keys, bone_keys;
    bool has_keys = false; // an AFM2 chunk; without one, the AFSB chunk alone
};

AnimChunks read_anim_chunks(std::span<const std::byte> file) {
    AnimChunks c;
    bool keys = false, bone_keys = false;
    ByteReader r(file);
    while (r.remaining() > 0) {
        if (r.remaining() < 8) throw M2Error("an .anim chunk's header cut short");
        const std::span<const std::byte> tag = file.subspan(r.position(), 4);
        r.skip(4);
        const std::uint32_t size = r.le<std::uint32_t>();
        if (size > r.remaining()) throw M2Error("an .anim chunk past the end of the file");
        const std::span<const std::byte> body = file.subspan(r.position(), size);
        r.skip(size);
        auto take = [&](std::span<const std::byte>& into, bool& seen, const char* what) {
            if (seen) throw M2Error(std::string("two ") + what + " chunks");
            seen = true;
            into = body;
        };
        if (starts_with(tag, "AFM2")) take(c.keys, keys, "AFM2");
        else if (starts_with(tag, "AFSB")) take(c.bone_keys, bone_keys, "AFSB");
    }
    if (!keys && !bone_keys) throw M2Error("a chunked .anim file without its keys (no AFM2 or AFSB chunk)");
    c.has_keys = keys;
    return c;
}

// The numbers a chunked model names its files by. TXID: one a texture, in order (0 for a replaceable one), named
// file_id_name's way; SFID: one a skin, the profiles' first; AFID: 8 bytes an .anim file (the sequence's id and
// variation, the file); SKID: one.
void read_file_ids(const Chunked& c, M2Model& m) {
    ByteReader t(c.textures);
    for (std::size_t i = 0; i < m.textures.size() && t.remaining() >= 4; ++i) {
        M2Texture& x = m.textures[i];
        x.file_id = t.le<std::uint32_t>();
        if (x.type == 0 && x.file.empty() && x.file_id) x.file = file_id_name(x.file_id, "blp");
    }
    if (c.skins.size() > kMaxEntries * 4) throw M2Error("SFID: count out of range");
    ByteReader s(c.skins);
    while (s.remaining() >= 4) m.skin_files.push_back(s.le<std::uint32_t>());
    read_anim_files(c.anims, m.anim_files);
    if (!c.skeleton.empty()) {
        if (c.skeleton.size() != 4) throw M2Error("SKID: not one number");
        ByteReader k(c.skeleton);
        m.skeleton_file = k.le<std::uint32_t>();
    }
}

// The two keys around `at` and how far between them, or a single key (b == a).
struct Span {
    std::size_t a = 0, b = 0;
    float f = 0.0f;
};
Span span_of(const std::vector<std::uint32_t>& times, std::uint32_t at) {
    if (at <= times.front()) return {};
    if (at >= times.back()) return {times.size() - 1, times.size() - 1, 0.0f};
    const auto b = static_cast<std::size_t>(std::upper_bound(times.begin(), times.end(), at) - times.begin());
    const std::size_t a = b - 1;
    const float f = static_cast<float>(at - times[a]) / static_cast<float>(times[b] - times[a]);
    return {a, b, f};
}

} // namespace

namespace {

std::optional<M2Model> read_model(std::span<const std::byte> file, std::string* error, const M2FileReader* skeletons) {
    try {
        M2Model m;
        // The chunked kind: the model is the MD21 chunk's payload, its offsets from the payload's start.
        std::span<const std::byte> data = file;
        Chunked chunks;
        if (starts_with(file, "MD21")) {
            chunks = read_chunks(file);
            data = chunks.model;
            m.chunked = true;
        }
        if (!starts_with(data, "MD20")) throw M2Error("not an M2 file");
        if (data.size() < kHeaderSize) throw M2Error("M2 header cut short");
        ByteReader r(data);
        r.skip(4);
        Decoding d(file.size());
        m.version = r.le<std::uint32_t>();
        if (std::find(std::begin(kVersions), std::end(kVersions), m.version) == std::end(kVersions))
            throw M2Error("M2 version " + std::to_string(m.version) + " is not supported (264, 272 and 274 only)");
        m.name = string_at(data, read_array(r, 1, data.size(), "name"), d);
        m.global_flags = r.le<std::uint32_t>();

        const Array vertices = array_at(data, 60, 48, "vertices");
        r.seek(68);
        m.skin_profiles = r.le<std::uint32_t>();
        const Array textures = array_at(data, 80, 16, "textures");
        const Array materials = array_at(data, 112, 4, "materials");
        const Array texture_lookup = array_at(data, 128, 2, "texture lookup");
        r.seek(160);
        m.bounds_min = vec3(r);
        m.bounds_max = vec3(r);
        m.bounds_radius = r.f32();

        m.vertices.resize(vertices.count);
        ByteReader v = reader_at(data, vertices.offset);
        for (M2Vertex& x : m.vertices) {
            x.position = vec3(v);
            for (auto& w : x.bone_weights) w = v.le<std::uint8_t>();
            for (auto& i : x.bone_indices) i = v.le<std::uint8_t>();
            x.normal = vec3(v);
            for (auto& uv : x.uv) {
                const float s = v.f32(), t = v.f32();
                uv = {s, t};
            }
        }
        m.textures.resize(textures.count);
        ByteReader t = reader_at(data, textures.offset);
        for (M2Texture& x : m.textures) {
            x.type = t.le<std::uint32_t>();
            x.flags = t.le<std::uint32_t>();
            const Array name = read_array(t, 1, data.size(), "texture file name");
            x.file = string_at(data, name, d);
        }
        m.materials.resize(materials.count);
        ByteReader mr = reader_at(data, materials.offset);
        for (M2Material& x : m.materials) {
            x.flags = mr.le<std::uint16_t>();
            x.blend = mr.le<std::uint16_t>();
        }
        m.texture_lookup.resize(texture_lookup.count);
        ByteReader lr = reader_at(data, texture_lookup.offset);
        for (auto& x : m.texture_lookup) x = lr.le<std::uint16_t>();
        if (m.chunked) read_file_ids(chunks, m);
        // Its shared skeleton, when it names one and `skeletons` reads it: its sequences, bones, attachments and
        // .anim files in place of the model's (which has none of its own).
        std::optional<Skeleton> skeleton;
        std::string skeleton_error;
        if (m.skeleton_file && skeletons && *skeletons) {
            try {
                skeleton = load_skeleton(m.skeleton_file, *skeletons, m.version, d, m.skeleton_files);
                for (const M2AnimFile& f : skeleton->anim_files)
                    if (std::none_of(m.anim_files.begin(), m.anim_files.end(), [&](const M2AnimFile& o) {
                            return o.id == f.id && o.variation == f.variation;
                        }))
                        m.anim_files.push_back(f);
            } catch (const M2BudgetError&) {
                throw;
            } catch (const std::exception& e) {
                skeleton_error = e.what();
            }
        }
        // The animation apart: a model whose animation does not read still gives its mesh.
        try {
            if (!skeleton_error.empty()) throw M2Error(skeleton_error);
            read_animation(data, m, d, skeleton ? &*skeleton : nullptr);
        } catch (const M2BudgetError&) {
            throw;
        } catch (const std::exception& e) {
            m.global_loops.clear();
            m.sequences.clear();
            m.bones.clear();
            m.colors.clear();
            m.texture_weights.clear();
            m.texture_transforms.clear();
            m.uv_lookup.clear();
            m.transparency_lookup.clear();
            m.transform_lookup.clear();
            m.animation_error = e.what();
        }
        // The emitters apart too; their tracks keep the sequences just read.
        try {
            read_particles(data, m, d);
        } catch (const M2BudgetError&) {
            throw;
        } catch (const std::exception& e) {
            m.particle_emitters.clear();
            m.ribbons.clear();
            m.particle_error = e.what();
        }
        // Attachments: the model's, or its skeleton's when it has none.
        try {
            read_attachments(data, array_at(data, 240, 40, "attachments"), array_at(data, 248, 2, "attachment lookup"),
                             m.attachments, m.attachment_lookup);
            if (skeleton && m.attachments.empty() && !m.bones.empty()) {
                m.attachments = skeleton->attachments;
                m.attachment_lookup = skeleton->attachment_lookup;
            }
        } catch (const std::exception& e) {
            m.attachments.clear();
            m.attachment_lookup.clear();
            m.attachment_error = e.what();
        }
        m.trimmed_tracks = d.trimmed;
        return m;
    } catch (const std::exception& e) {
        // M2Error, or ByteReader's out_of_range on a field past the end.
        if (error) *error = e.what();
    }
    return std::nullopt;
}

} // namespace

std::optional<M2Model> read_m2(std::span<const std::byte> file, std::string* error) {
    return read_model(file, error, nullptr);
}

std::optional<M2Model> read_m2(std::span<const std::byte> file, std::string* error, const M2FileReader& skeletons) {
    return read_model(file, error, &skeletons);
}

std::optional<M2Skin> read_m2_skin(std::span<const std::byte> data, std::string* error) {
    try {
        if (!starts_with(data, "SKIN")) throw M2Error("not an M2 skin file");
        if (data.size() < 48) throw M2Error("skin header cut short");
        M2Skin s;
        const Array vertices = array_at(data, 4, 2, "skin vertices");
        const Array indices = array_at(data, 12, 2, "skin indices");
        const Array sections = array_at(data, 28, 48, "skin sections");
        const Array batches = array_at(data, 36, 24, "skin batches");
        s.vertices.resize(vertices.count);
        ByteReader v = reader_at(data, vertices.offset);
        for (auto& x : s.vertices) x = v.le<std::uint16_t>();
        s.indices.resize(indices.count);
        ByteReader i = reader_at(data, indices.offset);
        for (auto& x : s.indices) x = i.le<std::uint16_t>();
        s.sections.resize(sections.count);
        ByteReader sr = reader_at(data, sections.offset);
        for (M2Skin::Section& x : s.sections) {
            x.id = sr.le<std::uint16_t>();
            // "Level": the high 16 bits of the index start, kept apart so that it fits 16 bits. The vertex start takes
            // none: the skin's vertex list is itself counted in 16 bits. A retail model of 112,959 indices and 30,947
            // skin vertices (fileid\1339514.skin) gives its later sections level 1 for their index starts alone,
            // their vertex starts following on unchanged.
            const std::uint32_t level = sr.le<std::uint16_t>();
            x.first_vertex = sr.le<std::uint16_t>();
            x.vertex_count = sr.le<std::uint16_t>();
            x.first_index = sr.le<std::uint16_t>() | (level << 16);
            x.index_count = sr.le<std::uint16_t>();
            sr.skip(48 - 12); // bones, bone combo, influences, centre bone, centre, sort centre, sort radius
        }
        s.batches.resize(batches.count);
        ByteReader br = reader_at(data, batches.offset);
        for (M2Skin::Batch& x : s.batches) {
            x.flags = br.le<std::uint8_t>();
            x.priority = br.le<std::int8_t>();
            x.shader = br.le<std::uint16_t>();
            x.section = br.le<std::uint16_t>();
            br.skip(2); // the geoset index: the section's again
            x.color = br.le<std::uint16_t>();
            x.material = br.le<std::uint16_t>();
            x.layer = br.le<std::uint16_t>();
            x.texture_count = br.le<std::uint16_t>();
            x.texture_combo = br.le<std::uint16_t>();
            x.uv_combo = br.le<std::uint16_t>();
            x.transparency_combo = br.le<std::uint16_t>();
            x.transform_combo = br.le<std::uint16_t>();
        }
        return s;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
    }
    return std::nullopt;
}

std::string m2_skin_name(std::string_view m2_name) {
    std::string base(m2_name);
    const auto dot = base.find_last_of('.');
    const auto slash = base.find_last_of("\\/");
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) base.resize(dot);
    return base + "00.skin";
}

std::string m2_file_name(std::string_view name) {
    std::string out(name);
    const auto dot = out.find_last_of('.');
    const auto slash = out.find_last_of("\\/");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return out;
    std::string ext = out.substr(dot);
    for (char& ch : ext)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    if (ext == ".mdx" || ext == ".mdl") out.replace(dot, std::string::npos, ".m2");
    return out;
}

std::vector<std::string> m2_skin_names(std::string_view m2_name, std::span<const std::byte> m2) {
    std::vector<std::string> out;
    if (starts_with(m2, "MD21")) {
        try {
            const Chunked c = read_chunks(m2);
            if (c.skins.size() >= 4) {
                ByteReader r(c.skins);
                out.push_back(file_id_name(r.le<std::uint32_t>(), "skin"));
            }
        } catch (const std::exception&) {
            // read_m2 says why
        }
    }
    out.push_back(m2_skin_name(m2_name));
    return out;
}

std::string m2_anim_name(std::string_view m2_name, std::span<const M2AnimFile> files, const M2Sequence& s) {
    for (const M2AnimFile& f : files)
        if (f.id == s.id && f.variation == s.variation && f.file_id) return file_id_name(f.file_id, "anim");
    return m2_anim_name(m2_name, s);
}

std::string m2_anim_name(std::string_view m2_name, const M2Sequence& s) {
    std::string base(m2_name);
    const auto dot = base.find_last_of('.');
    const auto slash = base.find_last_of("\\/");
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) base.resize(dot);
    char tail[32];
    std::snprintf(tail, sizeof tail, "%04u-%02u.anim", static_cast<unsigned>(s.id), static_cast<unsigned>(s.variation));
    return base + tail;
}

bool read_m2_anim(M2Model& model, std::size_t sequence, std::span<const std::byte> file, std::string* error) {
    if (sequence >= model.sequences.size()) {
        if (error) *error = "no sequence " + std::to_string(sequence);
        return false;
    }
    if (model.sequences[sequence].in_model()) return true;
    // A chunked .anim file (a chunked model's): the keys in its AFM2 chunk, the bones' in its AFSB chunk when it has
    // one; each chunk's offsets from its payload's start. One with an AFSB chunk alone (some of a shared skeleton's
    // models' files) holds the bones' keys only: the sequence's other tracks are not read, so stay at rest.
    std::span<const std::byte> anim = file, bone_keys = file;
    bool others = true;
    if (starts_with(file, "AFM2") || starts_with(file, "AFSB")) {
        try {
            const AnimChunks c = read_anim_chunks(file);
            others = c.has_keys;
            anim = c.keys;
            bone_keys = c.bone_keys.empty() ? c.keys : c.bone_keys;
        } catch (const std::exception& e) {
            if (error) *error = e.what();
            return false;
        }
    }
    // Read into a copy, kept only when every track's keys fit the file.
    std::vector<M2Bone> bones = model.bones;
    std::vector<M2ParticleEmitter> emitters = model.particle_emitters;
    std::vector<M2Color> colors = model.colors;
    std::vector<M2Track<float>> weights = model.texture_weights;
    std::vector<M2TextureTransform> transforms = model.texture_transforms;
    std::vector<M2Ribbon> ribbons = model.ribbons;
    Decoding d(anim.size());
    std::uint32_t unfit = 0;
    try {
        for (M2Bone& b : bones) {
            read_anim_keys(bone_keys, b.translation, sequence, d);
            read_anim_keys(bone_keys, b.rotation, sequence, d);
            read_anim_keys(bone_keys, b.scale, sequence, d);
        }
        // Keys that are not finite, or past any real model's: an .anim made for another model (kM2MaxAnimKey).
        auto sane = [](const auto& track, std::size_t s) {
            if (s >= track.sequences.size()) return true;
            const auto& k = track.sequences[s];
            for (const auto* list : {&k.values, &k.in_tangents, &k.out_tangents})
                for (const auto& v : *list)
                    for (glm::length_t c = 0; c < v.length(); ++c)
                        if (!(std::fabs(v[c]) <= kM2MaxAnimKey)) return false; // NaN fails too
            return true;
        };
        for (const M2Bone& b : bones)
            if (!sane(b.translation, sequence) || !sane(b.rotation, sequence) || !sane(b.scale, sequence))
                throw M2Error("bone keys not finite or out of range (an .anim made for another model)");
        // The other tracks of the sequence are in the file too (the client relocates every track's entry into it,
        // CM2Shared::FinishLoadingLowPrioritySequence @0x0083C6E0, checking no bounds): one whose keys lie past its
        // end stays at rest, counted, rather than taking the bones' animation with it.
        auto lenient = [&](auto& track) {
            if (!others) return;
            try {
                read_anim_keys(anim, track, sequence, d);
            } catch (const M2BudgetError&) {
                throw; // the whole file refused, not this track
            } catch (const std::exception&) {
                if (sequence < track.sequences.size()) {
                    auto& k = track.sequences[sequence];
                    k.times.clear();
                    k.values.clear();
                    k.in_tangents.clear();
                    k.out_tangents.clear();
                    k.loaded = true;
                }
                ++unfit;
            }
        };
        for (M2Color& c : colors) {
            lenient(c.color);
            lenient(c.alpha);
        }
        for (auto& w : weights) lenient(w);
        for (M2TextureTransform& x : transforms) {
            lenient(x.translation);
            lenient(x.rotation);
            lenient(x.scaling);
        }
        for (M2ParticleEmitter& e : emitters)
            for (M2Track<float>* t : {&e.speed, &e.variation, &e.latitude, &e.longitude, &e.gravity, &e.life,
                                      &e.emission_rate, &e.width, &e.length, &e.zsource, &e.visibility})
                lenient(*t);
        for (M2Ribbon& b : ribbons) {
            lenient(b.color);
            for (M2Track<float>* t : {&b.alpha, &b.height_above, &b.height_below, &b.texture_slot, &b.visibility})
                lenient(*t);
        }
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
    model.bones = std::move(bones);
    model.particle_emitters = std::move(emitters);
    model.colors = std::move(colors);
    model.texture_weights = std::move(weights);
    model.texture_transforms = std::move(transforms);
    model.ribbons = std::move(ribbons);
    model.trimmed_tracks += d.trimmed;
    model.unfit_anim_tracks += unfit;
    return true;
}

std::size_t m2_keyed_sequence(const M2Model& model, std::size_t sequence) {
    for (std::size_t steps = 0; steps < model.sequences.size() && sequence < model.sequences.size() &&
                                model.sequences[sequence].alias();
         ++steps)
        sequence = model.sequences[sequence].alias_next;
    return sequence;
}

namespace {

// A vec3 or float track's value: none, linear, bezier or hermite between the keys around (M2AnimateTrack).
template <class T>
T sample_value(const M2Track<T>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
               std::uint32_t global_time, T rest) {
    std::uint32_t at = 0;
    const auto* k = keys_at(track, model, sequence, time, global_time, at);
    if (!k) return rest;
    const Span s = span_of(k->times, at);
    const T p0 = k->values[s.a], p1 = k->values[s.b];
    if (s.a == s.b) return p0;
    const float f = s.f;
    switch (track.interpolation) {
    case M2Track<T>::kNone: return p0;
    case M2Track<T>::kLinear: return p0 + (p1 - p0) * f;
    case M2Track<T>::kBezier: {
        // From the key's value by its out tangent and the next key's in tangent, as control points.
        const float g = 1.0f - f;
        return p0 * (g * g * g) + k->out_tangents[s.a] * (3.0f * g * g * f) + k->in_tangents[s.b] * (3.0f * g * f * f) +
               p1 * (f * f * f);
    }
    default: { // hermite: the key's out tangent and the next key's in tangent as slopes
        const float f2 = f * f, f3 = f2 * f;
        return p0 * (2 * f3 - 3 * f2 + 1) + k->out_tangents[s.a] * (f3 - 2 * f2 + f) + p1 * (-2 * f3 + 3 * f2) +
               k->in_tangents[s.b] * (f3 - f2);
    }
    }
}

// A life track's two keys around `t` and how far between, as PartTrackKeys @0x009793B0: two keys straight across,
// three through the middle key at its time, more by search.
float life_keys(const std::vector<float>& times, float t, std::size_t& a, std::size_t& b) {
    if (times.size() == 2) {
        a = 0;
        b = 1;
        return t;
    }
    if (times.size() == 3) {
        const float mid = times[1];
        if (t >= mid) {
            a = 1;
            b = 2;
            return mid < 1.0f ? (t - mid) / (1.0f - mid) : 0.0f;
        }
        a = 0;
        b = 1;
        return mid > 0.0f ? t / mid : 0.0f;
    }
    b = static_cast<std::size_t>(std::upper_bound(times.begin(), times.end(), t) - times.begin());
    b = std::clamp<std::size_t>(b, 1, times.size() - 1);
    a = b - 1;
    const float span = times[b] - times[a];
    return span > 0.0f ? (t - times[a]) / span : 0.0f;
}

template <class T>
T life_sample(const M2LifeTrack<T>& track, float t, T rest) {
    if (track.values.empty()) return rest;
    if (track.values.size() == 1 || track.times.size() < 2) return track.values[0];
    std::size_t a = 0, b = 0;
    const float f = std::clamp(life_keys(track.times, t, a, b), 0.0f, 1.0f);
    if (b >= track.values.size()) return track.values.back();
    return track.values[a] + (track.values[b] - track.values[a]) * f;
}

} // namespace

glm::vec3 m2_sample(const M2Track<glm::vec3>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                    std::uint32_t global_time, glm::vec3 rest) {
    return sample_value(track, model, sequence, time, global_time, rest);
}

float m2_sample(const M2Track<float>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                std::uint32_t global_time, float rest) {
    return sample_value(track, model, sequence, time, global_time, rest);
}

namespace {
template <class T>
bool blends(const M2Track<T>& track, const SequenceBlend* from) {
    return from && from->weight > 0.0f && track.global_sequence < 0;
}
} // namespace

glm::vec3 m2_sample(const M2Track<glm::vec3>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                    std::uint32_t global_time, glm::vec3 rest, const SequenceBlend* from) {
    const glm::vec3 v = m2_sample(track, model, sequence, time, global_time, rest);
    if (!blends(track, from)) return v;
    return v + (m2_sample(track, model, from->sequence, from->ms, global_time, rest) - v) * from->weight;
}

glm::quat m2_sample(const M2Track<glm::quat>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                    std::uint32_t global_time, glm::quat rest, const SequenceBlend* from) {
    const glm::quat v = m2_sample(track, model, sequence, time, global_time, rest);
    if (!blends(track, from)) return v;
    return glm::slerp(v, m2_sample(track, model, from->sequence, from->ms, global_time, rest), from->weight);
}

float m2_sample(const M2Track<float>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                std::uint32_t global_time, float rest, const SequenceBlend* from) {
    const float v = m2_sample(track, model, sequence, time, global_time, rest);
    if (!blends(track, from)) return v;
    return v + (m2_sample(track, model, from->sequence, from->ms, global_time, rest) - v) * from->weight;
}

float m2_blend_weight(float remaining) {
    if (!(remaining > 0.0f)) return 0.0f;
    if (remaining >= 1.0f) return 1.0f;
    return remaining * ((3.0f - (remaining + remaining)) * remaining);
}

float m2_first_value(const M2Track<float>& track, float rest) {
    if (track.sequences.empty() || track.sequences[0].values.empty()) return rest;
    return track.sequences[0].values[0];
}

glm::vec3 m2_life_sample(const M2LifeTrack<glm::vec3>& track, float t, glm::vec3 rest) {
    return life_sample(track, t, rest);
}
glm::vec2 m2_life_sample(const M2LifeTrack<glm::vec2>& track, float t, glm::vec2 rest) {
    return life_sample(track, t, rest);
}
float m2_life_sample(const M2LifeTrack<float>& track, float t, float rest) { return life_sample(track, t, rest); }

glm::quat m2_sample(const M2Track<glm::quat>& track, const M2Model& model, std::size_t sequence, std::uint32_t time,
                    std::uint32_t global_time, glm::quat rest) {
    std::uint32_t at = 0;
    const auto* k = keys_at(track, model, sequence, time, global_time, at);
    if (!k) return rest;
    const Span s = span_of(k->times, at);
    if (s.a == s.b || track.interpolation == M2Track<glm::quat>::kNone) return k->values[s.a];
    // Linear, and the splines (not seen on rotations): a lerp of the components, normalized, as the client's
    // C4Quaternion::Nlerp (M2AnimateTrack<M2CompQuat> @0x00828680), which does not turn either key the shorter way.
    const glm::quat q = k->values[s.a] * (1.0f - s.f) + k->values[s.b] * s.f;

    const float len = glm::length(q);
    return len > 0.0f ? q / len : k->values[s.a];
}


namespace {

glm::vec3 unit_or_zero(const glm::vec3& v) {
    const float len = glm::length(v);
    return len > 0.0f ? v / len : v; // NormalizeSafe
}

} // namespace

glm::mat4 m2_billboarded(const glm::mat4& bone, const glm::mat3& local, std::uint32_t kind, const glm::vec3& pivot,
                         const glm::mat3& view) {
    const glm::vec3 scale(glm::length(glm::vec3(bone[0])), glm::length(glm::vec3(bone[1])),
                          glm::length(glm::vec3(bone[2])));
    const glm::vec3 at = glm::vec3(bone * glm::vec4(pivot, 1.0f));
    glm::vec3 a = view * glm::vec3(bone[0]), b = view * glm::vec3(bone[1]), c = view * glm::vec3(bone[2]);
    auto towards_eye = [](const glm::vec3& v) { return unit_or_zero(glm::vec3(v.y, v.z, -v.x)); };
    switch (kind) {
    case 8:
        a = towards_eye(local[0]);
        b = towards_eye(local[1]);
        c = towards_eye(local[2]);
        break;
    case 16:
        a = unit_or_zero(a);
        b = unit_or_zero(glm::vec3(a.y, -a.x, 0.0f));
        c = glm::vec3(a.z * b.y - b.z * a.y, a.x * b.z - b.x * a.z, b.x * a.y - a.x * b.y);
        break;
    case 32:
        b = unit_or_zero(b);
        a = unit_or_zero(glm::vec3(-b.y, b.x, 0.0f));
        c = glm::vec3(a.z * b.y - b.z * a.y, a.x * b.z - b.x * a.z, b.x * a.y - a.x * b.y);
        break;
    case 64:
        c = unit_or_zero(c);
        b = unit_or_zero(glm::vec3(c.y, -c.x, 0.0f));
        a = glm::vec3(c.y * b.z - c.z * b.y, b.x * c.z - b.z * c.x, b.y * c.x - b.x * c.y);
        break;
    default: return bone;
    }
    // Back to model space: `view` only turns (and mirrors), so its transpose undoes it.
    const glm::mat3 back = glm::transpose(view);
    glm::mat4 out(1.0f);
    out[0] = glm::vec4(back * a * scale.x, 0.0f);
    out[1] = glm::vec4(back * b * scale.y, 0.0f);
    out[2] = glm::vec4(back * c * scale.z, 0.0f);
    out[3] = glm::vec4(at - glm::mat3(out) * pivot, 1.0f);
    return out;
}

glm::mat3 m2_camera_frame(const glm::mat4& camera_view, const glm::mat4& placed) {
    // The camera's right, up and ahead in the world: the view matrix's rows (ahead is its -z).
    const glm::vec3 right(camera_view[0][0], camera_view[1][0], camera_view[2][0]);
    const glm::vec3 up(camera_view[0][1], camera_view[1][1], camera_view[2][1]);
    const glm::vec3 ahead(-camera_view[0][2], -camera_view[1][2], -camera_view[2][2]);
    // The model's axes in the world, without the placement's scale.
    const glm::mat3 turn(unit_or_zero(glm::vec3(placed[0])), unit_or_zero(glm::vec3(placed[1])),
                         unit_or_zero(glm::vec3(placed[2])));
    // Row by row: a model vector's world direction measured along right, up and ahead.
    return glm::transpose(glm::mat3(right, up, ahead)) * turn;
}

namespace {

// Bone `b`'s own matrix: its translation, rotation (in `r`, for a billboard) and scale about its pivot.
glm::mat4 bone_local(const M2Model& model, const M2Bone& b, std::size_t sequence, std::uint32_t time,
                     std::uint32_t global_time, glm::quat& r) {
    const glm::vec3 t = m2_sample(b.translation, model, sequence, time, global_time, glm::vec3(0.0f));
    r = m2_sample(b.rotation, model, sequence, time, global_time, glm::quat(1, 0, 0, 0));
    const glm::vec3 s = m2_sample(b.scale, model, sequence, time, global_time, glm::vec3(1.0f));
    return glm::translate(glm::mat4(1.0f), b.pivot + t) * glm::mat4_cast(r) * glm::scale(glm::mat4(1.0f), s) *
           glm::translate(glm::mat4(1.0f), -b.pivot);
}

} // namespace

std::vector<glm::mat4> m2_pose(const M2Model& model, std::size_t sequence, std::uint32_t time,
                               std::uint32_t global_time, const glm::mat3* view) {
    std::vector<glm::mat4> out;
    m2_pose(model, sequence, time, global_time, view, out);
    return out;
}

void m2_pose(const M2Model& model, std::size_t sequence, std::uint32_t time, std::uint32_t global_time,
             const glm::mat3* view, std::vector<glm::mat4>& out) {
    const std::size_t n = model.bones.size();
    out.assign(n, glm::mat4(1.0f));
    bool ordered = true;
    for (std::size_t i = 0; i < n && ordered; ++i) {
        const std::int16_t p = model.bones[i].parent;
        ordered = p < 0 || static_cast<std::size_t>(p) < i || static_cast<std::size_t>(p) >= n;
    }
    if (ordered) {
        for (std::size_t i = 0; i < n; ++i) {
            const M2Bone& b = model.bones[i];
            glm::quat r;
            glm::mat4 local = bone_local(model, b, sequence, time, global_time, r);
            if (b.parent >= 0 && static_cast<std::size_t>(b.parent) < n)
                local = out[static_cast<std::size_t>(b.parent)] * local;
            if (const std::uint32_t kind = b.flags & 0x78; kind && view)
                local = m2_billboarded(local, glm::mat3_cast(r), kind, b.pivot, *view);
            out[i] = local;
        }
        return;
    }
    // A parent after its child, or itself: each bone made after its parent. Walked with a list rather than by
    // recursion, so a crafted file's long parent chain cannot run the stack out.
    std::vector<std::uint8_t> state(n, 0); // 0 not yet, 1 being made (a parent loop), 2 done
    std::vector<std::size_t> chain;
    for (std::size_t start = 0; start < n; ++start) {
        // Up from the bone to the first parent that is made, being made, or none.
        for (std::size_t i = start; state[i] == 0;) {
            state[i] = 1;
            chain.push_back(i);
            const std::int16_t p = model.bones[i].parent;
            if (p < 0 || static_cast<std::size_t>(p) >= n) break;
            i = static_cast<std::size_t>(p);
        }
        // Then down again, each bone after its parent.
        while (!chain.empty()) {
            const std::size_t i = chain.back();
            chain.pop_back();
            const M2Bone& b = model.bones[i];
            glm::quat r;
            glm::mat4 local = bone_local(model, b, sequence, time, global_time, r);
            if (b.parent >= 0 && static_cast<std::size_t>(b.parent) < n) {
                const auto p = static_cast<std::size_t>(b.parent);
                if (state[p] == 2) local = out[p] * local; // a parent loop: the bone is taken as a root
            }
            if (const std::uint32_t kind = b.flags & 0x78; kind && view)
                local = m2_billboarded(local, glm::mat3_cast(r), kind, b.pivot, *view);
            out[i] = local;
            state[i] = 2;
        }
    }
}

glm::vec3 m2_skin_position(const M2Vertex& v, const std::vector<glm::mat4>& bones) {
    glm::vec3 p(0.0f);
    float total = 0.0f;
    for (std::size_t i = 0; i < 4; ++i) {
        if (v.bone_weights[i] == 0 || v.bone_indices[i] >= bones.size()) continue;
        const float w = static_cast<float>(v.bone_weights[i]) / 255.0f;
        p += w * glm::vec3(bones[v.bone_indices[i]] * glm::vec4(v.position, 1.0f));
        total += w;
    }
    return total <= 0.0f ? v.position : p / total;
}

M2Vertex m2_skin_vertex(const M2Vertex& v, const std::vector<glm::mat4>& bones) {
    glm::vec3 p(0.0f), nrm(0.0f);
    float total = 0.0f;
    for (std::size_t i = 0; i < 4; ++i) {
        if (v.bone_weights[i] == 0 || v.bone_indices[i] >= bones.size()) continue;
        const float w = static_cast<float>(v.bone_weights[i]) / 255.0f;
        const glm::mat4& m = bones[v.bone_indices[i]];
        p += w * glm::vec3(m * glm::vec4(v.position, 1.0f));
        nrm += w * (glm::mat3(m) * v.normal);
        total += w;
    }
    if (total <= 0.0f) return v;
    M2Vertex out = v;
    out.position = p / total;
    if (glm::dot(nrm, nrm) > 0.0f) out.normal = glm::normalize(nrm);
    return out;
}

glm::vec4 m2_batch_color(const M2Model& model, const M2Skin::Batch& batch, std::size_t sequence, std::uint32_t time,
                         std::uint32_t global_time, const SequenceBlend* from) {
    glm::vec4 out(1.0f);
    if (batch.color < model.colors.size()) {
        const M2Color& c = model.colors[batch.color];
        out = glm::vec4(m2_sample(c.color, model, sequence, time, global_time, glm::vec3(1.0f), from),
                        m2_sample(c.alpha, model, sequence, time, global_time, 1.0f, from));
    }
    if (batch.texture_count && batch.transparency_combo < model.transparency_lookup.size()) {
        const std::uint16_t w = model.transparency_lookup[batch.transparency_combo];
        if (w < model.texture_weights.size())
            out.a *= m2_sample(model.texture_weights[w], model, sequence, time, global_time, 1.0f, from);
    }
    return out;
}

bool m2_batch_seen(const M2Model& model, const M2Skin::Batch& batch, std::size_t sequence) {
    const std::size_t keyed = m2_keyed_sequence(model, sequence);
    const std::uint32_t length = keyed < model.sequences.size() ? model.sequences[keyed].duration : 0;
    constexpr std::uint32_t kStepMs = 33; // as a creature's clips are sampled (m2_creatures.cpp)
    for (std::uint32_t t = 0;; t = std::min(t + kStepMs, length)) {
        if (m2_batch_color(model, batch, sequence, t, t).a >= kM2UnseenAlpha) return true;
        if (t >= length) return false;
    }
}

glm::mat3 m2_batch_uv_transform(const M2Model& model, const M2Skin::Batch& batch, std::size_t sequence,
                                std::uint32_t time, std::uint32_t global_time, const SequenceBlend* from) {
    if (batch.transform_combo >= model.transform_lookup.size()) return glm::mat3(1.0f);
    const std::uint16_t i = model.transform_lookup[batch.transform_combo];
    if (i >= model.texture_transforms.size()) return glm::mat3(1.0f);
    const M2TextureTransform& x = model.texture_transforms[i];
    const glm::vec3 t = m2_sample(x.translation, model, sequence, time, global_time, glm::vec3(0.0f), from);
    const glm::vec3 s = m2_sample(x.scaling, model, sequence, time, global_time, glm::vec3(1.0f), from);
    const glm::quat q = m2_sample(x.rotation, model, sequence, time, global_time, glm::quat(1, 0, 0, 0), from);
    const glm::mat3 r3 = glm::mat3_cast(q);
    // 2D homogeneous, columns: about the centre (0.5, 0.5).
    auto about_centre = [](const glm::mat3& m) {
        const glm::mat3 to(1, 0, 0, 0, 1, 0, -0.5f, -0.5f, 1), back(1, 0, 0, 0, 1, 0, 0.5f, 0.5f, 1);
        return back * m * to;
    };
    const glm::mat3 rotate = about_centre(glm::mat3(r3[0][0], r3[0][1], 0, r3[1][0], r3[1][1], 0, 0, 0, 1));
    const glm::mat3 scale = about_centre(glm::mat3(s.x, 0, 0, 0, s.y, 0, 0, 0, 1));
    const glm::mat3 move(1, 0, 0, 0, 1, 0, t.x, t.y, 1);
    return rotate * scale * move;
}

std::size_t m2_batch_uv_set(const M2Model& model, const M2Skin::Batch& batch) {
    if (batch.uv_combo < model.uv_lookup.size() && model.uv_lookup[batch.uv_combo] == 1) return 1;
    return 0;
}

std::optional<Mesh> m2_static_mesh(const M2Model& model, const M2Skin& skin, std::vector<std::string>* skipped,
                                   std::string* error, const std::function<bool(std::size_t)>& leave_out,
                                   std::shared_ptr<const M2Model> animate, std::size_t animate_sequence) {

    auto fail = [&](const std::string& why) -> std::optional<Mesh> {
        if (error) *error = why;
        return std::nullopt;
    };
    if (skin.indices.size() % 3 != 0) return fail("skin indices not whole triangles");
    for (std::uint16_t i : skin.indices)
        if (i >= skin.vertices.size()) return fail("skin index past the skin's vertices");
    // A skin vertex past the model's: a skin made for another copy of the model (a converted ogre's, one geoset's 83
    // vertices past its 8,227). It becomes a placeholder, and the batches whose triangles use it are left out; the
    // rest of the model draws. Every vertex past: refused.
    std::size_t past = 0;
    for (std::uint16_t v : skin.vertices) past += v >= model.vertices.size();
    if (past && past == skin.vertices.size()) return fail("skin vertex past the model's vertices");
    auto uses_past = [&](const M2Skin::Section& section) {
        for (std::uint32_t i = 0; i < section.index_count; ++i)
            if (skin.vertices[skin.indices[section.first_index + i]] >= model.vertices.size()) return true;
        return false;
    };

    Mesh mesh;
    mesh.name = model.name;
    mesh.front_ccw = kFrontCcw;
    mesh.vertices.reserve(skin.vertices.size());
    for (std::uint16_t k : skin.vertices) {
        if (k >= model.vertices.size()) {
            mesh.vertices.emplace_back(); // past the model's: no triangle drawn uses it
            continue;
        }
        const M2Vertex& m = model.vertices[k];
        Vertex v;
        v.position = m.position;
        v.normal = m.normal;
        v.uv = m.uv[0];
        v.uv2 = m.uv[1];
        mesh.vertices.push_back(v);
    }

    std::map<std::string, std::size_t> reasons; // why batches were left out, and how many
    auto skip = [&](const std::string& why) { ++reasons[why]; };
    std::map<std::tuple<std::string, std::uint16_t, std::uint16_t>, std::uint32_t> materials;
    for (std::size_t bi = 0; bi < skin.batches.size(); ++bi) {
        const M2Skin::Batch& b = skin.batches[bi];
        if (leave_out && leave_out(bi)) continue;
        if (b.section >= skin.sections.size()) {
            skip("a batch names no section");
            continue;
        }
        const M2Skin::Section& section = skin.sections[b.section];
        if (std::uint64_t{section.first_index} + section.index_count > skin.indices.size() || section.index_count % 3) {
            skip("a batch's section lies outside the skin's triangles");
            continue;
        }
        if (past && uses_past(section)) {
            skip("a batch's triangles use a vertex past the model's (the skin does not fit it)");
            continue;
        }
        if (b.layer != 0 && !animate) {
            skip("a layer drawn over another (not drawn yet)");
            continue;
        }
        if (animate && b.uv_combo < model.uv_lookup.size() && model.uv_lookup[b.uv_combo] < 0) {
            skip("a batch on the environment map (not drawn yet)");
            continue;
        }
        if (b.material >= model.materials.size() || b.texture_combo >= model.texture_lookup.size() ||
            model.texture_lookup[b.texture_combo] >= model.textures.size()) {
            skip("a batch names a material or texture the model does not have");
            continue;
        }
        const M2Material& mat = model.materials[b.material];
        const M2Texture& tex = model.textures[model.texture_lookup[b.texture_combo]];
        if (tex.type != 0 || tex.file.empty()) {
            skip("a replaceable texture (type " + std::to_string(tex.type) + "), which the game's data tables give");
            continue;
        }
        Material out;
        switch (mat.blend) {
        case 0: out.blend = BlendMode::Opaque; break;
        case 1: out.blend = BlendMode::Masked; break; // alpha key: a cut-out
        case 2:                                         // alpha: blended by the texel's alpha, no depth write
            out.blend = BlendMode::Masked;
            out.eqg_shader = EqgShader::Alpha;
            break;
        case 3:
        case 4: out.blend = BlendMode::Additive; break; // added, with or without the texel's alpha
        default:
            skip("blend mode " + std::to_string(mat.blend) + " (modulate), which has no equivalent here yet");
            continue;
        }
        out.two_sided = (mat.flags & 0x4) != 0;
        out.frames = {tex.file};
        out.raw_render_method = (std::uint32_t{mat.flags} << 16) | mat.blend;
        if (animate) {
            out.animation = m2_batch_animation(animate, b, animate_sequence);
            out.additive_by_alpha = mat.blend == 4;
        }
        // A batch with an animation is a material of its own; the rest share one by texture, blend and flags.
        const auto key = std::make_tuple(lower(tex.file) + (out.animation ? "#" + std::to_string(bi) : std::string()),
                                         mat.blend, mat.flags);
        auto [found, fresh] = materials.try_emplace(key, static_cast<std::uint32_t>(mesh.materials.size()));
        if (fresh) {
            out.name = tex.file + "#" + std::to_string(mat.blend);
            mesh.materials.push_back(out);
        }
        MeshPart part;
        part.first_index = static_cast<std::uint32_t>(mesh.indices.size());
        part.index_count = section.index_count;
        part.material = found->second;
        part.solid = false; // the look only: collision keeps the zone's own mesh
        for (std::uint32_t i = 0; i < section.index_count; ++i)
            mesh.indices.push_back(skin.indices[section.first_index + i]);
        mesh.parts.push_back(part);
    }
    if (skipped)
        for (const auto& [why, n] : reasons)
            skipped->push_back(why + (n > 1 ? " (" + std::to_string(n) + " batches)" : ""));
    return mesh;
}

namespace {

template <class T>
bool changes(const M2Track<T>& track) {
    for (const auto& k : track.sequences)
        if (k.time_count > 1) return true;
    return false;
}

} // namespace

namespace {

bool bone_moves_itself(const M2Bone& b) {
    return (b.flags & 0x78) || changes(b.translation) || changes(b.rotation) || changes(b.scale);
}

// Whether bone `i` moves (a billboard, or a track of more than one key), or one above it does. `known` holds each
// bone's answer once found (0 not yet, 1 being walked, 2 still, 3 moves), so a batch's vertices walk each chain once,
// and the walk is a loop, so a crafted file's long parent chain cannot run the stack out. A parent loop with no moving
// bone in it is still.
bool bone_moves(const M2Model& model, std::size_t i, std::vector<std::uint8_t>& known,
                std::vector<std::size_t>& path) {
    const std::size_t n = model.bones.size();
    if (i >= n) return false;
    bool moves = false;
    path.clear();
    for (std::size_t at = i;;) {
        if (known[at] >= 2) {
            moves = known[at] == 3;
            break;
        }
        if (known[at] == 1) break; // a loop, none of it moving
        known[at] = 1;
        path.push_back(at);
        const M2Bone& b = model.bones[at];
        if (bone_moves_itself(b)) {
            moves = true;
            break;
        }
        if (b.parent < 0 || static_cast<std::size_t>(b.parent) >= n) break;
        at = static_cast<std::size_t>(b.parent);
    }
    for (std::size_t at : path) known[at] = moves ? 3 : 2;
    return moves;
}

class M2BatchAnimation final : public MaterialAnimation {
public:
    M2BatchAnimation(std::shared_ptr<const M2Model> model, const M2Skin::Batch& batch, std::size_t sequence)
        : model_(std::move(model)), batch_(batch), sequence_(sequence) {}
    const M2Skin::Batch& batch() const { return batch_; }
    void sample(std::uint64_t time_ms, glm::vec4& color, glm::mat3& uv) const override {
        // The clock in ms wraps past 32 bits, as the client's does; the sequence loops on it.
        const auto t = static_cast<std::uint32_t>(time_ms & 0xffffffffu);
        const std::size_t keyed = m2_keyed_sequence(*model_, sequence_);
        const std::uint32_t length = keyed < model_->sequences.size() ? model_->sequences[keyed].duration : 0;
        const std::uint32_t in_sequence = length ? t % length : 0;
        color = m2_batch_color(*model_, batch_, sequence_, in_sequence, t);
        uv = m2_batch_uv_transform(*model_, batch_, sequence_, in_sequence, t);
    }
    bool sample_in(std::size_t sequence, std::uint32_t sequence_ms, std::uint64_t time_ms, const SequenceBlend* from,
                   glm::vec4& color, glm::mat3& uv) const override {
        const auto t = static_cast<std::uint32_t>(time_ms & 0xffffffffu);
        color = m2_batch_color(*model_, batch_, sequence, sequence_ms, t, from);
        uv = m2_batch_uv_transform(*model_, batch_, sequence, sequence_ms, t, from);
        return true;
    }

private:
    std::shared_ptr<const M2Model> model_;
    M2Skin::Batch batch_;
    std::size_t sequence_ = 0;
};

} // namespace

bool m2_still(const M2Model& model) {
    for (const M2Bone& b : model.bones)
        if (bone_moves_itself(b)) return false;
    return true;
}

bool m2_posed_batch(const M2Model& model, const M2Skin& skin, const M2Skin::Batch& batch) {
    if (batch.section >= skin.sections.size()) return false;
    const M2Skin::Section& section = skin.sections[batch.section];
    const std::size_t end = std::min<std::size_t>(std::size_t{section.first_index} + section.index_count,
                                                  skin.indices.size());
    std::vector<std::uint8_t> known(model.bones.size(), 0);
    std::vector<std::size_t> path;
    for (std::size_t i = section.first_index; i < end; ++i) {
        const std::uint16_t local = skin.indices[i];
        if (local >= skin.vertices.size() || skin.vertices[local] >= model.vertices.size()) continue;
        const M2Vertex& v = model.vertices[skin.vertices[local]];
        for (std::size_t k = 0; k < 4; ++k)
            if (v.bone_weights[k] != 0 && bone_moves(model, v.bone_indices[k], known, path)) return true;
    }
    return false;
}

bool m2_has_item_effects(const M2Model& model, const M2Skin& skin) {
    if (!model.particle_emitters.empty() || !model.ribbons.empty()) return true;
    for (const M2Skin::Batch& b : skin.batches) {
        if (b.texture_combo >= model.texture_lookup.size() || !m2_posed_batch(model, skin, b)) continue;
        const std::uint16_t t = model.texture_lookup[b.texture_combo];
        if (t < model.textures.size() && model.textures[t].type == 0 && !model.textures[t].file.empty()) return true;
    }
    return false;
}

std::shared_ptr<const MaterialAnimation> m2_batch_animation(std::shared_ptr<const M2Model> model,
                                                            const M2Skin::Batch& batch, std::size_t sequence) {
    if (!model) return nullptr;
    const bool color = batch.color < model->colors.size();
    const bool weight = batch.texture_count && batch.transparency_combo < model->transparency_lookup.size() &&
                        model->transparency_lookup[batch.transparency_combo] < model->texture_weights.size();
    const bool transform = batch.transform_combo < model->transform_lookup.size() &&
                           model->transform_lookup[batch.transform_combo] < model->texture_transforms.size();
    if (!color && !weight && !transform) return nullptr;
    return std::make_shared<M2BatchAnimation>(std::move(model), batch, sequence);
}

const M2Skin::Batch* m2_animation_batch(const MaterialAnimation& animation) {
    const auto* m2 = dynamic_cast<const M2BatchAnimation*>(&animation);
    return m2 ? &m2->batch() : nullptr;
}

const M2Attachment* m2_attachment(const M2Model& model, std::uint32_t id) {
    if (id >= model.attachment_lookup.size()) return nullptr;
    const std::uint16_t index = model.attachment_lookup[id];
    return index < model.attachments.size() ? &model.attachments[index] : nullptr;
}

} // namespace hailstone::assets
