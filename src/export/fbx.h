// FBX export (binary FBX 7.4, the version Blender, 3ds Max, Maya, Unity and
// Unreal all read): skeleton (LimbNode models), skinned meshes with the
// game's normals, every UV layer and vertex colours, materials with their
// textures (embedded and as PNG files next to the .fbx), blend shapes for the
// game's shape targets, a bind pose, and the animations as animation stacks.
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv {

struct FbxOptions {
    bool tpose = true;           // skeleton and bind pose in the T-pose (false: the game's rest pose)
    int anim = -1;               // -1: every animation (one stack each), -2: none, N: only animation N
    float scale = 1.f;           // uniform scale applied to positions and translations
    bool embedTextures = true;   // also store the PNGs inside the .fbx
    bool hiddenMeshes = true;    // keep hidden meshes (marked invisible)
};

// Writes <path> plus <stem>_textures/*.png. Returns every file written.
std::vector<std::string> exportFbx(const Model& m, const std::string& path, const FbxOptions& opt = {});

}  // namespace fv
