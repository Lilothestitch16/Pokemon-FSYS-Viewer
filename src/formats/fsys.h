// FSYS archive (Pokemon Colosseum / XD / Battle Revolution).
//
// Layout (all big-endian):
//   0x00 "FSYS"  0x04 version  0x08 archive id  0x0C entry count
//   0x10 flags   0x20 file size
//   0x40 -> table of entry-detail offsets   0x44 -> string table
//   0x48 data start
//   entry detail: 0x00 id(u16)+type(u8)  0x04 data offset  0x08 raw size
//                 0x0C flags (bit31 = LZSS)  0x14 stored size  0x24 name offset
//   Compressed payloads start with "LZSS", rawSize, storedSize, unk.
#pragma once
#include <string>
#include <vector>

#include "util/binary.h"

namespace fv {

enum class Game { Unknown, Colosseum, XD, PBR };
const char* gameName(Game g);

struct FsysEntry {
    uint32_t detailOffset = 0;
    uint16_t id = 0;
    uint8_t type = 0;
    std::string name;
    bool compressed = false;
    uint32_t lzssUnknown = 0;  // 4th word of LZSS header, preserved
    Bytes data;                // decompressed payload
    bool modified = false;
};

class Fsys {
public:
    static Fsys load(const Bytes& file);
    Bytes save() const;  // rebuild archive, recompressing every entry

    Game guessGame() const;
    uint32_t version() const { return rd32(raw_, 4); }

    std::vector<FsysEntry> entries;

private:
    Bytes raw_;  // original file, header/tables are reused when saving
};

const char* fsysTypeName(uint8_t type, Game game);

}  // namespace fv
