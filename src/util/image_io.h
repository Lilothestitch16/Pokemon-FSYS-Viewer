#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fv {

bool writePng(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h);
std::vector<unsigned char> encodePng(const std::vector<uint8_t>& rgba, int w, int h);
bool readImage(const std::string& path, std::vector<uint8_t>& rgba, int& w, int& h);
// PNG / JPG / TGA / BMP from memory
bool decodeImage(const uint8_t* data, size_t size, std::vector<uint8_t>& rgba, int& w, int& h);
// zlib stream (with header) -> at most `expected` bytes
bool inflateZlib(const uint8_t* data, size_t size, size_t expected, std::vector<uint8_t>& out);

}  // namespace fv
