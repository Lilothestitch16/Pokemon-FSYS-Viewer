#include "gxtexture.h"

#include <algorithm>
#include <cmath>

namespace fv::gx {

const char* texFmtName(int f) {
    switch (f) {
        case I4: return "I4"; case I8: return "I8"; case IA4: return "IA4"; case IA8: return "IA8";
        case RGB565: return "RGB565"; case RGB5A3: return "RGB5A3"; case RGBA8: return "RGBA8";
        case C4: return "C4"; case C8: return "C8"; case C14X2: return "C14X2"; case CMPR: return "CMPR";
        default: return "?";
    }
}
const char* tlutFmtName(int f) {
    switch (f) { case TL_IA8: return "IA8"; case TL_RGB565: return "RGB565"; case TL_RGB5A3: return "RGB5A3"; }
    return "?";
}
bool isPaletted(int f) { return f == C4 || f == C8 || f == C14X2; }
bool isKnownFormat(int f) {
    switch (f) { case I4: case I8: case IA4: case IA8: case RGB565: case RGB5A3: case RGBA8:
        case C4: case C8: case C14X2: case CMPR: return true; }
    return false;
}
int paletteEntries(int f) { return f == C4 ? 16 : f == C8 ? 256 : f == C14X2 ? 16384 : 0; }

static void blockDims(int f, int& bw, int& bh, int& bytes) {
    switch (f) {
        case I4: case C4: case CMPR: bw = 8; bh = 8; bytes = 32; break;
        case I8: case IA4: case C8: bw = 8; bh = 4; bytes = 32; break;
        case IA8: case RGB565: case RGB5A3: case C14X2: bw = 4; bh = 4; bytes = 32; break;
        case RGBA8: bw = 4; bh = 4; bytes = 64; break;
        default: bw = 4; bh = 4; bytes = 32; break;
    }
}

size_t imageSize(int f, int w, int h) {
    int bw, bh, bytes;
    blockDims(f, bw, bh, bytes);
    size_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
    return bx * by * bytes;
}

static inline uint8_t ex5(int v) { return uint8_t((v << 3) | (v >> 2)); }
static inline uint8_t ex6(int v) { return uint8_t((v << 2) | (v >> 4)); }
static inline uint8_t ex4(int v) { return uint8_t((v << 4) | v); }
static inline uint8_t ex3(int v) { return uint8_t((v << 5) | (v << 2) | (v >> 1)); }

static void rgb565(uint16_t c, uint8_t* o) {
    o[0] = ex5(c >> 11); o[1] = ex6((c >> 5) & 0x3F); o[2] = ex5(c & 0x1F); o[3] = 255;
}
static void rgb5a3(uint16_t c, uint8_t* o) {
    if (c & 0x8000) {
        o[0] = ex5((c >> 10) & 0x1F); o[1] = ex5((c >> 5) & 0x1F); o[2] = ex5(c & 0x1F); o[3] = 255;
    } else {
        o[0] = ex4((c >> 8) & 0xF); o[1] = ex4((c >> 4) & 0xF); o[2] = ex4(c & 0xF); o[3] = ex3((c >> 12) & 7);
    }
}
static void ia8(uint16_t c, uint8_t* o) {
    o[0] = o[1] = o[2] = uint8_t(c & 0xFF); o[3] = uint8_t(c >> 8);
}

std::vector<uint8_t> decodePalette(const uint8_t* pal, size_t count, int palFmt) {
    std::vector<uint8_t> out(count * 4, 0);
    for (size_t i = 0; i < count; ++i) {
        uint16_t c = uint16_t(pal[i * 2] << 8 | pal[i * 2 + 1]);
        if (palFmt == TL_IA8) ia8(c, &out[i * 4]);
        else if (palFmt == TL_RGB565) rgb565(c, &out[i * 4]);
        else rgb5a3(c, &out[i * 4]);
    }
    return out;
}

std::vector<uint8_t> decode(int f, const uint8_t* src, size_t srcLen, int w, int h,
                            const uint8_t* pal, size_t palLen, int palFmt) {
    std::vector<uint8_t> out(size_t(w) * h * 4, 0);
    if (w <= 0 || h <= 0) return out;
    int bw, bh, bytes;
    blockDims(f, bw, bh, bytes);
    std::vector<uint8_t> palette;
    if (isPaletted(f) && pal) palette = decodePalette(pal, palLen / 2, palFmt);
    auto put = [&](int x, int y, const uint8_t* c) {
        if (x < w && y < h) std::memcpy(&out[(size_t(y) * w + x) * 4], c, 4);
    };
    auto palColor = [&](size_t idx, uint8_t* c) {
        if (idx * 4 + 3 < palette.size()) std::memcpy(c, &palette[idx * 4], 4);
        else { c[0] = c[1] = c[2] = uint8_t(idx * 17); c[3] = 255; }
    };
    size_t o = 0;
    for (int by = 0; by < h; by += bh) {
        for (int bx = 0; bx < w; bx += bw) {
            if (o + bytes > srcLen) return out;
            const uint8_t* b = src + o;
            uint8_t c[4];
            switch (f) {
                case I4:
                    for (int y = 0; y < 8; ++y)
                        for (int x = 0; x < 8; ++x) {
                            int v = b[y * 4 + x / 2];
                            v = (x & 1) ? (v & 0xF) : (v >> 4);
                            c[0] = c[1] = c[2] = c[3] = ex4(v);
                            put(bx + x, by + y, c);
                        }
                    break;
                case I8:
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 8; ++x) {
                            c[0] = c[1] = c[2] = c[3] = b[y * 8 + x];
                            put(bx + x, by + y, c);
                        }
                    break;
                case IA4:
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 8; ++x) {
                            int v = b[y * 8 + x];
                            c[0] = c[1] = c[2] = ex4(v & 0xF);
                            c[3] = ex4(v >> 4);
                            put(bx + x, by + y, c);
                        }
                    break;
                case IA8:
                case RGB565:
                case RGB5A3:
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 4; ++x) {
                            uint16_t v = uint16_t(b[(y * 4 + x) * 2] << 8 | b[(y * 4 + x) * 2 + 1]);
                            if (f == IA8) ia8(v, c);
                            else if (f == RGB565) rgb565(v, c);
                            else rgb5a3(v, c);
                            put(bx + x, by + y, c);
                        }
                    break;
                case RGBA8:
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 4; ++x) {
                            int i = y * 4 + x;
                            c[3] = b[i * 2]; c[0] = b[i * 2 + 1];
                            c[1] = b[32 + i * 2]; c[2] = b[32 + i * 2 + 1];
                            put(bx + x, by + y, c);
                        }
                    break;
                case C4:
                    for (int y = 0; y < 8; ++y)
                        for (int x = 0; x < 8; ++x) {
                            int v = b[y * 4 + x / 2];
                            v = (x & 1) ? (v & 0xF) : (v >> 4);
                            palColor(v, c);
                            put(bx + x, by + y, c);
                        }
                    break;
                case C8:
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 8; ++x) {
                            palColor(b[y * 8 + x], c);
                            put(bx + x, by + y, c);
                        }
                    break;
                case C14X2:
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 4; ++x) {
                            int v = (b[(y * 4 + x) * 2] << 8 | b[(y * 4 + x) * 2 + 1]) & 0x3FFF;
                            palColor(v, c);
                            put(bx + x, by + y, c);
                        }
                    break;
                case CMPR:
                    for (int sb = 0; sb < 4; ++sb) {
                        const uint8_t* s = b + sb * 8;
                        uint16_t c0 = uint16_t(s[0] << 8 | s[1]), c1 = uint16_t(s[2] << 8 | s[3]);
                        uint8_t pal4[4][4];
                        rgb565(c0, pal4[0]);
                        rgb565(c1, pal4[1]);
                        if (c0 > c1) {
                            for (int k = 0; k < 3; ++k) {
                                pal4[2][k] = uint8_t((2 * pal4[0][k] + pal4[1][k]) / 3);
                                pal4[3][k] = uint8_t((pal4[0][k] + 2 * pal4[1][k]) / 3);
                            }
                            pal4[2][3] = pal4[3][3] = 255;
                        } else {
                            for (int k = 0; k < 3; ++k) pal4[2][k] = uint8_t((pal4[0][k] + pal4[1][k]) / 2);
                            pal4[2][3] = 255;
                            pal4[3][0] = pal4[3][1] = pal4[3][2] = 0;
                            pal4[3][3] = 0;
                        }
                        int ox = (sb & 1) * 4, oy = (sb >> 1) * 4;
                        for (int y = 0; y < 4; ++y)
                            for (int x = 0; x < 4; ++x) {
                                int idx = (s[4 + y] >> (6 - x * 2)) & 3;
                                put(bx + ox + x, by + oy + y, pal4[idx]);
                            }
                    }
                    break;
                default:
                    return out;
            }
            o += bytes;
        }
    }
    return out;
}

