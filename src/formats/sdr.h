// Pokemon Battle Revolution model loader (".sdr" style model packages found
// as entries of PBR FSYS archives). Layout knowledge follows bgsamm's
// pbr-models-import-export research plus verification against game files.
#pragma once
#include "scene/scene.h"

namespace fv {

bool looksLikeSdr(const Bytes& data);
void loadSdr(const Bytes& data, Model& model);
bool sdrWriteKeyValue(Bytes& data, const Curve& c, size_t keyIndex, float value);

}  // namespace fv
