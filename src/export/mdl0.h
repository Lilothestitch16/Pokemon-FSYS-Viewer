// MDL0 version 9 model writer (Super Smash Bros. Brawl).
//
// Reference: BrawlLib's ModelEncoder (BrawlLib/SSBB/ResourceNodes/MDL0/*.cs).
// Layout written, offsets relative to the MDL0 header:
//
//   0x00  BRESCommonHeader "MDL0" | dataLength | version(9) | bresOffset
//   0x10  offsetToSection[11]  Bones, Vertices, Colors, UVs, Normals, Materials,
//                              Shaders, Objects, Textures, Palettes, UserData
//   0x3C  pad
//   0x40  MDL0Props (0x40)
//   0x80  node table (u32 count, then u16 node indices), then section data,
//         every section 0x20-aligned, then the string table.
//
// All geometry is written as float32 (WiiVertexComponentType.Float); the vertex
// component formats are declared in the CP vertex format and the CP display
// lists index them as direct arrays.
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"
#include "util/binary.h"

namespace fv {

struct Mdl0Options {
    std::string name;          // resource name (defaults to model name)
    bool restPose = true;      // bake the rest pose instead of the current edit pose
    bool writeTextures = true;
    int texFormat = -1;        // force a GX format for every texture (-1 = keep)
    bool texPaletted = false;  // force paletted (C8) output for small textures
    std::vector<std::string> warnings;
};

// True when `model` can be written as an MDL0; `why` says what is missing.
bool canExportMdl0(const Model& model, std::string& why);

// Serialises `model` as a standalone MDL0 resource (no BRRES wrapper).
Bytes writeMdl0(const Model& model, const Mdl0Options& opt);

// Serialises `model` inside a BRRES container: one MDL0 plus a Tex group with
// every image as TEX0. Returns the whole .brres file.
Bytes writeMdl0Brres(const Model& model, const Mdl0Options& opt);

}  // namespace fv
