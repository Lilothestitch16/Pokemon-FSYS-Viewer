// LZSS as used by Genius Sonority FSYS archives (Okumura variant:
// 4096-byte ring buffer, 18-byte max match, threshold 2, ring starts at N-F
// and is zero filled; flag bit 1 = literal).
#pragma once
#include "binary.h"

namespace fv::lzss {

Bytes decompress(const uint8_t* src, size_t srcLen, size_t outLen);
Bytes compress(const uint8_t* src, size_t srcLen);

}  // namespace fv::lzss
