#include "fsys.h"

#include "util/lzss.h"

namespace fv {

const char* gameName(Game g) {
    switch (g) {
        case Game::Colosseum: return "Pokemon Colosseum";
        case Game::XD: return "Pokemon XD: Gale of Darkness";
        case Game::PBR: return "Pokemon Battle Revolution";
        default: return "Unknown";
    }
}

const char* fsysTypeName(uint8_t type, Game game) {
    if (game == Game::PBR) {
        switch (type) {
            case 0x04: return "sdr (model)";
            case 0x05: return "odr (model)";
            case 0x06: return "mdr (model)";
            default: break;
        }
    }
    switch (type) {
        case 0x02: return "dat";
        case 0x04: return "dat model";
        case 0x08: return "camera";
        case 0x0A: return "fnt";
        case 0x0C: return "gtx texture";
        case 0x1E: return "pkx model";
        case 0x20: return "wzx";
        default: return "unknown";
    }
}

Fsys Fsys::load(const Bytes& file) {
    if (file.size() < 0x60 || std::memcmp(file.data(), "FSYS", 4) != 0)
        throw FormatError("not an FSYS archive");
    Fsys fs;
    fs.raw_ = file;
    uint32_t count = rd32(file, 0x0C);
    uint32_t table = rd32(file, 0x40);
    if (count > 10000) throw FormatError("implausible FSYS entry count");
    for (uint32_t i = 0; i < count; ++i) {
        FsysEntry e;
        e.detailOffset = rd32(file, table + 4 * i);
        uint32_t d = e.detailOffset;
        e.id = rd16(file, d);
        e.type = rd8(file, d + 2);
        uint32_t start = rd32(file, d + 4);
        uint32_t rawSize = rd32(file, d + 8);
        uint32_t flags = rd32(file, d + 0x0C);
        uint32_t stored = rd32(file, d + 0x14);
        uint32_t nameOff = rd32(file, d + 0x24);
        e.name = nameOff ? rdstr(file, nameOff) : std::string();
        if (e.name.empty() || e.name == "(null)") e.name = "entry_" + std::to_string(i);
        bool lz = start + 16 <= file.size() && std::memcmp(&file[start], "LZSS", 4) == 0;
        e.compressed = lz || (flags & 0x80000000u);
        if (lz) {
            uint32_t dsz = rd32(file, start + 4);
            uint32_t csz = rd32(file, start + 8);
            e.lzssUnknown = rd32(file, start + 12);
            if (!inRange(file, start, csz)) throw FormatError("LZSS block out of range");
            e.data = lzss::decompress(&file[start + 16], csz - 16, dsz);
        } else {
            size_t sz = stored ? stored : rawSize;
            if (!inRange(file, start, sz)) throw FormatError("entry out of range");
            e.data.assign(file.begin() + start, file.begin() + start + sz);
            e.compressed = false;
        }
        fs.entries.push_back(std::move(e));
    }
    return fs;
}

Game Fsys::guessGame() const {
    uint32_t v = version();
    if (v >= 0x250) return Game::PBR;
    if (v >= 0x200) return Game::XD;
    if (v >= 0x100) return Game::Colosseum;
    return Game::Unknown;
}

Bytes Fsys::save() const {
    // Everything before the first payload (header, detail table, names) is
    // reused; only offsets/sizes are patched.
    uint32_t dataStart = rd32(raw_, 0x48);
    uint32_t firstPayload = UINT32_MAX;
    for (auto& e : entries) firstPayload = std::min(firstPayload, rd32(raw_, e.detailOffset + 4));
    if (firstPayload == UINT32_MAX) firstPayload = dataStart;
    Bytes out(raw_.begin(), raw_.begin() + firstPayload);

    for (const auto& e : entries) {
        size_t start = alignUp(out.size(), 0x20);
        out.resize(start, 0);
        uint32_t stored;
        if (e.compressed) {
            Bytes c = lzss::compress(e.data.data(), e.data.size());
            stored = uint32_t(c.size() + 16);
            out.resize(start + 16);
            std::memcpy(&out[start], "LZSS", 4);
            wr32(out, start + 4, uint32_t(e.data.size()));
            wr32(out, start + 8, stored);
            wr32(out, start + 12, e.lzssUnknown);
            out.insert(out.end(), c.begin(), c.end());
        } else {
            stored = uint32_t(e.data.size());
            out.insert(out.end(), e.data.begin(), e.data.end());
        }
        wr32(out, e.detailOffset + 4, uint32_t(start));
        wr32(out, e.detailOffset + 8, uint32_t(e.data.size()));
        wr32(out, e.detailOffset + 0x14, stored);
    }
    size_t end = alignUp(out.size(), 0x20);
    out.resize(end + 0x20, 0);
    std::memcpy(&out[out.size() - 4], "FSYS", 4);
    wr32(out, 0x20, uint32_t(out.size()));
    return out;
}

}  // namespace fv
