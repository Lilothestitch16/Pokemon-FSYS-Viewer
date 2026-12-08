#include "pkx.h"

#include "hsd.h"

namespace fv {

static bool datAt(const Bytes& d, size_t off, size_t expectSize) {
    if (!inRange(d, off, 0x20)) return false;
    uint32_t fs = rd32(d, off), ds = rd32(d, off + 4);
    if (fs != expectSize || ds == 0 || ds > fs) return false;
    return inRange(d, off, fs);
}

PkxInfo probePkx(const Bytes& d, Game hint) {
    PkxInfo p;
    if (d.size() < 0x80) return p;
    size_t datSize = rd32(d, 0);
    // XD: DAT after a 0xE60 header (+ aligned GPT1 length stored at 0x08)
    size_t xdOff = 0xE60 + alignUp(rd32(d, 8), 0x20);
    bool xdOk = datAt(d, xdOff, datSize) || datAt(d, 0xE60, datSize);
    bool coOk = datAt(d, 0x40, datSize);
    if (xdOk && (!coOk || hint == Game::XD)) {
        p.valid = true;
        p.isXD = true;
        p.datOffset = datAt(d, xdOff, datSize) ? xdOff : 0xE60;
        p.gpt1Size = rd32(d, 8);
        p.gpt1Offset = p.gpt1Size ? 0xE60 : 0;
        p.animCount = int(rd32(d, 0x10));
        p.animTable = 0x84;
    } else if (coOk) {
        p.valid = true;
        p.datOffset = 0x40;
        p.gpt1Size = rd32(d, 4);
        p.gpt1Offset = p.gpt1Size ? 0x40 + alignUp(datSize, 0x20) : 0;
        p.animCount = int(rd32(d, 8));
        p.animTable = 0x40 + alignUp(datSize, 0x20) + p.gpt1Size;
    }
    p.datSize = datSize;
    if (p.animCount < 0 || p.animCount > 64 || !inRange(d, p.animTable, size_t(p.animCount) * 0xD0)) p.animCount = 0;
    return p;
}

void loadPkx(const Bytes& d, Game hint, Model& m) {
    PkxInfo p = probePkx(d, hint);
    if (!p.valid) throw FormatError("not a PKX container");
    m.container = p.isXD ? "PKX (XD)" : "PKX (Colosseum)";
    if (m.game == Game::Unknown) m.game = p.isXD ? Game::XD : Game::Colosseum;

    Fields hdr;
    hdr.push_back({"DAT size", FieldType::Hex32, 0, "", true});
    hdr.push_back({"GPT1 size", FieldType::Hex32, size_t(p.isXD ? 8 : 4), "particle block", true});
    hdr.push_back({"Animation entries", FieldType::U32, size_t(p.isXD ? 0x10 : 8), "", true});
    if (p.isXD) {
        hdr.push_back({"Header 0x14", FieldType::Hex32, 0x14, ""});
        hdr.push_back({"Header 0x18", FieldType::Hex32, 0x18, ""});
        hdr.push_back({"Shiny R source", FieldType::U32, 0x70, "XD shiny filter: channel index taken for red (0-3)"});
        hdr.push_back({"Shiny G source", FieldType::U32, 0x74, "channel index for green"});
        hdr.push_back({"Shiny B source", FieldType::U32, 0x78, "channel index for blue"});
        hdr.push_back({"Shiny A source", FieldType::U32, 0x7C, "channel index for alpha"});
        hdr.push_back({"Shiny colour", FieldType::RGBA8, 0x80, "0x7F7F7F7F = neutral"});
        m.hasShiny = true;
        for (int i = 0; i < 4; ++i) m.shinySwizzle[i] = int(rd32(d, 0x70 + i * 4)) & 3;
        m.shinyColor = {rd8(d, 0x80) / 255.f, rd8(d, 0x81) / 255.f, rd8(d, 0x82) / 255.f, rd8(d, 0x83) / 255.f};
    } else {
        for (int i = 3; i < 9; ++i) hdr.push_back({"Header word " + std::to_string(i), FieldType::Hex32, size_t(i * 4), ""});
        size_t tail = d.size() >= 0x10 ? d.size() - 0x10 : 0;
        for (int i = 0; i < 4; ++i) hdr.push_back({"Trailer word " + std::to_string(i), FieldType::Hex32, tail + i * 4, ""});
    }
    m.extraFields.push_back({"PKX header", hdr});
    for (int i = 0; i < p.animCount; ++i) {
        Fields f;
        size_t e = p.animTable + size_t(i) * 0xD0;
        f.push_back({"Type", FieldType::U32, e, "Entry kind (purpose varies by game)"});
        f.push_back({"Sub-entries", FieldType::U32, e + 4, ""});
        f.push_back({"Word 0x08", FieldType::U32, e + 8, ""});
        f.push_back({"Word 0x0C", FieldType::U32, e + 0x0C, ""});
        for (int k = 0; k < 4; ++k)
            f.push_back({"Timing " + std::to_string(k) + " (s)", FieldType::F32, e + 0x10 + k * 4, ""});
        m.extraFields.push_back({"Anim metadata " + std::to_string(i), f});
    }
    loadHsd(d, p.datOffset, m);
}

}  // namespace fv
