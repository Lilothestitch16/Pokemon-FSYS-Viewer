// glTF 2.0 export, as .glb (binary, one file) or .gltf (JSON + .bin + PNGs, or
// everything embedded as data URIs): skeleton, skinned meshes with the game's
// normals, every UV layer and vertex colours, materials with embedded
// textures, morph targets for the game's shape targets, and animations.
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv {

struct GlbOptions {
    bool tpose = true;          // bind pose and skeleton in the T-pose (false: the game's rest pose)
    int anim = -1;              // -1: every animation, -2: none, N: only animation N
    float scale = 1.f;          // uniform scale applied to positions and translations
    bool hiddenMeshes = true;   // keep hidden meshes (flagged in extras and with KHR_node_visibility)
    bool embed = false;         // .gltf only: buffer and textures as base64 data URIs instead of side files
};

// The extension picks the form: .gltf writes <stem>.gltf, <stem>.bin and
// <stem>_textures/*.png (or one file with embed); anything else a .glb with the
// textures inside. Returns every file written.
std::vector<std::string> exportGlb(const Model& m, const std::string& path, const GlbOptions& opt = {});

}  // namespace fv
