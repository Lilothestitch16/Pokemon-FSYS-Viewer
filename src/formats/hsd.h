// HAL Sysdolphin (HSD) .dat scene loader used by Pokemon Colosseum and XD
// battle models (embedded inside PKX containers).
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv {

struct HsdRoot {
    std::string name;
    size_t offset;  // absolute
};

// Parse the DAT that starts at `datOffset` inside `data` and append its
// skeleton, meshes, materials, textures and animations to `model`.
void loadHsd(const Bytes& data, size_t datOffset, Model& model, const std::vector<std::string>& animNames = {});

// Lists the public symbols of a DAT (for the inspector).
std::vector<HsdRoot> hsdRoots(const Bytes& data, size_t datOffset);

// Re-encodes the FOBJ value of a single key in place (same value format and
// size), used by the curve editor. Returns false if the key is not writable.
bool hsdWriteKeyValue(Bytes& data, const Curve& c, size_t keyIndex, float value);

}  // namespace fv
