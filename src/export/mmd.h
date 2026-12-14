// MikuMikuDance export: PMX 2.0 model + MikuMikuEffect shaders (.fx, one per
// material, compiled from the decompiled TEV programs) + an effect-mapping
// file (.emd) that assigns each material its .fx.
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv {

struct MmdOptions {
    bool tpose = true;          // bind pose: T-pose (false: the game's rest pose)
    float scale = 1.f;          // game units -> MMD units
    bool effects = true;        // write the MME shaders and <stem>.emd
    bool fxPerMaterial = false; // false: one fx/<stem>_all.fx (techniques per Subset), Obj = fx\<stem>_all.fx
                                // true: <stem>_fx/<material>.fx, Obj[n] = ... per material
    bool hiddenMeshes = true;   // keep hidden meshes (alpha 0, with a "show" material morph)
    std::string comment;        // extra model comment
};

// Writes <path> (.pmx), <stem>_tex/*.png, fx/<stem>_all.fx (or <stem>_fx/*.fx) and <stem>.emd.
// Returns every file written.
std::vector<std::string> exportPmx(const Model& m, const std::string& path, const MmdOptions& opt = {});

}  // namespace fv
