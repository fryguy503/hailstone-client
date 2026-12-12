// The boolean encoder follows RFC 6386 section 7.3's, and the inverse transforms are sections 14.3 and 14.4's exactly
// (as the format requires); with the tables (core/vp8_tables.inc), those parts are Copyright (c) 2010, 2011, Google
// Inc. All rights reserved, under the BSD 3-clause licence (its text in THIRD_PARTY.md).

#include "core/vp8_encode.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace hailstone {

namespace {

#include "core/vp8_tables.inc"

// The token tree (RFC 6386 section 13.2): leaves are minus their token, DCT_0 being 0; a node's probability is
// probs[index / 2].
enum Token : int { kDct0, kDct1, kDct2, kDct3, kDct4, kCat1, kCat2, kCat3, kCat4, kCat5, kCat6, kEob };
constexpr std::array<int, 22> kCoeffTree = {-kEob, 2,      -kDct0, 4,      -kDct1, 6,      8,      12,
                                            -kDct2, 10,    -kDct3, -kDct4, 14,     16,     -kCat1, -kCat2,
                                            18,     20,     -kCat3, -kCat4, -kCat5, -kCat6};
// Section 11.2's key frame luma tree and section 11.4's chroma tree, by the same rule.
constexpr int kDcPred = 0, kVPred = 1, kHPred = 2, kTmPred = 3, kBPred = 4;
constexpr std::array<int, 8> kKfYModeTree = {-kBPred, 2, 4, 6, -kDcPred, -kVPred, -kHPred, -kTmPred};
constexpr std::array<int, 6> kUvModeTree = {-kDcPred, 2, -kVPred, 4, -kHPred, -kTmPred};
// The tokens' value ranges: categories 1 to 6 start here, with these extra-bit probabilities (MSB first).
constexpr std::array<int, 6> kCatBase = {5, 7, 11, 19, 35, 67};
constexpr std::array<const std::uint8_t*, 6> kCatProbs = {kPcat1, kPcat2, kPcat3, kPcat4, kPcat5, kPcat6};
// The largest magnitude a token codes (dct_cat6: 67 + 2^11 - 1, kept within the format's stated 2048).
constexpr int kMaxCoeff = 2048;
// Block types (section 13.3): Y after Y2, Y2, chroma.
constexpr int kTypeY = 0, kTypeY2 = 1, kTypeUv = 2;

// Section 7.3's boolean entropy encoder.
class BoolEncoder {
public:
    void put(int prob, bool bit) {
        const std::uint32_t split = 1 + (((range_ - 1) * static_cast<std::uint32_t>(prob)) >> 8);
        if (bit) {
            bottom_ += split;
            range_ -= split;
        } else {
            range_ = split;
        }
        while (range_ < 128) {
            range_ <<= 1;
            if (bottom_ & (1u << 31)) carry();
            bottom_ <<= 1;
            if (!--bit_count_) {
                out_.push_back(static_cast<unsigned char>(bottom_ >> 24));
                bottom_ &= (1u << 24) - 1;
                bit_count_ = 8;
            }
        }
    }
    void literal(std::uint32_t value, int bits) {
        while (bits-- > 0) put(128, (value >> bits) & 1u);
    }
    // A tree-coded value, from node `start` (2 skips the token tree's end-of-block branch).
    template <std::size_t N> void tree(const std::array<int, N>& t, const std::uint8_t* probs, int value, int start = 0) {
        // The path to the leaf, found by search (the trees are small).
        std::array<std::pair<int, bool>, 16> path{};
        int depth = 0;
        auto find = [&](auto&& self, int node) -> bool {
            for (int branch = 0; branch < 2; ++branch) {
                path[static_cast<std::size_t>(depth)] = {node, branch == 1};
                const int next = t[static_cast<std::size_t>(node + branch)];
                ++depth;
                if (next <= 0 ? -next == value : self(self, next)) return true;
                --depth;
            }
            return false;
        };
        find(find, start);
        for (int i = 0; i < depth; ++i)
            put(probs[path[static_cast<std::size_t>(i)].first >> 1], path[static_cast<std::size_t>(i)].second);
    }
    std::vector<unsigned char> finish() {
        int c = bit_count_;
        std::uint32_t v = bottom_;
        if (v & (1u << (32 - c))) carry();
        v <<= c & 7;
        c >>= 3;
        while (--c >= 0) v <<= 8;
        for (c = 0; c < 4; ++c) {
            out_.push_back(static_cast<unsigned char>(v >> 24));
            v <<= 8;
        }
        return std::move(out_);
    }

private:
    void carry() {
        for (std::size_t i = out_.size(); i-- > 0;) {
            if (out_[i] == 255) {
                out_[i] = 0;
                continue;
            }
            ++out_[i];
            return;
        }
    }
    std::vector<unsigned char> out_;
    std::uint32_t range_ = 255, bottom_ = 0;
    int bit_count_ = 24;
};

// Section 14.3's inverse WHT and 14.4's inverse DCT, exactly (16-bit stores as the decoder's).
void inverse_wht(const std::int16_t* in, std::int16_t* out) {
    std::int16_t tmp[16];
    for (int i = 0; i < 4; ++i) {
        const int a1 = in[i] + in[12 + i], b1 = in[4 + i] + in[8 + i];
        const int c1 = in[4 + i] - in[8 + i], d1 = in[i] - in[12 + i];
        tmp[i] = static_cast<std::int16_t>(a1 + b1);
        tmp[4 + i] = static_cast<std::int16_t>(c1 + d1);
        tmp[8 + i] = static_cast<std::int16_t>(a1 - b1);
        tmp[12 + i] = static_cast<std::int16_t>(d1 - c1);
    }
    for (int i = 0; i < 4; ++i) {
        const std::int16_t* ip = tmp + 4 * i;
        const int a1 = ip[0] + ip[3], b1 = ip[1] + ip[2], c1 = ip[1] - ip[2], d1 = ip[0] - ip[3];
        out[4 * i + 0] = static_cast<std::int16_t>((a1 + b1 + 3) >> 3);
        out[4 * i + 1] = static_cast<std::int16_t>((c1 + d1 + 3) >> 3);
        out[4 * i + 2] = static_cast<std::int16_t>((a1 - b1 + 3) >> 3);
        out[4 * i + 3] = static_cast<std::int16_t>((d1 - c1 + 3) >> 3);
    }
}

void inverse_dct(const std::int16_t* in, std::int16_t* out) {
    constexpr int kCos = 20091, kSin = 35468;
    std::int16_t tmp[16];
    for (int i = 0; i < 4; ++i) {
        const int a1 = in[i] + in[8 + i], b1 = in[i] - in[8 + i];
        int t1 = (in[4 + i] * kSin) >> 16;
        int t2 = in[12 + i] + ((in[12 + i] * kCos) >> 16);
        const int c1 = t1 - t2;
        t1 = in[4 + i] + ((in[4 + i] * kCos) >> 16);
        t2 = (in[12 + i] * kSin) >> 16;
        const int d1 = t1 + t2;
        tmp[i] = static_cast<std::int16_t>(a1 + d1);
        tmp[12 + i] = static_cast<std::int16_t>(a1 - d1);
        tmp[4 + i] = static_cast<std::int16_t>(b1 + c1);
        tmp[8 + i] = static_cast<std::int16_t>(b1 - c1);
    }
    for (int i = 0; i < 4; ++i) {
        const std::int16_t* ip = tmp + 4 * i;
        const int a1 = ip[0] + ip[2], b1 = ip[0] - ip[2];
        int t1 = (ip[1] * kSin) >> 16;
        int t2 = ip[3] + ((ip[3] * kCos) >> 16);
        const int c1 = t1 - t2;
        t1 = ip[1] + ((ip[1] * kCos) >> 16);
        t2 = (ip[3] * kSin) >> 16;
        const int d1 = t1 + t2;
        out[4 * i + 0] = static_cast<std::int16_t>((a1 + d1 + 4) >> 3);
        out[4 * i + 3] = static_cast<std::int16_t>((a1 - d1 + 4) >> 3);
        out[4 * i + 1] = static_cast<std::int16_t>((b1 + c1 + 4) >> 3);
        out[4 * i + 2] = static_cast<std::int16_t>((b1 - c1 + 4) >> 3);
    }
}

// A forward transform for an inverse one: the inverse's matrix (each coefficient's basis, measured at a large scale so
// its rounding is negligible) inverted. Any forward transform will do for the format (only the inverse is fixed); this
// one is the inverse's own, so a residue comes back as nearly as the quantizer allows.
struct Forward {
    std::array<double, 256> m{}; // coefficient k = sum over pixels p of m[k * 16 + p] * residue[p]
    explicit Forward(void (*inverse)(const std::int16_t*, std::int16_t*)) {
        constexpr double kScale = 4096.0;
        std::array<double, 256> basis{}; // pixel p = sum over k of basis[p * 16 + k] * coefficient[k]
        for (int k = 0; k < 16; ++k) {
            std::int16_t in[16] = {}, out[16];
            in[k] = static_cast<std::int16_t>(kScale);
            inverse(in, out);
            for (int p = 0; p < 16; ++p) basis[static_cast<std::size_t>(p * 16 + k)] = out[p] / kScale;
        }
        // Gauss-Jordan with partial pivoting.
        std::array<double, 512> a{};
        for (int r = 0; r < 16; ++r)
            for (int c = 0; c < 16; ++c) {
                a[static_cast<std::size_t>(r * 32 + c)] = basis[static_cast<std::size_t>(r * 16 + c)];
                a[static_cast<std::size_t>(r * 32 + 16 + c)] = r == c ? 1.0 : 0.0;
            }
        for (int col = 0; col < 16; ++col) {
            int pivot = col;
            for (int r = col + 1; r < 16; ++r)
                if (std::abs(a[static_cast<std::size_t>(r * 32 + col)]) >
                    std::abs(a[static_cast<std::size_t>(pivot * 32 + col)]))
                    pivot = r;
            for (int c = 0; c < 32; ++c)
                std::swap(a[static_cast<std::size_t>(col * 32 + c)], a[static_cast<std::size_t>(pivot * 32 + c)]);
            const double d = a[static_cast<std::size_t>(col * 32 + col)];
            for (int c = 0; c < 32; ++c) a[static_cast<std::size_t>(col * 32 + c)] /= d;
            for (int r = 0; r < 16; ++r) {
                if (r == col) continue;
                const double f = a[static_cast<std::size_t>(r * 32 + col)];
                for (int c = 0; c < 32; ++c)
                    a[static_cast<std::size_t>(r * 32 + c)] -= f * a[static_cast<std::size_t>(col * 32 + c)];
            }
        }
        for (int r = 0; r < 16; ++r)
            for (int c = 0; c < 16; ++c)
                m[static_cast<std::size_t>(r * 16 + c)] = a[static_cast<std::size_t>(r * 32 + 16 + c)];
    }
    void apply(const int* residue, int* out) const {
        for (int k = 0; k < 16; ++k) {
            double s = 0.0;
            for (int p = 0; p < 16; ++p) s += m[static_cast<std::size_t>(k * 16 + p)] * residue[p];
            out[k] = static_cast<int>(std::lround(s));
        }
    }
};

const Forward& forward_dct() {
    static const Forward f(inverse_dct);
    return f;
}
const Forward& forward_wht() {
    static const Forward f(inverse_wht);
    return f;
}

// The dequantization factors (section 14.1, the reference decoder's dequant_init), with no deltas.
struct Factors {
    int y_dc, y_ac, y2_dc, y2_ac, uv_dc, uv_ac;
    explicit Factors(int q) {
        q = std::clamp(q, 0, 127);
        y_dc = kDcQLookup[q];
        y_ac = kAcQLookup[q];
        uv_dc = std::min(132, static_cast<int>(kDcQLookup[q]));
        uv_ac = kAcQLookup[q];
        y2_dc = kDcQLookup[q] * 2;
        y2_ac = std::max(8, kAcQLookup[q] * 155 / 100);
    }
};

// A coefficient quantized: rounded to the nearest step for a DC, toward zero by a third of a step for an AC (fewer
// small coefficients for little loss), its magnitude kept so the dequantized value fits the decoder's 16 bits.
int quantize(int v, int step, bool dc) {
    const int limit = std::min(kMaxCoeff, 32767 / step);
    const int q = std::min(limit, (std::abs(v) + (dc ? step / 2 : step / 3)) / step);
    return v < 0 ? -q : q;
}

// The 25 blocks of a macroblock: 16 Y, 4 U, 4 V, and Y2; each 16 quantized coefficients in raster order.
struct MacroblockCoeffs {
    std::array<std::array<int, 16>, 25> q{};
    bool any() const {
        for (const auto& b : q)
            for (const int v : b)
                if (v) return true;
        return false;
    }
};

// One block's tokens (section 13), in zigzag order from `first`, its first token's context `ctx`; whether it had a
// coefficient that is not zero (what its neighbours' contexts count).
bool write_block(BoolEncoder& e, int type, int ctx, const std::array<int, 16>& q, int first) {
    int last = -1;
    for (int c = first; c < 16; ++c)
        if (q[kZigzag[c]]) last = c;
    const auto probs = [&](int c, int context) { return kDefaultCoeffProbs[type][kCoeffBands[c]][context]; };
    if (last < 0) {
        e.tree(kCoeffTree, probs(first, ctx), kEob);
        return false;
    }
    bool after_zero = false;
    for (int c = first; c <= last; ++c) {
        const int v = q[kZigzag[c]];
        const int a = std::abs(v);
        int token = a <= 4 ? a : a <= 6 ? kCat1 : a <= 10 ? kCat2 : a <= 18 ? kCat3 : a <= 34 ? kCat4 : a <= 66 ? kCat5
                                                                                                             : kCat6;
        e.tree(kCoeffTree, probs(c, ctx), token, after_zero ? 2 : 0);
        if (token >= kCat1) {
            const int cat = token - kCat1;
            const std::uint8_t* p = kCatProbs[static_cast<std::size_t>(cat)];
            int bits = 0;
            while (p[bits]) ++bits;
            const int extra = a - kCatBase[static_cast<std::size_t>(cat)];
            for (int b = 0; b < bits; ++b) e.put(p[b], (extra >> (bits - 1 - b)) & 1);
        }
        if (a) e.put(128, v < 0);
        ctx = a == 0 ? 0 : a == 1 ? 1 : 2;
        after_zero = a == 0;
    }
    if (last < 15) e.tree(kCoeffTree, probs(last + 1, ctx), kEob);
    return true;
}

std::uint8_t clamp255(int v) { return static_cast<std::uint8_t>(std::clamp(v, 0, 255)); }

} // namespace

