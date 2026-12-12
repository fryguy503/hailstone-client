#include "core/jpeg_write.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <system_error>

namespace hailstone {

namespace {

// The natural (row by row) index of each coefficient in zig-zag order (T.81 Figure A.6).
constexpr std::array<std::uint8_t, 64> kZigzag{
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// The example quantization tables (T.81 Annex K.1), natural order.
constexpr std::array<std::uint8_t, 64> kLumaQuant{
    16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,  14, 13, 16, 24, 40,  57,
    69, 56, 14, 17, 22,  29,  51,  87,  80, 62, 18, 22, 37,  56,  68,  109, 103, 77, 24, 35, 55, 64,
    81, 104, 113, 92, 49, 64, 78,  87,  103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
constexpr std::array<std::uint8_t, 64> kChromaQuant{
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99,
    99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

// The example Huffman tables (T.81 Annex K.3): codes of each length 1 to 16, then the values in code order.
constexpr std::array<std::uint8_t, 16> kDcLumaBits{0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
constexpr std::array<std::uint8_t, 12> kDcValues{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr std::array<std::uint8_t, 16> kDcChromaBits{0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
constexpr std::array<std::uint8_t, 16> kAcLumaBits{0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
constexpr std::array<std::uint8_t, 162> kAcLumaValues{
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71,
    0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37,
    0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83,
    0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3,
    0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
constexpr std::array<std::uint8_t, 16> kAcChromaBits{0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
constexpr std::array<std::uint8_t, 162> kAcChromaValues{
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22,
    0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1,
    0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36,
    0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a,
    0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a,
    0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba,
    0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

struct Code {
    std::uint16_t bits = 0;
    std::uint8_t length = 0;
};
using CodeTable = std::array<Code, 256>;

// Canonical codes from a table's counts and values (T.81 Annex C).
CodeTable make_codes(std::span<const std::uint8_t, 16> counts, std::span<const std::uint8_t> values) {
    CodeTable table{};
    std::uint16_t code = 0;
    std::size_t k = 0;
    for (std::size_t length = 1; length <= 16; ++length) {
        for (std::uint8_t i = 0; i < counts[length - 1]; ++i, ++k)
            table[values[k]] = Code{code++, static_cast<std::uint8_t>(length)};
        code = static_cast<std::uint16_t>(code << 1);
    }
    return table;
}

// A quantization table scaled for `quality` as libjpeg's jpeg_quality_scaling does, each step 1 to 255.
std::array<std::uint8_t, 64> scaled(const std::array<std::uint8_t, 64>& base, int quality) {
    const int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
    std::array<std::uint8_t, 64> out{};
    for (std::size_t i = 0; i < 64; ++i)
        out[i] = static_cast<std::uint8_t>(std::clamp((base[i] * scale + 50) / 100, 1, 255));
    return out;
}

class BitWriter {
public:
    explicit BitWriter(std::vector<unsigned char>& out) : out_(out) {}
    void put(std::uint32_t bits, int length) {
        for (int i = length - 1; i >= 0; --i) {
            byte_ = static_cast<std::uint8_t>((byte_ << 1) | ((bits >> i) & 1u));
            if (++count_ == 8) emit();
        }
    }
    // The last byte padded with 1 bits (T.81 F.1.2.3).
    void flush() {
        while (count_ != 0) put(1, 1);
    }

private:
    void emit() {
        out_.push_back(byte_);
        if (byte_ == 0xff) out_.push_back(0x00); // a stuffed zero after every 0xFF in the entropy data
        byte_ = 0;
        count_ = 0;
    }
    std::vector<unsigned char>& out_;
    std::uint8_t byte_ = 0;
    int count_ = 0;
};

// The number of bits a coefficient's magnitude takes (its category).
int category(int v) {
    int n = 0;
    for (int a = v < 0 ? -v : v; a; a >>= 1) ++n;
    return n;
}

// Its bits as written after its category: a negative value as its one's complement.
std::uint32_t magnitude_bits(int v, int size) {
    return static_cast<std::uint32_t>(v < 0 ? v + (1 << size) - 1 : v);
}

// The forward DCT of one block of level-shifted samples (T.81 A.3.3), quantized into zig-zag order.
void transform(const std::array<float, 64>& block, const std::array<std::uint8_t, 64>& quant,
               std::array<int, 64>& out) {
    static const std::array<float, 64> cosines = [] {
        std::array<float, 64> c{};
        for (std::size_t u = 0; u < 8; ++u)
            for (std::size_t x = 0; x < 8; ++x)
                c[u * 8 + x] = static_cast<float>(
                    std::cos((2.0 * static_cast<double>(x) + 1.0) * static_cast<double>(u) * 3.14159265358979323846 / 16.0) *
                    (u == 0 ? std::sqrt(0.5) : 1.0));
        return c;
    }();
    std::array<float, 64> rows{};
    for (std::size_t y = 0; y < 8; ++y)
        for (std::size_t u = 0; u < 8; ++u) {
            float s = 0.0f;
            for (std::size_t x = 0; x < 8; ++x) s += block[y * 8 + x] * cosines[u * 8 + x];
            rows[y * 8 + u] = s * 0.5f;
        }
    for (std::size_t k = 0; k < 64; ++k) {
        const std::size_t natural = kZigzag[k];
        const std::size_t v = natural / 8, u = natural % 8;
        float s = 0.0f;
        for (std::size_t y = 0; y < 8; ++y) s += rows[y * 8 + u] * cosines[v * 8 + y];
        s *= 0.5f;
        out[k] = static_cast<int>(std::lround(s / static_cast<float>(quant[natural])));
    }
}

void encode_block(BitWriter& w, const std::array<int, 64>& c, int& previous_dc, const CodeTable& dc,
                  const CodeTable& ac) {
    const int diff = c[0] - previous_dc;
    previous_dc = c[0];
    const int dc_size = category(diff);
    w.put(dc[static_cast<std::size_t>(dc_size)].bits, dc[static_cast<std::size_t>(dc_size)].length);
    if (dc_size) w.put(magnitude_bits(diff, dc_size), dc_size);
    int run = 0;
    for (std::size_t k = 1; k < 64; ++k) {
        if (c[k] == 0) {
            ++run;
            continue;
        }
        while (run > 15) { // ZRL: sixteen zeros
            w.put(ac[0xf0].bits, ac[0xf0].length);
            run -= 16;
        }
        const int size = category(c[k]);
        const auto symbol = static_cast<std::size_t>((run << 4) | size);
        w.put(ac[symbol].bits, ac[symbol].length);
        w.put(magnitude_bits(c[k], size), size);
        run = 0;
    }
    if (run) w.put(ac[0x00].bits, ac[0x00].length); // EOB
}

void put16(std::vector<unsigned char>& out, std::size_t v) {
    out.push_back(static_cast<unsigned char>((v >> 8) & 0xff));
    out.push_back(static_cast<unsigned char>(v & 0xff));
}

void put_huffman(std::vector<unsigned char>& out, std::uint8_t id, std::span<const std::uint8_t, 16> counts,
                 std::span<const std::uint8_t> values) {
    out.push_back(id);
    out.insert(out.end(), counts.begin(), counts.end());
    out.insert(out.end(), values.begin(), values.end());
}

} // namespace

std::vector<unsigned char> encode_jpeg_rgba(std::span<const std::byte> rgba, std::uint32_t width,
                                            std::uint32_t height, int quality, std::string_view comment) {
    if (width == 0 || height == 0 || width > 65535 || height > 65535 ||
        rgba.size() < std::size_t{width} * height * 4)
        return {};
    quality = std::clamp(quality, 1, 100);
    const auto luma_quant = scaled(kLumaQuant, quality);
    const auto chroma_quant = scaled(kChromaQuant, quality);
    static const CodeTable dc_luma = make_codes(kDcLumaBits, kDcValues);
    static const CodeTable dc_chroma = make_codes(kDcChromaBits, kDcValues);
    static const CodeTable ac_luma = make_codes(kAcLumaBits, kAcLumaValues);
    static const CodeTable ac_chroma = make_codes(kAcChromaBits, kAcChromaValues);

    std::vector<unsigned char> out{0xff, 0xd8}; // SOI
    // APP0: JFIF 1.1, no density, no thumbnail.
    out.insert(out.end(), {0xff, 0xe0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00,
                           0x01, 0x00, 0x00});
    if (!comment.empty()) {
        comment = comment.substr(0, 65533);
        out.insert(out.end(), {0xff, 0xfe});
        put16(out, 2 + comment.size());
        out.insert(out.end(), comment.begin(), comment.end());
    }
    // DQT: tables 0 (luma) and 1 (chroma), 8-bit, in zig-zag order.
    out.insert(out.end(), {0xff, 0xdb});
    put16(out, 2 + 2 * 65);
    for (std::uint8_t id = 0; id < 2; ++id) {
        out.push_back(id);
        const auto& q = id ? chroma_quant : luma_quant;
        for (std::size_t k = 0; k < 64; ++k) out.push_back(q[kZigzag[k]]);
    }
    // SOF0: 8-bit samples, three components: Y sampled 2x2 against Cb and Cr's 1x1.
    out.insert(out.end(), {0xff, 0xc0});
    put16(out, 17);
    out.push_back(8);
    put16(out, height);
    put16(out, width);
    out.insert(out.end(), {3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1});
    // DHT: DC and AC tables 0 (luma) and 1 (chroma).
    out.insert(out.end(), {0xff, 0xc4});
    put16(out, 2 + 4 * 17 + kDcValues.size() * 2 + kAcLumaValues.size() + kAcChromaValues.size());
    put_huffman(out, 0x00, kDcLumaBits, kDcValues);
    put_huffman(out, 0x10, kAcLumaBits, kAcLumaValues);
    put_huffman(out, 0x01, kDcChromaBits, kDcValues);
    put_huffman(out, 0x11, kAcChromaBits, kAcChromaValues);
    // SOS: the three components, the whole spectrum.
    out.insert(out.end(), {0xff, 0xda});
    put16(out, 12);
    out.insert(out.end(), {3, 1, 0x00, 2, 0x11, 3, 0x11, 0, 63, 0});

    // A pixel's Y, Cb and Cr (T.81's JFIF conversion), the edge's pixels standing in past the image.
    auto sample = [&](std::uint32_t x, std::uint32_t y, std::array<float, 3>& ycc) {
        x = std::min(x, width - 1);
        y = std::min(y, height - 1);
        const std::size_t at = (std::size_t{y} * width + x) * 4;
        const float r = static_cast<float>(std::to_integer<int>(rgba[at]));
        const float g = static_cast<float>(std::to_integer<int>(rgba[at + 1]));
        const float b = static_cast<float>(std::to_integer<int>(rgba[at + 2]));
        ycc[0] = 0.299f * r + 0.587f * g + 0.114f * b;
        ycc[1] = -0.168736f * r - 0.331264f * g + 0.5f * b + 128.0f;
        ycc[2] = 0.5f * r - 0.418688f * g - 0.081312f * b + 128.0f;
    };
    BitWriter w(out);
    int dc_y = 0, dc_cb = 0, dc_cr = 0;
    std::array<float, 64> block{};
    std::array<int, 64> coefficients{};
    std::array<std::array<float, 3>, 256> mcu{}; // 16 x 16 pixels' YCbCr
    for (std::uint32_t my = 0; my < height; my += 16)
        for (std::uint32_t mx = 0; mx < width; mx += 16) {
            for (std::uint32_t y = 0; y < 16; ++y)
                for (std::uint32_t x = 0; x < 16; ++x) sample(mx + x, my + y, mcu[y * 16 + x]);
            for (std::uint32_t by = 0; by < 2; ++by)
                for (std::uint32_t bx = 0; bx < 2; ++bx) {
                    for (std::uint32_t y = 0; y < 8; ++y)
                        for (std::uint32_t x = 0; x < 8; ++x)
                            block[y * 8 + x] = mcu[(by * 8 + y) * 16 + bx * 8 + x][0] - 128.0f;
                    transform(block, luma_quant, coefficients);
                    encode_block(w, coefficients, dc_y, dc_luma, ac_luma);
                }
            for (std::size_t c = 1; c <= 2; ++c) {
                // Each chroma sample the average of its 2 x 2 pixels.
                for (std::uint32_t y = 0; y < 8; ++y)
                    for (std::uint32_t x = 0; x < 8; ++x) {
                        const std::uint32_t at = (y * 2) * 16 + x * 2;
                        block[y * 8 + x] =
                            (mcu[at][c] + mcu[at + 1][c] + mcu[at + 16][c] + mcu[at + 17][c]) * 0.25f - 128.0f;
                    }
                transform(block, chroma_quant, coefficients);
                encode_block(w, coefficients, c == 1 ? dc_cb : dc_cr, dc_chroma, ac_chroma);
            }
        }
    w.flush();
    out.insert(out.end(), {0xff, 0xd9}); // EOI
    return out;
}

bool write_jpeg_rgba(const std::filesystem::path& path, std::span<const std::byte> rgba, std::uint32_t width,
                     std::uint32_t height, int quality, std::string_view comment) {
    const auto jpeg = encode_jpeg_rgba(rgba, width, height, quality, comment);
    if (jpeg.empty()) return false;
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
    out.close();
    return !out.fail();
}

} // namespace hailstone