// ---------------------------------------------------------------- encoding
static inline uint16_t to565(const uint8_t* c) {
    return uint16_t((c[0] >> 3) << 11 | (c[1] >> 2) << 5 | (c[2] >> 3));
}
static inline uint16_t to5a3(const uint8_t* c) {
    if (c[3] >= 0xE0)
        return uint16_t(0x8000 | (c[0] >> 3) << 10 | (c[1] >> 3) << 5 | (c[2] >> 3));
    return uint16_t((c[3] >> 5) << 12 | (c[0] >> 4) << 8 | (c[1] >> 4) << 4 | (c[2] >> 4));
}
static inline uint8_t lum(const uint8_t* c) { return uint8_t((c[0] * 77 + c[1] * 150 + c[2] * 29) >> 8); }

static void encodeCmprSub(const uint8_t px[16][4], uint8_t* dst) {
    bool hasAlpha = false;
    int mn[3] = {255, 255, 255}, mx[3] = {0, 0, 0};
    for (int i = 0; i < 16; ++i) {
        if (px[i][3] < 128) { hasAlpha = true; continue; }
        for (int k = 0; k < 3; ++k) { mn[k] = std::min<int>(mn[k], px[i][k]); mx[k] = std::max<int>(mx[k], px[i][k]); }
    }
    if (mn[0] > mx[0]) { mn[0] = mn[1] = mn[2] = mx[0] = mx[1] = mx[2] = 0; }
    // Principal-axis endpoints approximated by the bounding box diagonal with
    // sign fix-up along the dominant covariance direction.
    double mean[3] = {0, 0, 0};
    int n = 0;
    for (int i = 0; i < 16; ++i) if (px[i][3] >= 128) { for (int k = 0; k < 3; ++k) mean[k] += px[i][k]; ++n; }
    if (n) for (double& m : mean) m /= n;
    double cov[3] = {0, 0, 0};  // rg, rb, gb
    for (int i = 0; i < 16; ++i) if (px[i][3] >= 128) {
        double d[3] = {px[i][0] - mean[0], px[i][1] - mean[1], px[i][2] - mean[2]};
        cov[0] += d[0] * d[1]; cov[1] += d[0] * d[2]; cov[2] += d[1] * d[2];
    }
    uint8_t e0[4] = {uint8_t(mx[0]), uint8_t(mx[1]), uint8_t(mx[2]), 255};
    uint8_t e1[4] = {uint8_t(mn[0]), uint8_t(mn[1]), uint8_t(mn[2]), 255};
    if (cov[0] < 0) std::swap(e0[1], e1[1]);
    if (cov[1] < 0) std::swap(e0[2], e1[2]);
    uint16_t c0 = to565(e0), c1 = to565(e1);
    if (hasAlpha) { if (c0 > c1) std::swap(c0, c1); }
    else {
        if (c0 < c1) std::swap(c0, c1);
        if (c0 == c1) { if (c0 > 0) c1 = c0 - 1; else c0 = 1; }
    }
    uint8_t pal[4][4];
    rgb565(c0, pal[0]);
    rgb565(c1, pal[1]);
    int ncol;
    if (c0 > c1) {
        for (int k = 0; k < 3; ++k) {
            pal[2][k] = uint8_t((2 * pal[0][k] + pal[1][k]) / 3);
            pal[3][k] = uint8_t((pal[0][k] + 2 * pal[1][k]) / 3);
        }
        ncol = 4;
    } else {
        for (int k = 0; k < 3; ++k) pal[2][k] = uint8_t((pal[0][k] + pal[1][k]) / 2);
        ncol = 3;
    }
    dst[0] = uint8_t(c0 >> 8); dst[1] = uint8_t(c0);
    dst[2] = uint8_t(c1 >> 8); dst[3] = uint8_t(c1);
    for (int y = 0; y < 4; ++y) {
        uint8_t row = 0;
        for (int x = 0; x < 4; ++x) {
            const uint8_t* p = px[y * 4 + x];
            int best = 0;
            if (ncol == 3 && p[3] < 128) best = 3;
            else {
                int bd = INT32_MAX;
                for (int k = 0; k < ncol; ++k) {
                    int d = 0;
                    for (int j = 0; j < 3; ++j) { int t = p[j] - pal[k][j]; d += t * t; }
                    if (d < bd) { bd = d; best = k; }
                }
            }
            row |= uint8_t(best << (6 - x * 2));
        }
        dst[4 + y] = row;
    }
}

