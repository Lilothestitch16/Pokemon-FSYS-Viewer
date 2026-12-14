#include "datfile.h"

#include <cstring>
#include <map>

namespace fv {

DatFile DatFile::parse(const Bytes& b, size_t base) {
    if (!inRange(b, base, 0x20)) throw FormatError("DAT header out of range");
    DatFile d;
    uint32_t fileSize = rd32(b, base), dataSize = rd32(b, base + 4), relocCount = rd32(b, base + 8);
    uint32_t rootCount = rd32(b, base + 12), refCount = rd32(b, base + 16);
    if (!inRange(b, base, fileSize) || dataSize + 0x20 > fileSize) throw FormatError("DAT size fields out of range");
    std::memcpy(d.headerTail, &b[base + 0x14], 12);
    d.data.assign(b.begin() + long(base + 0x20), b.begin() + long(base + 0x20 + dataSize));
    size_t rt = base + 0x20 + dataSize;
    for (uint32_t i = 0; i < relocCount; ++i) d.relocs.insert(rd32(b, rt + size_t(i) * 4));
    size_t symTab = rt + size_t(relocCount) * 4;
    size_t strTab = symTab + size_t(rootCount + refCount) * 8;
    for (uint32_t i = 0; i < rootCount + refCount; ++i) {
        Sym s{rd32(b, symTab + size_t(i) * 8), rdstr(b, strTab + rd32(b, symTab + size_t(i) * 8 + 4))};
        (i < rootCount ? d.roots : d.refs).push_back(s);
    }
    return d;
}

Bytes DatFile::serialize() const {
    Bytes out(0x20, 0);
    out.insert(out.end(), data.begin(), data.end());
    while (out.size() % 4) out.push_back(0);
    uint32_t dataSize = uint32_t(out.size() - 0x20);
    for (uint32_t r : relocs) {
        size_t p = out.size();
        out.resize(p + 4);
        wr32(out, p, r);
    }
    std::string strings;
    auto sym = [&](const Sym& s) {
        size_t p = out.size();
        out.resize(p + 8);
        wr32(out, p, s.off);
        wr32(out, p + 4, uint32_t(strings.size()));
        strings += s.name;
        strings.push_back('\0');
    };
    for (auto& s : roots) sym(s);
    for (auto& s : refs) sym(s);
    out.insert(out.end(), strings.begin(), strings.end());
    wr32(out, 0, uint32_t(out.size()));
    wr32(out, 4, dataSize);
    wr32(out, 8, uint32_t(relocs.size()));
    wr32(out, 12, uint32_t(roots.size()));
    wr32(out, 16, uint32_t(refs.size()));
    std::memcpy(&out[0x14], headerTail, 12);
    return out;
}

uint32_t DatFile::ptr(uint32_t at) const {
    if (!relocs.count(at) || size_t(at) + 4 > data.size()) return NIL;
    uint32_t v = u32(at);
    return v < data.size() ? v : NIL;
}

void DatFile::setPtr(uint32_t at, uint32_t target) {
    if (target == NIL) {
        relocs.erase(at);
        w32(at, 0);
    } else {
        relocs.insert(at);
        w32(at, target);
    }
}

uint32_t DatFile::alloc(size_t n, size_t align) {
    size_t p = alignUp(data.size(), align);
    data.resize(p + alignUp(n, 4), 0);
    return uint32_t(p);
}

uint32_t DatFile::allocCopy(uint32_t src, size_t n, size_t align) {
    if (size_t(src) + n > data.size()) throw FormatError("DAT copy out of range");
    uint32_t dst = alloc(n, align);
    std::memmove(&data[dst], &data[src], n);
    for (auto it = relocs.lower_bound(src); it != relocs.end() && *it < src + n;) {
        uint32_t r = *it++;
        relocs.insert(dst + (r - src));
    }
    return dst;
}

uint32_t DatFile::allocString(const std::string& s) {
    uint32_t p = alloc(s.size() + 1, 4);
    std::memcpy(&data[p], s.data(), s.size());
    return p;
}

}  // namespace fv