Vp8Encoder::Vp8Encoder(std::uint32_t width, std::uint32_t height, int q_index)
    : width_(std::clamp<std::uint32_t>(width, 1, 16383)), height_(std::clamp<std::uint32_t>(height, 1, 16383)),
      q_index_(std::clamp(q_index, 0, 127)) {
    mb_cols_ = static_cast<int>((width_ + 15) / 16);
    mb_rows_ = static_cast<int>((height_ + 15) / 16);
    for (int p = 0; p < 3; ++p) {
        const int scale = p == 0 ? 16 : 8;
        for (Plane* plane : {&src_[p], &recon_[p]}) {
            plane->width = mb_cols_ * scale;
            plane->height = mb_rows_ * scale;
            plane->pixels.assign(static_cast<std::size_t>(plane->width) * plane->height, 0);
        }
    }
}

void Vp8Encoder::to_yuv(std::span<const std::byte> rgba) {
    // BT.601, studio range (what decoders show a VP8 frame as), the frame's edge repeated out to whole macroblocks;
    // chroma the average of each 2x2.
    Plane& y = src_[0];
    std::vector<int> u_full(static_cast<std::size_t>(y.width) * y.height), v_full(u_full.size());
    for (int py = 0; py < y.height; ++py)
        for (int px = 0; px < y.width; ++px) {
            const std::size_t sx = static_cast<std::size_t>(std::min<int>(px, static_cast<int>(width_) - 1));
            const std::size_t sy = static_cast<std::size_t>(std::min<int>(py, static_cast<int>(height_) - 1));
            const std::byte* s = &rgba[(sy * width_ + sx) * 4];
            const int r = std::to_integer<int>(s[0]), g = std::to_integer<int>(s[1]), b = std::to_integer<int>(s[2]);
            y.at(px, py) = clamp255(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
            u_full[static_cast<std::size_t>(py) * y.width + px] = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
            v_full[static_cast<std::size_t>(py) * y.width + px] = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
        }
    for (int py = 0; py < src_[1].height; ++py)
        for (int px = 0; px < src_[1].width; ++px) {
            int su = 0, sv = 0;
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const std::size_t i = static_cast<std::size_t>(py * 2 + dy) * y.width + px * 2 + dx;
                    su += u_full[i];
                    sv += v_full[i];
                }
            src_[1].at(px, py) = clamp255((su + 2) / 4);
            src_[2].at(px, py) = clamp255((sv + 2) / 4);
        }
}

