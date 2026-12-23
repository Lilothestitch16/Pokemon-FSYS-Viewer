#include <cstdio>
#include <algorithm>
#include "image_io.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WINDOWS_UTF8
#define STBIW_WINDOWS_UTF8
#include "stb_image.h"
#include "stb_image_write.h"

namespace fv {

bool writePng(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h) {
    return stbi_write_png(path.c_str(), w, h, 4, rgba.data(), w * 4) != 0;
}

static void put32le(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i)));
}

static bool saveBytes(const std::string& path, const std::vector<uint8_t>& d) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(d.data(), 1, d.size(), f) == d.size();
    return std::fclose(f) == 0 && ok;
}

bool writeTga(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h) {
    if (w <= 0 || h <= 0 || w > 65535 || h > 65535 || rgba.size() < size_t(w) * size_t(h) * 4) return false;
    std::vector<uint8_t> d = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                              uint8_t(w), uint8_t(w >> 8), uint8_t(h), uint8_t(h >> 8), 32, 0x28};
    d.reserve(d.size() + rgba.size());
    for (size_t i = 0; i < size_t(w) * size_t(h); ++i) {
        d.push_back(rgba[i * 4 + 2]); d.push_back(rgba[i * 4 + 1]); d.push_back(rgba[i * 4 + 0]); d.push_back(rgba[i * 4 + 3]);
    }
    return saveBytes(path, d);
}

bool writeDds(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h, int mipLevels) {
    if (w <= 0 || h <= 0 || rgba.size() < size_t(w) * size_t(h) * 4) return false;
    int maxLevels = 1;
    for (int a = w, b = h; a > 1 || b > 1; a = std::max(1, a / 2), b = std::max(1, b / 2)) ++maxLevels;
    int levels = std::clamp(mipLevels, 1, maxLevels);
    std::vector<uint8_t> d = {'D', 'D', 'S', ' '};
    put32le(d, 124);
    uint32_t flags = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | (levels > 1 ? 0x20000u : 0u);  // caps|height|width|pitch|pixelformat|mipmapcount
    put32le(d, flags);
    put32le(d, uint32_t(h));
    put32le(d, uint32_t(w));
    put32le(d, uint32_t(w) * 4);
    put32le(d, 0);
    put32le(d, uint32_t(levels));
    for (int i = 0; i < 11; ++i) put32le(d, 0);
    // pixel format: RGB + alpha, 32 bits, A8R8G8B8
    put32le(d, 32); put32le(d, 0x41); put32le(d, 0); put32le(d, 32);
    put32le(d, 0x00FF0000); put32le(d, 0x0000FF00); put32le(d, 0x000000FF); put32le(d, 0xFF000000);
    put32le(d, 0x1000 | (levels > 1 ? 0x400008u : 0u));  // texture | complex | mipmap
    put32le(d, 0); put32le(d, 0); put32le(d, 0); put32le(d, 0);
    std::vector<uint8_t> cur(rgba.begin(), rgba.begin() + long(size_t(w) * size_t(h) * 4));
    int cw = w, ch = h;
    for (int l = 0; l < levels; ++l) {
        for (size_t i = 0; i < size_t(cw) * size_t(ch); ++i) {
            d.push_back(cur[i * 4 + 2]); d.push_back(cur[i * 4 + 1]); d.push_back(cur[i * 4 + 0]); d.push_back(cur[i * 4 + 3]);
        }
        if (l + 1 == levels) break;
        int nw = std::max(1, cw / 2), nh = std::max(1, ch / 2);
        std::vector<uint8_t> nx(size_t(nw) * size_t(nh) * 4);
        for (int y = 0; y < nh; ++y)
            for (int x = 0; x < nw; ++x)
                for (int c = 0; c < 4; ++c) {
                    int sum = 0, n = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            int sx = std::min(cw - 1, x * 2 + dx), sy = std::min(ch - 1, y * 2 + dy);
                            sum += cur[(size_t(sy) * size_t(cw) + size_t(sx)) * 4 + size_t(c)];
                            ++n;
                        }
                    nx[(size_t(y) * size_t(nw) + size_t(x)) * 4 + size_t(c)] = uint8_t((sum + n / 2) / n);
                }
        cur.swap(nx);
        cw = nw; ch = nh;
    }
    return saveBytes(path, d);
}

static void appendBytes(void* ctx, void* data, int size) {
    auto* v = static_cast<std::vector<unsigned char>*>(ctx);
    v->insert(v->end(), static_cast<unsigned char*>(data), static_cast<unsigned char*>(data) + size);
}

std::vector<unsigned char> encodePng(const std::vector<uint8_t>& rgba, int w, int h) {
    std::vector<unsigned char> out;
    stbi_write_png_to_func(appendBytes, &out, w, h, 4, rgba.data(), w * 4);
    return out;
}

bool readImage(const std::string& path, std::vector<uint8_t>& rgba, int& w, int& h) {
    int n = 0;
    unsigned char* p = stbi_load(path.c_str(), &w, &h, &n, 4);
    if (!p) return false;
    rgba.assign(p, p + size_t(w) * h * 4);
    stbi_image_free(p);
    return true;
}

bool decodeImage(const uint8_t* data, size_t size, std::vector<uint8_t>& rgba, int& w, int& h) {
    int n = 0;
    if (size > size_t(1) << 30) return false;
    unsigned char* p = stbi_load_from_memory(data, int(size), &w, &h, &n, 4);
    if (!p) return false;
    rgba.assign(p, p + size_t(w) * h * 4);
    stbi_image_free(p);
    return true;
}

bool inflateZlib(const uint8_t* data, size_t size, size_t expected, std::vector<uint8_t>& out) {
    if (size > size_t(1) << 30 || expected > size_t(1) << 31) return false;
    out.resize(expected);
    int n = stbi_zlib_decode_buffer(reinterpret_cast<char*>(out.data()), int(expected), reinterpret_cast<const char*>(data), int(size));
    if (n < 0) return false;
    out.resize(size_t(n));
    return true;
}

}  // namespace fv
