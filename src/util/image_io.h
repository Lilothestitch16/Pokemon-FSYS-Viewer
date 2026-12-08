#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fv {

bool writePng(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h);
std::vector<unsigned char> encodePng(const std::vector<uint8_t>& rgba, int w, int h);
bool readImage(const std::string& path, std::vector<uint8_t>& rgba, int& w, int& h);

}  // namespace fv
