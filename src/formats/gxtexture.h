// GameCube / Wii GX texture codecs (decode every format, encode for editing).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "util/binary.h"

namespace fv::gx {

enum TexFmt : int {
    I4 = 0, I8 = 1, IA4 = 2, IA8 = 3, RGB565 = 4, RGB5A3 = 5, RGBA8 = 6,
    C4 = 8, C8 = 9, C14X2 = 10, CMPR = 14,
};
enum TlutFmt : int { TL_IA8 = 0, TL_RGB565 = 1, TL_RGB5A3 = 2 };

const char* texFmtName(int fmt);
const char* tlutFmtName(int fmt);
bool isPaletted(int fmt);
bool isKnownFormat(int fmt);
size_t imageSize(int fmt, int w, int h);  // one mip level, block padded
int paletteEntries(int fmt);              // 16 / 256 / 16384

// Decode to RGBA8 (row-major, top-left origin).
std::vector<uint8_t> decode(int fmt, const uint8_t* src, size_t srcLen, int w, int h,
                            const uint8_t* pal = nullptr, size_t palLen = 0, int palFmt = 0);

// Decode a palette to RGBA8 entries.
std::vector<uint8_t> decodePalette(const uint8_t* pal, size_t count, int palFmt);

// Encode RGBA8 to a GX format. For paletted formats the existing palette
// (decoded RGBA, `palRGBA`) is kept and pixels map to the nearest entry.
Bytes encode(int fmt, const std::vector<uint8_t>& rgba, int w, int h,
             const std::vector<uint8_t>* palRGBA = nullptr);

// Median-cut quantiser: returns `count` RGBA8 colours.
std::vector<uint8_t> buildPalette(const std::vector<uint8_t>& rgba, int count);
// Encode RGBA8 palette entries into a TLUT format (big-endian u16 each).
Bytes encodePalette(const std::vector<uint8_t>& palRGBA, int palFmt);

// Box-filter downsample by 2 (used to rebuild mip chains).
std::vector<uint8_t> halfSize(const std::vector<uint8_t>& rgba, int w, int h);
// Bilinear resize (used when a replacement image has different dimensions).
std::vector<uint8_t> resize(const std::vector<uint8_t>& rgba, int w, int h, int nw, int nh);

}  // namespace fv::gx
