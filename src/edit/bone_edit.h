// Skeleton editing: add, duplicate, rename and remove bones.
//
// Every operation rewrites the entry's own bytes (the HSD .dat inside a
// Colosseum / XD PKX, or a Battle Revolution SDR), so after re-parsing the
// viewer, every exporter and the saved .fsys all see the same edited model.
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv {

enum class ModelFormat { Pkx, Dat, Sdr };

enum class RemoveMode {
    MoveToParent,  // parts and child bones move to the parent; children keep their animation (baked)
    DeleteParts,   // triangles weighted only to the bone are deleted; children still move to the parent
};

struct BoneEditResult {
    std::string message;                 // one line describing what happened
    std::vector<std::string> warnings;   // things the user should know about
    std::string newBoneName;             // added / duplicated bone (select it after re-parse)
};

struct BoneEdit {
    enum class Op { Rename, Add, Duplicate, Remove, InsertParent, Move, Reorder } op = Op::Rename;
    int bone = -1;              // target (Add: parent; InsertParent: the bone that gets a new parent)
    std::string name;           // Rename / Add / Duplicate (empty: "<name>_copy")
    Vec3 trans, rot, scale{1, 1, 1};  // Add / InsertParent: rest pose relative to the (old) parent (rot in radians)
    bool atBone = false;        // InsertParent: put the new parent at the bone's own rest position
    bool withChildren = false;  // Duplicate
    int newParent = -1;         // Move: the bone (with everything below it) goes under this bone
    int delta = 0;              // Reorder: -1 moves the bone up among its siblings, +1 down
    RemoveMode mode = RemoveMode::MoveToParent;
};

// Applies `edit` to `bytes` (the whole decompressed entry). `model` must be
// the model parsed from these bytes. Throws FormatError when the edit cannot
// be represented; on error `bytes` is left unchanged.
BoneEditResult applyBoneEdit(Bytes& bytes, ModelFormat fmt, Game game, const Model& model, const BoneEdit& edit);

// Bone lookup by index ("12") or exact name; -1 if not found.
int findBone(const Model& m, const std::string& key);

// ---- format back ends (bone_edit_hsd.cpp / bone_edit_sdr.cpp)
// `dat` is a standalone DAT file; `dataBase` is the absolute offset of its
// data section inside the bytes the model was parsed from.
BoneEditResult hsdBoneEdit(Bytes& dat, size_t dataBase, const Model& model, const BoneEdit& edit);
BoneEditResult sdrBoneEdit(Bytes& sdr, const Model& model, const BoneEdit& edit);

}  // namespace fv