Bytes encode(int f, const std::vector<uint8_t>& rgba, int w, int h, const std::vector<uint8_t>* palRGBA) {
    int bw, bh, bytes;
    blockDims(f, bw, bh, bytes);
    Bytes out(imageSize(f, w, h), 0);
    auto at = [&](int x, int y, uint8_t* c) {
        x = std::min(x, w - 1); y = std::min(y, h - 1);
        std::memcpy(c, &rgba[(size_t(y) * w + x) * 4], 4);
    };
    auto nearest = [&](const uint8_t* c) -> int {
        if (!palRGBA || palRGBA->empty()) return lum(c) >> 4;
        size_t n = palRGBA->size() / 4;
        int best = 0, bd = INT32_MAX;
        for (size_t i = 0; i < n; ++i) {
            const uint8_t* p = &(*palRGBA)[i * 4];
            int d = 0;
            for (int k = 0; k < 4; ++k) { int t = int(c[k]) - p[k]; d += t * t; }
            if (d < bd) { bd = d; best = int(i); }
        }
        return best;
    };
    size_t o = 0;
    uint8_t c[4];
    for (int by = 0; by < h; by += bh)
        for (int bx = 0; bx < w; bx += bw) {
            uint8_t* b = &out[o];
            switch (f) {
                case I4: case C4:
                    for (int y = 0; y < 8; ++y)
                        for (int x = 0; x < 8; ++x) {
                            at(bx + x, by + y, c);
                            int v = f == I4 ? lum(c) >> 4 : nearest(c) & 0xF;
                            b[y * 4 + x / 2] |= uint8_t((x & 1) ? v : v << 4);
                        }
                    break;
                case I8: case C8: case IA4:
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 8; ++x) {
                            at(bx + x, by + y, c);
                            uint8_t v = f == I8 ? lum(c) : f == C8 ? uint8_t(nearest(c)) : uint8_t((c[3] >> 4) << 4 | (lum(c) >> 4));
                            b[y * 8 + x] = v;
                        }
                    break;
                case IA8: case RGB565: case RGB5A3: case C14X2:
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 4; ++x) {
                            at(bx + x, by + y, c);
                            uint16_t v = f == IA8 ? uint16_t(c[3] << 8 | lum(c)) : f == RGB565 ? to565(c)
                                       : f == RGB5A3 ? to5a3(c) : uint16_t(nearest(c) & 0x3FFF);
                            b[(y * 4 + x) * 2] = uint8_t(v >> 8);
                            b[(y * 4 + x) * 2 + 1] = uint8_t(v);
                        }
                    break;
                case RGBA8:
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 4; ++x) {
                            at(bx + x, by + y, c);
                            int i = y * 4 + x;
                            b[i * 2] = c[3]; b[i * 2 + 1] = c[0];
                            b[32 + i * 2] = c[1]; b[32 + i * 2 + 1] = c[2];
                        }
                    break;
                case CMPR:
                    for (int sb = 0; sb < 4; ++sb) {
                        uint8_t px[16][4];
                        int ox = (sb & 1) * 4, oy = (sb >> 1) * 4;
                        for (int y = 0; y < 4; ++y)
                            for (int x = 0; x < 4; ++x) at(bx + ox + x, by + oy + y, px[y * 4 + x]);
                        encodeCmprSub(px, b + sb * 8);
                    }
                    break;
                default: break;
            }
            o += bytes;
        }
    return out;
}

