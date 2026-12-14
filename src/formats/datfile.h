// Editable HSD (sysdolphin) .dat archive: the data section, the set of
// pointer words (relocation table) and the public symbols.
//
// Structural edits never move existing data: new structs are appended to the
// end of the data section, pointer words are rewritten and the relocation
// table is regenerated on save. Orphaned old structs stay in the file (they
// are no longer referenced), so every untouched struct keeps its offset.
#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "util/binary.h"

namespace fv {

class DatFile {
public:
    static constexpr uint32_t NIL = 0xFFFFFFFFu;

    // Parses the DAT that starts at `base` in `b`.
    static DatFile parse(const Bytes& b, size_t base);
    Bytes serialize() const;

    struct Sym { uint32_t off; std::string name; };
    Bytes data;                   // data section (offsets below are relative to it)
    std::set<uint32_t> relocs;    // offsets of pointer words
    std::vector<Sym> roots, refs;
    uint8_t headerTail[12] = {};  // header bytes 0x14..0x1F, preserved

    bool isPtr(uint32_t at) const { return relocs.count(at) != 0; }
    // Target of the pointer word at `at`, NIL if that word is not a pointer.
    uint32_t ptr(uint32_t at) const;
    void setPtr(uint32_t at, uint32_t target);  // target NIL clears the word
    void clearPtr(uint32_t at) { setPtr(at, NIL); }

    // Appends `n` zero bytes (aligned) and returns their offset.
    uint32_t alloc(size_t n, size_t align = 4);
    // Appends a copy of [src, src+n) including the pointer words inside it.
    uint32_t allocCopy(uint32_t src, size_t n, size_t align = 4);
    uint32_t allocString(const std::string& s);

    uint8_t u8(uint32_t o) const { return rd8(data, o); }
    uint16_t u16(uint32_t o) const { return rd16(data, o); }
    uint32_t u32(uint32_t o) const { return rd32(data, o); }
    float f32(uint32_t o) const { return rdf(data, o); }
    void w8(uint32_t o, uint8_t v) { wr8(data, o, v); }
    void w16(uint32_t o, uint16_t v) { wr16(data, o, v); }
    void w32(uint32_t o, uint32_t v) { wr32(data, o, v); }
    void wf(uint32_t o, float v) { wrf(data, o, v); }
};

}  // namespace fv
