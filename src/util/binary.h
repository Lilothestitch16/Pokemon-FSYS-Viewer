// Big-endian binary helpers shared by every format module.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <stdexcept>
#include <utility>

namespace fv {

using Bytes = std::vector<uint8_t>;

struct FormatError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline bool inRange(const Bytes& b, size_t off, size_t len) {
    return off <= b.size() && len <= b.size() - off;
}

inline uint8_t rd8(const Bytes& b, size_t o) {
    if (!inRange(b, o, 1)) throw FormatError("read u8 out of range");
    return b[o];
}
inline uint16_t rd16(const Bytes& b, size_t o) {
    if (!inRange(b, o, 2)) throw FormatError("read u16 out of range");
    return uint16_t(b[o] << 8 | b[o + 1]);
}
inline uint32_t rd32(const Bytes& b, size_t o) {
    if (!inRange(b, o, 4)) throw FormatError("read u32 out of range");
    return uint32_t(b[o]) << 24 | uint32_t(b[o + 1]) << 16 | uint32_t(b[o + 2]) << 8 | b[o + 3];
}
inline int8_t rds8(const Bytes& b, size_t o) { return int8_t(rd8(b, o)); }
inline int16_t rds16(const Bytes& b, size_t o) { return int16_t(rd16(b, o)); }
inline float rdf(const Bytes& b, size_t o) {
    uint32_t v = rd32(b, o);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
inline void wr8(Bytes& b, size_t o, uint8_t v) {
    if (!inRange(b, o, 1)) throw FormatError("write u8 out of range");
    b[o] = v;
}
inline void wr16(Bytes& b, size_t o, uint16_t v) {
    if (!inRange(b, o, 2)) throw FormatError("write u16 out of range");
    b[o] = uint8_t(v >> 8);
    b[o + 1] = uint8_t(v);
}
inline void wr32(Bytes& b, size_t o, uint32_t v) {
    if (!inRange(b, o, 4)) throw FormatError("write u32 out of range");
    b[o] = uint8_t(v >> 24);
    b[o + 1] = uint8_t(v >> 16);
    b[o + 2] = uint8_t(v >> 8);
    b[o + 3] = uint8_t(v);
}
inline void wrf(Bytes& b, size_t o, float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    wr32(b, o, v);
}
inline std::string rdstr(const Bytes& b, size_t o, size_t maxLen = 256) {
    std::string s;
    while (o < b.size() && b[o] && s.size() < maxLen) s.push_back(char(b[o++]));
    return s;
}
inline size_t alignUp(size_t v, size_t a) { return (v + a - 1) / a * a; }

Bytes readFile(const std::string& path);
void writeFile(const std::string& path, const Bytes& data);

}  // namespace fv
