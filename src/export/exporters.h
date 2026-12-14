#pragma once
#include <string>

#include "scene/scene.h"

namespace fv {

// Writes every image as <dir>/<prefix><name>.png ; returns count written.
int exportTextures(const Model& m, const std::string& dir, const std::string& prefix = "");
// Wavefront OBJ + MTL + PNGs of the rest pose (or a frame of an animation).
// tpose: without an animation, export the bind (T) pose instead of the rest pose
void exportObj(const Model& m, const std::string& objPath, const Animation* anim = nullptr, float frame = 0, bool tpose = true);
// Binary glTF 2.0 with skeleton, skin weights, materials, embedded textures
// and all skeletal animations (sampled at the animation's frame rate).
// tpose: the T-pose becomes the glTF default (node) pose; meshes are always
// bound in the T-pose so skinning matches the game for every pose
void exportGltf(const Model& m, const std::string& glbPath, bool withAnimations = true, bool tpose = true);
// Plain-text dump of the scene structure.
std::string describeModel(const Model& m, bool verbose);

}  // namespace fv