std::vector<uint8_t> buildPalette(const std::vector<uint8_t>& rgba, int count) {
    struct Box { std::vector<uint32_t> px; };
    std::vector<uint32_t> all;
    all.reserve(rgba.size() / 4);
    for (size_t i = 0; i + 3 < rgba.size(); i += 4)
        all.push_back(uint32_t(rgba[i]) | uint32_t(rgba[i + 1]) << 8 | uint32_t(rgba[i + 2]) << 16 | uint32_t(rgba[i + 3]) << 24);
    std::vector<Box> boxes(1);
    boxes[0].px = std::move(all);
    auto ch = [](uint32_t p, int c) { return int((p >> (8 * c)) & 0xFF); };
    while (int(boxes.size()) < count) {
        int best = -1, bestCh = 0, bestRange = 0;
        for (size_t b = 0; b < boxes.size(); ++b) {
            if (boxes[b].px.size() < 2) continue;
            for (int c = 0; c < 4; ++c) {
                int mn = 255, mx = 0;
                for (uint32_t p : boxes[b].px) { mn = std::min(mn, ch(p, c)); mx = std::max(mx, ch(p, c)); }
                if (mx - mn > bestRange) { bestRange = mx - mn; best = int(b); bestCh = c; }
            }
        }
        if (best < 0) break;
        auto& v = boxes[best].px;
        std::sort(v.begin(), v.end(), [&](uint32_t a, uint32_t b) { return ch(a, bestCh) < ch(b, bestCh); });
        Box nb;
        nb.px.assign(v.begin() + v.size() / 2, v.end());
        v.resize(v.size() / 2);
        boxes.push_back(std::move(nb));
    }
    std::vector<uint8_t> pal(size_t(count) * 4, 0);
    for (size_t b = 0; b < boxes.size(); ++b) {
        uint64_t s[4] = {0, 0, 0, 0};
        for (uint32_t p : boxes[b].px) for (int c = 0; c < 4; ++c) s[c] += uint64_t(ch(p, c));
        size_t n = std::max<size_t>(1, boxes[b].px.size());
        for (int c = 0; c < 4; ++c) pal[b * 4 + c] = uint8_t(s[c] / n);
    }
    return pal;
}

