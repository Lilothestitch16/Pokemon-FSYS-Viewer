#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fv {

bool writePng(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h);
std::vector<unsigned char> encodePng(const std::vector<uint8_t>& rgba, int w, int h);
// Uncompressed 32-bit TGA (BGRA, top-left origin, 8 alpha bits)
bool writeTga(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h);
// Uncompressed 32-bit DDS (A8R8G8B8) with `mipLevels` levels (box-filtered from level 0)
bool writeDds(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h, int mipLevels = 1);
bool readImage(const std::string& path, std::vector<uint8_t>& rgba, int& w, int& h);
// PNG / JPG / TGA / BMP from memory
bool decodeImage(const uint8_t* data, size_t size, std::vector<uint8_t>& rgba, int& w, int& h);
// zlib stream (with header) -> at most `expected` bytes
bool inflateZlib(const uint8_t* data, size_t size, size_t expected, std::vector<uint8_t>& out);

}  // namespace fv
