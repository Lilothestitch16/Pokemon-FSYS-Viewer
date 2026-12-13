// BRRES / MDL0 / CHR0 / TEX0 reader used to verify what the exporters write.
//
// This is deliberately strict: every structural field is checked (magic,
// version, sizes, alignment, offsets, ranges) and every string offset must point
// at a length-prefixed string that matches the name the writer intended. It is
// the round-trip counterpart of brres.cpp / mdl0.cpp / chr0.cpp.
#pragma once
#include <string>
#include <vector>

#include "util/binary.h"

namespace fv {

struct BrresResource {
    std::string group;   // "Root", "Tex", "CHR0", ...
    std::string name;
    Bytes data;          // raw resource bytes (a copy of the file range)
    size_t offset = 0;   // absolute offset of the resource in the file
};

struct BrresFile {
    uint16_t version = 0;
    uint32_t fileSize = 0;
    std::vector<BrresResource> resources;
    std::string rootName;
};

// Parses a .brres file, walking the ResourceEntry trees exactly like Brawl does.
// Returns false and fills `err` when anything is inconsistent.
bool readBrres(const Bytes& file, BrresFile& out, std::string& err);

// Reads the string at `base + stringOffset` (length-prefixed BRESString).
bool brresString(const Bytes& file, size_t base, uint32_t stringOffset, std::string& out);

// ---------------------------------------------------------------- MDL0
struct Mdl0BoneInfo {
    std::string name;
    int index = 0, nodeId = 0, parent = -1;
    uint32_t flags = 0;
    float scale[3] = {1, 1, 1}, rot[3] = {0, 0, 0}, trans[3] = {0, 0, 0};
    float transform[12] = {0}, transformInv[12] = {0};
};

struct Mdl0AssetInfo {
    std::string name;
    int index = 0;
    uint32_t componentType = 0;  // 0 direct, 1 index8, 2 index16
    int stride = 0, entries = 0, divisor = 1;
    int dataLen = 0;
};

struct Mdl0ObjectInfo {
    std::string name;
    int nodeId = 0;
    uint32_t cpLo = 0, cpHi = 0, specs = 0, arrayFlags = 0;
    int numVerts = 0, numFaces = 0;
    int vertexId = -1, normalId = -1, colorId = -1;
    int uvIds[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    int dlBytes = 0;
    int dlCommands = 0;
    bool dlHasTriangles = false;
    uint32_t dlTriangleCount = 0;
};

struct Mdl0MaterialInfo {
    std::string name;
    int index = 0;
    int numTexGens = 0, numChannels = 0, numStages = 0, numTextures = 0;
    uint32_t cull = 0;
    int shaderDelta = 0;  // shaderOffset (relative to the material)
    std::vector<std::string> textures;  // resolved TEX0 names
    uint32_t layerFlags = 0;
};

struct Mdl0ShaderInfo {
    std::string name;
    int index = 0, stages = 0;
    int bpCommands = 0;  // count of 0x61 commands found in the 0x200 block
};

struct Mdl0TexInfo {
    std::string name;
    int width = 0, height = 0, format = 0, mips = 0;
    int dataLen = 0, palLen = 0;
};

struct Mdl0File {
    uint32_t version = 0, fileSize = 0;
    int nodeCount = 0;
    uint32_t numVertices = 0, numFaces = 0;
    float extentsMin[3] = {0, 0, 0}, extentsMax[3] = {0, 0, 0};
    std::vector<Mdl0BoneInfo> bones;
    std::vector<Mdl0AssetInfo> vertices, normals, uvs, colors;
    std::vector<Mdl0MaterialInfo> materials;
    std::vector<Mdl0ShaderInfo> shaders;
    std::vector<Mdl0ObjectInfo> objects;
    std::vector<Mdl0TexInfo> textures;
    size_t sectionOffsets[11] = {0};
};

bool readMdl0(const Bytes& data, Mdl0File& out, std::string& err);

// ---------------------------------------------------------------- CHR0
struct Chr0EntryInfo {
    std::string name;
    uint32_t code = 0;
    int fixed[9] = {0};        // 1 = constant value stored in the slot
    uint32_t raw[9] = {0};     // raw slot words
    int formats[3] = {0};      // decoded AnimDataFormat per SRT group
    int exists[3] = {0};       // 1 = group present
    std::vector<int> blockSizes;  // size of each keyframe block found
};

struct Chr0File {
    std::string name;
    uint32_t version = 0, fileSize = 0;
    int numFrames = 0, numEntries = 0;
    bool loop = false;
    int scalingRule = 0;
    std::vector<Chr0EntryInfo> entries;
};

bool readChr0(const Bytes& data, Chr0File& out, std::string& err);

// Human readable one-line summary of a check failure list.
std::string joinErrors(const std::vector<std::string>& errors);

}  // namespace fv
