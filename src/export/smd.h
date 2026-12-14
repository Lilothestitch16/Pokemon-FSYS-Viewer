// Valve SMD (Studiomdl Data) export: a reference SMD with the skeleton and
// the skinned triangles, plus one animation SMD per animation.
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv {

struct SmdOptions {
    bool tpose = true;        // reference skeleton in the T-pose (false: the game's rest pose)
    int anim = -1;            // -1: every animation, -2: none, N: only animation N
    float scale = 1.f;        // uniform scale applied to positions
    bool zUp = true;          // convert to Source's Z-up (false: keep the game's Y-up)
    int maxWeights = 4;       // influences per vertex (studiomdl uses 3)
    bool hiddenMeshes = true; // keep hidden meshes
};

// Writes <path> (reference), <stem>_<animation>.smd and <stem>_textures/*.png.
// Returns every file written. `notes` receives warnings (dropped scale, weights).
std::vector<std::string> exportSmd(const Model& m, const std::string& path, const SmdOptions& opt = {},
                                   std::vector<std::string>* notes = nullptr);

}  // namespace fv
