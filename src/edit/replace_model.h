// Replacing a game model's geometry with an imported model (SMD, DAE, FBX,
// glTF / GLB, PMX).
//
// The game skeleton stays. Imported bones are matched to game bones by name
// (Blender's ".001" suffixes ignored; an unmatched bone uses its nearest
// matched ancestor), vertices are re-bound to the game's bind pose, and every
// imported mesh is written as new native geometry:
//   Battle Revolution (SDR): per mesh node a new vertex buffer (position +
//     normal), UV layer, weight table (single-bone runs, two-bone runs, 3-4
//     bone extras) and a chain of triangle parts, one per material; the mesh
//     node's bounding box is updated. Meshes named "<mesh node> part N" go to
//     that mesh node, the others to the largest one.
//   Colosseum / XD (HSD): a new DOBJ per material on the joint that owned the
//     largest envelope mesh, each with POBJs of at most 10 envelopes (vertex
//     arrays: position, normal, colour, UV; PNMTXIDX display lists).
// Materials are the game's: an imported material is matched by name, else by
// the mesh name's original part, else the first material. With `textures`, a
// matched material's base texture is re-encoded from the imported image when
// the image differs.
#pragma once
#include <string>
#include <vector>

#include "scene/document.h"

namespace fv {

struct ReplaceOptions {
    bool textures = true;      // re-encode changed base textures into the game's
    bool alsoMatching = true;  // also replace the geometry of entries with the same skeleton (PBR shiny model)
};

struct ReplaceReport {
    int meshes = 0;
    size_t vertices = 0, triangles = 0;
    int texturesReplaced = 0;
    float maxError = 0;  // largest distance between the converted vertices and the re-read game T-pose
    std::vector<int> entries;
    std::vector<std::string> notes;
};

// Throws FormatError; the document is unchanged then.
ReplaceReport replaceModel(Document& doc, int entry, const Model& imported, const ReplaceOptions& opt = {});

}  // namespace fv
