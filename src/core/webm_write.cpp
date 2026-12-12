#include "core/webm_write.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <system_error>

namespace hailstone {

namespace {

using Bytes = std::vector<unsigned char>;

// An EBML element: its ID's bytes, its size as an 8-byte variable-length integer, then its payload.
void element(Bytes& out, std::uint32_t id, const Bytes& payload) {
    for (int shift = 24; shift >= 0; shift -= 8)
        if (const auto b = static_cast<unsigned char>((id >> shift) & 0xff); b || shift == 0 || (id >> shift) > 0xff)
            out.push_back(b);
    out.push_back(0x01);
    const std::uint64_t size = payload.size();
    for (int shift = 48; shift >= 0; shift -= 8) out.push_back(static_cast<unsigned char>((size >> shift) & 0xff));
    out.insert(out.end(), payload.begin(), payload.end());
}

Bytes uint_payload(std::uint64_t v) {
    Bytes b;
    int shift = 56;
    while (shift > 0 && ((v >> shift) & 0xff) == 0) shift -= 8;
    for (; shift >= 0; shift -= 8) b.push_back(static_cast<unsigned char>((v >> shift) & 0xff));
    return b;
}
void uint_element(Bytes& out, std::uint32_t id, std::uint64_t v) { element(out, id, uint_payload(v)); }
void text_element(Bytes& out, std::uint32_t id, std::string_view s) { element(out, id, Bytes(s.begin(), s.end())); }
void float_element(Bytes& out, std::uint32_t id, double v) {
    const auto bits = std::bit_cast<std::uint64_t>(v);
    Bytes b;
    for (int shift = 56; shift >= 0; shift -= 8) b.push_back(static_cast<unsigned char>((bits >> shift) & 0xff));
    element(out, id, b);
}

} // namespace

std::vector<unsigned char> encode_webm_vp8(std::span<const WebmFrame> frames, std::uint32_t width,
                                           std::uint32_t height, double fps, std::string_view comment) {
    if (frames.empty() || !frames.front().key || !(fps >= 1.0 && fps <= 1000.0)) return {};
    const double frame_ms = 1000.0 / fps;
    if (static_cast<double>(frames.size()) * frame_ms > 32767.0) return {};
    Bytes out;
    Bytes header;
    uint_element(header, 0x4286, 1);  // EBMLVersion
    uint_element(header, 0x42F7, 1);  // EBMLReadVersion
    uint_element(header, 0x42F2, 4);  // EBMLMaxIDLength
    uint_element(header, 0x42F3, 8);  // EBMLMaxSizeLength
    text_element(header, 0x4282, "webm");
    uint_element(header, 0x4287, 2);  // DocTypeVersion
    uint_element(header, 0x4285, 2);  // DocTypeReadVersion
    element(out, 0x1A45DFA3, header); // EBML

    Bytes segment;
    Bytes info;
    uint_element(info, 0x2AD7B1, 1000000); // TimecodeScale: milliseconds
    float_element(info, 0x4489, static_cast<double>(frames.size()) * frame_ms); // Duration
    text_element(info, 0x4D80, "Hailstone");                                    // MuxingApp
    text_element(info, 0x5741, "Hailstone");                                    // WritingApp
    element(segment, 0x1549A966, info);

    Bytes video;
    uint_element(video, 0xB0, width);  // PixelWidth
    uint_element(video, 0xBA, height); // PixelHeight
    Bytes track;
    uint_element(track, 0xD7, 1);   // TrackNumber
    uint_element(track, 0x73C5, 1); // TrackUID
    uint_element(track, 0x83, 1);   // TrackType: video
    uint_element(track, 0x9C, 0);   // FlagLacing
    text_element(track, 0x86, "V_VP8");
    uint_element(track, 0x23E383, static_cast<std::uint64_t>(std::llround(frame_ms * 1e6))); // DefaultDuration (ns)
    element(track, 0xE0, video);
    Bytes tracks;
    element(tracks, 0xAE, track);
    element(segment, 0x1654AE6B, tracks);

    if (!comment.empty()) {
        Bytes simple;
        text_element(simple, 0x45A3, "COMMENT"); // TagName
        text_element(simple, 0x4487, comment);   // TagString
        Bytes targets;
        uint_element(targets, 0x68CA, 50); // TargetTypeValue: the whole clip
        Bytes tag;
        element(tag, 0x63C0, targets);
        element(tag, 0x67C8, simple);
        Bytes tags;
        element(tags, 0x7373, tag);
        element(segment, 0x1254C367, tags);
    }

    Bytes cluster;
    uint_element(cluster, 0xE7, 0); // Timecode
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto ms = static_cast<std::int16_t>(std::lround(static_cast<double>(i) * frame_ms));
        Bytes block = {0x81, static_cast<unsigned char>((static_cast<std::uint16_t>(ms) >> 8) & 0xff),
                       static_cast<unsigned char>(static_cast<std::uint16_t>(ms) & 0xff),
                       static_cast<unsigned char>(frames[i].key ? 0x80 : 0x00)};
        block.insert(block.end(), frames[i].data.begin(), frames[i].data.end());
        element(cluster, 0xA3, block); // SimpleBlock
    }
    element(segment, 0x1F43B675, cluster);
    element(out, 0x18538067, segment);
    return out;
}

bool write_webm_vp8(const std::filesystem::path& path, std::span<const WebmFrame> frames, std::uint32_t width,
                    std::uint32_t height, double fps, std::string_view comment) {
    const auto webm = encode_webm_vp8(frames, width, height, fps, comment);
    if (webm.empty()) return false;
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(webm.data()), static_cast<std::streamsize>(webm.size()));
    out.close();
    return !out.fail();
}

} // namespace hailstone
