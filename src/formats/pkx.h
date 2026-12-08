// PKX battle-model container (Colosseum / XD): header, embedded HSD .dat,
// optional GPT1 particle block and the animation metadata table.
#pragma once
#include "scene/scene.h"

namespace fv {

struct PkxInfo {
    bool valid = false;
    bool isXD = false;
    size_t datOffset = 0;
    size_t datSize = 0;
    size_t gpt1Offset = 0, gpt1Size = 0;
    size_t animTable = 0;
    int animCount = 0;
};

PkxInfo probePkx(const Bytes& data, Game hint);
// Parses the PKX and its DAT into `model` (adds container fields).
void loadPkx(const Bytes& data, Game hint, Model& model);

}  // namespace fv
