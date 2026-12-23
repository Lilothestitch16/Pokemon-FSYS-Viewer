#pragma once
#include <string>

#include "scene/scene.h"
#include "util/binary.h"
#include "export/brres.h"

namespace fv {

// Writes every image as <dir>/<prefix><name>.png ; returns count written.
int exportTextures(const Model& m, const std::string& dir, const std::string& prefix = "");

// Texture files in one of several formats. PNG / TGA / DDS hold the decoded RGBA
// (DDS: uncompressed A8R8G8B8 with the game's mip count); TEX0 holds the original GX
// data for Brawl (paletted textures also get a .plt0). `src` is the entry data the
// model was read from (needed for TEX0).
enum class TexFileFormat { Png, Tga, Dds, Tex0 };
TexFileFormat texFormatFromName(const std::string& nameOrExtension);  // "png", ".dds", "x.tga", ...
const char* texFormatExtension(TexFileFormat f);
// `tex0` sets TEX0 encoding (optimizeTextures, maxTextureSize, textureMips, textureFormat).
int exportTexturesAs(const Model& m, const Bytes* src, const std::string& dir, TexFileFormat f, const std::string& prefix = "",
                     const BrresOptions& tex0 = {});
// One image to a file; the format comes from the path's extension (.png .tga .dds .tex0).
// For .tex0 a paletted texture's .plt0 is written next to it.
bool exportTextureFile(const Model& m, const Bytes* src, int image, const std::string& path, const BrresOptions& tex0 = {});
// Wavefront OBJ + MTL + PNGs of the rest pose (or a frame of an animation).
// tpose: without an animation, export the bind (T) pose instead of the rest pose
void exportObj(const Model& m, const std::string& objPath, const Animation* anim = nullptr, float frame = 0, bool tpose = true);
// Binary glTF 2.0 with skeleton, skin weights, materials, embedded textures
// and all skeletal animations (sampled at the animation's frame rate).
// tpose: the T-pose becomes the glTF default (node) pose; meshes are always
// bound in the T-pose so skinning matches the game for every pose
void exportGltf(const Model& m, const std::string& glbPath, bool withAnimations = true, bool tpose = true);
// 3ds Max interchange file (read by fsysview_import.ms): <dir>/<base>.fvm plus
// <base>_<texture>.png. Z-up (x, -z, y), little-endian; the layout is
// documented at the top of exporters.cpp. Returns the .fvm path.
std::string exportMax(const Model& m, const std::string& dir, const std::string& base);
// Plain-text dump of the scene structure.
std::string describeModel(const Model& m, bool verbose);

}  // namespace fv
