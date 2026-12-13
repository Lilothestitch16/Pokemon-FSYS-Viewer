// CHR0 version 4 animation writer (Super Smash Bros. Brawl).
//
// Reference: BrawlLib's AnimationConverter (BrawlLib/SSBB/ResourceNodes/Animations/)
// and the CHR0v4_3 / CHR0Entry layouts in BrawlLib/SSBB/Types/CHR0.cs.
//
//   0x00  BRESCommonHeader "CHR0" | dataLength | version(4) | bresOffset
//   0x10  dataOffset (group, relative to header) | stringOffset | origPathOffset
//   0x1C  numFrames u16 | numEntries u16 | loop i32 | scalingRule i32
//   0x28  ResourceGroup (0x18) + CHR0Entry table
//         CHR0Entry: stringOffset i32 | code u32 | 9 x i32 (Sx,Sy,Sz,Rx,Ry,Rz,Tx,Ty,Tz)
//         each slot is a fixed float or a relative offset to a keyframe block.
//
// Keyframe blocks: I4 / I6 / I12 / L1 / L4 exactly as AnimationConverter encodes
// them; every curve is resampled to one key per integer frame so nothing is lost
// to interpolation.
#pragma once
#include <string>

#include "scene/scene.h"
#include "util/binary.h"

namespace fv {

struct Chr0Options {
    std::string name;          // resource name
    int frameCount = -1;       // override the frame count (-1 = from the animation)
    bool loop = true;
    bool useModelScale = false;
    bool useModelRot = false;
    bool useModelTrans = false;
    std::vector<std::string> warnings;
};

// Serialises one animation as a standalone CHR0 resource.
Bytes writeChr0(const Model& model, const Animation& anim, const Chr0Options& opt);

// Serialises every animation of the model into one BRRES file (one CHR0 each).
Bytes writeChr0Brres(const Model& model, const Chr0Options& opt);

}  // namespace fv
