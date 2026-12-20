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
