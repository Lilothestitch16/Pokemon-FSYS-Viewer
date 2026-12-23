// Super Smash Bros. Brawl export: a BRRES archive holding
//   * MDL0 version 9  (bones, node tree / mix, vertex / normal / colour / UV
//                      arrays, objects with GX display lists and weighting,
//                      materials, TEV shaders compiled from the decompiled
//                      material programs, texture links)
//   * TEX0 version 1 / PLT0 version 1 (original GX texture data, mip chains)
//   * CHR0 version 4  (bone animation)
//   * SRT0 version 4  (texture scale / rotation / translation: UV scrolls, eye atlases)
//   * PAT0 version 3  (texture swaps)
//   * CLR0 version 3  (material colours: TEV konst / colour registers, ambient)
//   * VIS0 version 3  (bone visibility)
//   * SHP0 version 3  (morph / shape weights; targets are stored as extra MDL0 arrays)
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv {

struct BrresOptions {
    std::string modelName;       // empty = model name
    bool animations = true;      // master switch for all animation files
    bool chr0 = true, srt0 = true, clr0 = true, vis0 = true, shp0 = true;  // per format (PAT0: texturePatterns)
    bool texturePatterns = true; // PAT0 for image-swap tracks
    std::string bonePrefix;      // prepended to every bone name (MDL0, CHR0, VIS0)
    std::string materialPrefix;  // prepended to every material (and its shader) name (MDL0, SRT0, PAT0, CLR0)
    std::string vertexPrefix;    // prepended to every MDL0 vertex (position) array name (and SHP0's references)
    std::string normalPrefix;    // prepended to every MDL0 normal array name
    std::string colorPrefix;     // prepended to every MDL0 colour array name
    bool triStrip = false;       // build triangle strips (GX 0x98) instead of plain triangle lists
    bool tPose = true;           // MDL0 rest pose = T-pose (default); false: the game's rest pose          // MDL0 rest pose = T-pose (bind pose); bind and SRT then agree
    std::string tevTestPath;     // debug: write TEV test vectors (JSON) for validation
    bool skipHidden = true;      // drop meshes on hidden joints (HSD helper boxes)
    // Optimise textures for Brawl: re-encode each texture at a power-of-two size no larger
    // than maxTextureSize, in the smallest fitting GX format, with a mip chain.
    bool optimizeTextures = false;
    bool mergeDuplicateTextures = true;  // identical images share one TEX0
    int maxTextureSize = 512;
    int textureMips = -1;        // -1: as many as the game has, 0: full chain (down to 8 px), N: N levels
    int textureFormat = -1;      // -1: automatic, else a GX format id (I4 0, I8 1, IA8 3, RGB565 4, RGB5A3 5, RGBA8 6, CMPR 14)
    bool packArrays = true;      // each vertex array value once, separate indices (BrawlBox-safe)
    bool foldUvs = true;         // move each triangle's UVs into 0..1 (exact for repeat / mirror wrapping)
    bool allUvLayers = true;     // also write the mesh UV layers no texture reference uses (UV1, UV2, ...)
    int lightScale = 2;          // TEV scale on the stage that multiplies by the lighting colour: 1, 2 or 4
    bool gameShaders = true;     // false: plain materials (base texture x lit material colour, one TEV stage)
};

struct BrresReport {
    int bones = 0, objects = 0, materials = 0, shaders = 0, textures = 0, palettes = 0, chr0 = 0, pat0 = 0;
    int srt0 = 0, clr0 = 0, vis0 = 0, shp0 = 0;
    int duplicateTextures = 0;
    int strips = 0, facepoints = 0;  // primitives written
    int weldedVertices = 0;          // identical vertices merged (tristrip option)
    int triangles = 0;               // triangles written
    int degenerateRemoved = 0;       // zero-area triangles dropped (tristrip option)  // images merged because their data was identical
    int maxStages = 0;
    int models = 1;                  // MDL0s in the file
    int brightenedStages = 0;
    int extraUvLayers = 0;
    int foldedUvs = 0;
    int optimizedTextures = 0;
    int texturesKept = 0;            // optimisation on, but the game's data was already optimal
    size_t textureBytesBefore = 0, textureBytesAfter = 0;               // triangle UV ranges moved into 0..1           // UV arrays written for layers no texture reference uses        // lit stages given the light scale
    std::vector<std::string> warnings;
};

BrresReport exportBrres(const Model& m, const Bytes& entryData, const std::string& path, const BrresOptions& opt = {});

// Several models in one BRRES (e.g. a Pokemon and its shiny form): one MDL0 each,
// textures shared when identical (renamed when only the name clashes), and a later
// model's animations only when they differ from the first model's.
struct BrresModel {
    const Model* model = nullptr;
    const Bytes* src = nullptr;   // entry data the model was read from
    std::string name;             // MDL0 name
};
// Standalone Brawl texture files (.tex0, and .plt0 for paletted textures), as BrawlBox /
// BrawlCrate export them: the original GX texture data, mip levels and palette, no re-encoding.
struct Tex0File {
    std::string name;          // TEX0 / PLT0 name (as in the BRRES export)
    std::string extension;     // ".tex0" or ".plt0"
    std::vector<int> images;   // model images with this data
    Bytes data;
};
std::vector<Tex0File> exportTex0Files(const Model& m, const Bytes& entryData, const BrresOptions& opt = {});

BrresReport exportBrresMulti(const std::vector<BrresModel>& models, const std::string& path, const BrresOptions& opt = {});

}  // namespace fv