Bytes encodePalette(const std::vector<uint8_t>& pal, int palFmt) {
    Bytes out(pal.size() / 2, 0);
    for (size_t i = 0; i * 4 + 3 < pal.size(); ++i) {
        const uint8_t* c = &pal[i * 4];
        uint16_t v = palFmt == TL_IA8 ? uint16_t(c[3] << 8 | lum(c)) : palFmt == TL_RGB565 ? to565(c) : to5a3(c);
        out[i * 2] = uint8_t(v >> 8);
        out[i * 2 + 1] = uint8_t(v);
    }
    return out;
}

std::vector<uint8_t> halfSize(const std::vector<uint8_t>& rgba, int w, int h) {
    int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
    std::vector<uint8_t> out(size_t(nw) * nh * 4);
    for (int y = 0; y < nh; ++y)
        for (int x = 0; x < nw; ++x)
            for (int k = 0; k < 4; ++k) {
                int s = 0;
                for (int dy = 0; dy < 2; ++dy)
                    for (int dx = 0; dx < 2; ++dx) {
                        int sx = std::min(w - 1, x * 2 + dx), sy = std::min(h - 1, y * 2 + dy);
                        s += rgba[(size_t(sy) * w + sx) * 4 + k];
                    }
                out[(size_t(y) * nw + x) * 4 + k] = uint8_t(s / 4);
            }
    return out;
}

std::vector<uint8_t> resize(const std::vector<uint8_t>& rgba, int w, int h, int nw, int nh) {
    std::vector<uint8_t> out(size_t(nw) * nh * 4);
    for (int y = 0; y < nh; ++y)
        for (int x = 0; x < nw; ++x) {
            float fx = (x + 0.5f) * w / nw - 0.5f, fy = (y + 0.5f) * h / nh - 0.5f;
            int x0 = std::clamp(int(std::floor(fx)), 0, w - 1), y0 = std::clamp(int(std::floor(fy)), 0, h - 1);
            int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
            float tx = std::clamp(fx - x0, 0.f, 1.f), ty = std::clamp(fy - y0, 0.f, 1.f);
            for (int k = 0; k < 4; ++k) {
                float a = rgba[(size_t(y0) * w + x0) * 4 + k] * (1 - tx) + rgba[(size_t(y0) * w + x1) * 4 + k] * tx;
                float b = rgba[(size_t(y1) * w + x0) * 4 + k] * (1 - tx) + rgba[(size_t(y1) * w + x1) * 4 + k] * tx;
                out[(size_t(y) * nw + x) * 4 + k] = uint8_t(std::lround(a * (1 - ty) + b * ty));
            }
        }
    return out;
}

}  // namespace fv::gx
