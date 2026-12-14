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
    std::vector<std::string> warnings;
};

BrresReport exportBrres(const Model& m, const Bytes& entryData, const std::string& path, const BrresOptions& opt = {});

}  // namespace fv