std::vector<unsigned char> Vp8Encoder::encode(std::span<const std::byte> rgba, bool* key) {
    if (rgba.size() < std::size_t{width_} * height_ * 4) return {};
    to_yuv(rgba);
    const bool key_frame = !have_last_;
    if (key) *key = key_frame;
    const Factors f(q_index_);
    // The last frame, which an inter frame's macroblocks are predicted from (unmoved).
    std::array<Plane, 3> last;
    if (!key_frame)
        for (int p = 0; p < 3; ++p) last[static_cast<std::size_t>(p)] = recon_[p];

    BoolEncoder tokens;
    // The token contexts (section 13.3): per macroblock column, and the row's left; 4 Y, 2 U, 2 V, then Y2.
    std::vector<std::array<std::uint8_t, 9>> above(static_cast<std::size_t>(mb_cols_));
    std::vector<bool> skips;
    skips.reserve(static_cast<std::size_t>(mb_cols_ * mb_rows_));
    for (int my = 0; my < mb_rows_; ++my) {
        std::array<std::uint8_t, 9> left{};
        for (int mx = 0; mx < mb_cols_; ++mx) {
            // The prediction: the last frame here, or (a key frame) DC prediction from what is reconstructed above
            // and to the left (section 12.2: 128 with neither).
            std::array<std::array<int, 256>, 3> pred{};
            for (int p = 0; p < 3; ++p) {
                const int n = p == 0 ? 16 : 8, x0 = mx * n, y0 = my * n;
                auto& out = pred[static_cast<std::size_t>(p)];
                if (!key_frame) {
                    for (int j = 0; j < n; ++j)
                        for (int i = 0; i < n; ++i)
                            out[static_cast<std::size_t>(j * n + i)] = last[static_cast<std::size_t>(p)].at(x0 + i, y0 + j);
                    continue;
                }
                int sum = 0, count = 0;
                if (my > 0)
                    for (int i = 0; i < n; ++i, ++count) sum += recon_[p].at(x0 + i, y0 - 1);
                if (mx > 0)
                    for (int j = 0; j < n; ++j, ++count) sum += recon_[p].at(x0 - 1, y0 + j);
                const int shift = count == 2 * n ? (n == 16 ? 5 : 4) : (n == 16 ? 4 : 3);
                const int dc = count ? (sum + (1 << (shift - 1))) >> shift : 128;
                std::fill(out.begin(), out.begin() + n * n, dc);
            }
            // The residue's coefficients, quantized.
            MacroblockCoeffs mb;
            std::array<int, 16> dcs{};
            for (int b = 0; b < 24; ++b) {
                const int p = b < 16 ? 0 : b < 20 ? 1 : 2;
                const int n = p == 0 ? 16 : 8;
                const int k = b < 16 ? b : (b - 16) % 4;
                const int bx = (k % (n / 4)) * 4, by = (k / (n / 4)) * 4;
                int residue[16], coeffs[16];
                for (int j = 0; j < 4; ++j)
                    for (int i = 0; i < 4; ++i)
                        residue[j * 4 + i] = src_[p].at(mx * n + bx + i, my * n + by + j) -
                                             pred[static_cast<std::size_t>(p)][static_cast<std::size_t>((by + j) * n + bx + i)];
                forward_dct().apply(residue, coeffs);
                auto& q = mb.q[static_cast<std::size_t>(b)];
                for (int c = 0; c < 16; ++c) {
                    if (p == 0 && c == 0) continue; // a Y block's DC goes by Y2
                    q[static_cast<std::size_t>(c)] =
                        quantize(coeffs[c], p == 0 ? f.y_ac : c == 0 ? f.uv_dc : f.uv_ac, c == 0);
                }
                if (p == 0) dcs[static_cast<std::size_t>(b)] = coeffs[0];
            }
            int y2[16];
            forward_wht().apply(dcs.data(), y2);
            for (int c = 0; c < 16; ++c)
                mb.q[24][static_cast<std::size_t>(c)] = quantize(y2[c], c == 0 ? f.y2_dc : f.y2_ac, c == 0);

            // Reconstructed as the decoder does: Y2's inverse WHT gives each Y block its DC.
            std::int16_t y2_dq[16], y2_out[16];
            for (int c = 0; c < 16; ++c)
                y2_dq[c] = static_cast<std::int16_t>(mb.q[24][static_cast<std::size_t>(c)] * (c == 0 ? f.y2_dc : f.y2_ac));
            inverse_wht(y2_dq, y2_out);
            for (int b = 0; b < 24; ++b) {
                const int p = b < 16 ? 0 : b < 20 ? 1 : 2;
                const int n = p == 0 ? 16 : 8;
                const int k = b < 16 ? b : (b - 16) % 4;
                const int bx = (k % (n / 4)) * 4, by = (k / (n / 4)) * 4;
                std::int16_t dq[16], res[16];
                for (int c = 0; c < 16; ++c) {
                    const int q = mb.q[static_cast<std::size_t>(b)][static_cast<std::size_t>(c)];
                    dq[c] = static_cast<std::int16_t>(q * (p == 0 ? f.y_ac : c == 0 ? f.uv_dc : f.uv_ac));
                }
                if (p == 0) dq[0] = y2_out[b];
                inverse_dct(dq, res);
                for (int j = 0; j < 4; ++j)
                    for (int i = 0; i < 4; ++i)
                        recon_[p].at(mx * n + bx + i, my * n + by + j) = clamp255(
                            pred[static_cast<std::size_t>(p)][static_cast<std::size_t>((by + j) * n + bx + i)] +
                            res[j * 4 + i]);
            }

            // Its tokens, or none when every coefficient is zero (the macroblock skipped: its contexts cleared).
            const bool skip = !mb.any();
            skips.push_back(skip);
            auto& a = above[static_cast<std::size_t>(mx)];
            if (skip) {
                a.fill(0);
                left.fill(0);
                continue;
            }
            auto block = [&](int type, int b, std::size_t ctx_left, std::size_t ctx_above, int first) {
                const bool nz = write_block(tokens, type, left[ctx_left] + a[ctx_above],
                                            mb.q[static_cast<std::size_t>(b)], first);
                left[ctx_left] = a[ctx_above] = nz ? 1 : 0;
            };
            block(kTypeY2, 24, 8, 8, 0);
            for (int b = 0; b < 16; ++b)
                block(kTypeY, b, static_cast<std::size_t>(b / 4), static_cast<std::size_t>(b % 4), 1);
            for (int b = 16; b < 24; ++b) {
                const int k = (b - 16) % 4, plane = b < 20 ? 4 : 6;
                block(kTypeUv, b, static_cast<std::size_t>(plane + k / 2), static_cast<std::size_t>(plane + k % 2), 0);
            }
        }
    }

    // The first partition: the frame header, then each macroblock's.
    std::size_t coded = 0;
    for (const bool s : skips) coded += s ? 0 : 1;
    const int prob_skip_false =
        std::clamp(static_cast<int>(std::lround(256.0 * static_cast<double>(coded) / static_cast<double>(skips.size()))),
                   1, 255);
    BoolEncoder h;
    if (key_frame) {
        h.literal(0, 1); // colour space: YUV
        h.literal(0, 1); // clamping required
    }
    h.literal(0, 1); // no segmentation
    h.literal(0, 1); // filter type
    h.literal(0, 6); // loop filter level 0: none
    h.literal(0, 3); // sharpness
    h.literal(0, 1); // no loop filter adjustments
    h.literal(0, 2); // one token partition
    h.literal(static_cast<std::uint32_t>(q_index_), 7);
    for (int i = 0; i < 5; ++i) h.literal(0, 1); // no quantizer deltas
    if (key_frame) {
        h.literal(1, 1); // refresh entropy probabilities
    } else {
        h.literal(0, 1); // golden frame not refreshed
        h.literal(0, 1); // altref not refreshed
        h.literal(0, 2); // nothing copied to golden
        h.literal(0, 2); // nor to altref
        h.literal(0, 1); // sign bias golden
        h.literal(0, 1); // sign bias altref
        h.literal(1, 1); // refresh entropy probabilities
        h.literal(1, 1); // refresh the last frame
    }
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 8; ++j)
            for (int k = 0; k < 3; ++k)
                for (int l = 0; l < 11; ++l) h.put(kCoeffUpdateProbs[i][j][k][l], false); // no token updates
    h.literal(1, 1); // macroblocks may be skipped
    h.literal(static_cast<std::uint32_t>(prob_skip_false), 8);
    constexpr int kProbIntra = 1, kProbLast = 255; // every macroblock inter, from the last frame
    if (!key_frame) {
        h.literal(kProbIntra, 8);
        h.literal(kProbLast, 8);
        h.literal(128, 8); // golden v altref: unused
        h.literal(0, 1);   // no intra mode updates
        h.literal(0, 1);
        for (int i = 0; i < 2; ++i)
            for (int j = 0; j < 19; ++j) h.put(kMvUpdateProbs[i][j], false); // no motion vector updates
    }
    std::size_t at = 0;
    for (int my = 0; my < mb_rows_; ++my)
        for (int mx = 0; mx < mb_cols_; ++mx) {
            h.put(prob_skip_false, skips[at++]);
            if (key_frame) {
                h.tree(kKfYModeTree, kKfYModeProbs, kDcPred);
                h.tree(kUvModeTree, kKfUvModeProbs, kDcPred);
                continue;
            }
            h.put(kProbIntra, true);  // inter
            h.put(kProbLast, false); // from the last frame
            // ZEROMV, its probability by how many neighbours (above 2, left 2, above-left 1) are inter with no motion
            // (section 16.3); every macroblock of an inter frame is, those outside the frame count as intra.
            const int count = (my > 0 ? 2 : 0) + (mx > 0 ? 2 : 0) + (my > 0 && mx > 0 ? 1 : 0);
            h.put(kModeContexts[count][0], false);
        }

    const std::vector<unsigned char> first = h.finish();
    const std::vector<unsigned char> second = tokens.finish();
    std::vector<unsigned char> out;
    out.reserve(10 + first.size() + second.size());
    // The frame tag (section 9.1): frame type (0 key), version 0, shown, the first partition's size.
    const std::uint32_t tag = (key_frame ? 0u : 1u) | (1u << 4) | (static_cast<std::uint32_t>(first.size()) << 5);
    out.push_back(static_cast<unsigned char>(tag & 0xff));
    out.push_back(static_cast<unsigned char>((tag >> 8) & 0xff));
    out.push_back(static_cast<unsigned char>((tag >> 16) & 0xff));
    if (key_frame) {
        out.insert(out.end(), {0x9d, 0x01, 0x2a});
        out.push_back(static_cast<unsigned char>(width_ & 0xff));
        out.push_back(static_cast<unsigned char>((width_ >> 8) & 0x3f));
        out.push_back(static_cast<unsigned char>(height_ & 0xff));
        out.push_back(static_cast<unsigned char>((height_ >> 8) & 0x3f));
    }
    out.insert(out.end(), first.begin(), first.end());
    out.insert(out.end(), second.begin(), second.end());
    have_last_ = true;
    return out;
}

} // namespace hailstone
