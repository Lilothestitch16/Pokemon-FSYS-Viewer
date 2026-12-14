// COLLADA 1.4.1 (.dae) export: skeleton, skinned meshes (positions, normals,
// every UV layer, vertex colours), materials with their textures, and
// skeletal animations.
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv {

struct DaeOptions {
    bool tpose = true;      // joint nodes in the T-pose (false: the game's rest pose; skinning is the same)
    int anim = -1;          // >= 0: add this animation to the file
    bool allAnims = false;  // also write <stem>_<animation>.dae for every animation
    float scale = 1.f;      // uniform scale applied to positions and translations
};

// Writes <path> plus <stem>_textures/*.png. Returns every file written.
std::vector<std::string> exportDae(const Model& m, const std::string& path, const DaeOptions& opt = {});

}  // namespace fv
