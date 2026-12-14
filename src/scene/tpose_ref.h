// Reference T-poses.
//
// tPose() places every bone that has an inverse bind matrix exactly at its
// inverse, which is the pose the game skinned the meshes in. Bones without
// one (controllers such as 'center', 'dialga_cont' or 'cont_hip', effect
// points, helpers) have no recorded T-pose; by default they keep their rest
// offset from their parent. A reference skeleton (a COLLADA file of the same
// model in its T-pose) supplies their offsets instead.
//
// fsysview ships references for Dialga, Palkia, Giratina, Cresselia, Uxie
// (yuxie), Mesprit (emrit), Azelf (agnome), Darkrai and Arceus; a model uses
// the reference whose joint names match its bones. Any other .dae can be
// loaded as the reference with setTPoseReference().
#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "util/vmath.h"

namespace fv {

struct Model;

struct TPoseRef {
    std::string name;    // model name ("dialga") or file name
    std::string source;  // "built-in" or the file path
    std::vector<std::pair<std::string, Mat4>> joints;  // joint name -> world matrix
    const Mat4* find(const std::string& joint) const;
};

const std::vector<TPoseRef>& builtinTPoseRefs();

// Reads the joint hierarchy of a COLLADA file (<node type="JOINT"> with
// <matrix> or translate/rotate/scale). Throws FormatError.
TPoseRef loadTPoseRefDae(const std::string& path);

// The reference a model uses: the user reference if one is set and matches,
// otherwise the best matching built-in one (at least 90% of the model's bone
// names found), or nullptr.
const TPoseRef* tPoseRefFor(const Model& m);

// User reference (applies to every model whose bones it matches); nullptr clears it.
void setTPoseReference(std::shared_ptr<TPoseRef> ref);
const TPoseRef* userTPoseReference();
// Built-in references on/off (default on).
void setBuiltinTPoseRefs(bool on);
bool builtinTPoseRefsEnabled();

// Fraction of the model's bones found in the reference (0..1).
float tPoseRefMatch(const Model& m, const TPoseRef& r);

}  // namespace fv
