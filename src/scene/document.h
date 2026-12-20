// An opened file (FSYS archive or a loose PKX / DAT / SDR) plus the models
// parsed from its entries, and every editing operation the tool supports.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "edit/bone_edit.h"
#include "formats/fsys.h"
#include "scene/scene.h"

namespace fv {

enum class EntryKind { None, Pkx, Dat, Sdr, Imported };

struct EntryModel {
    int entry = -1;
    EntryKind kind = EntryKind::None;
    std::unique_ptr<Model> model;
    std::string error;
};

class Document {
public:
    static std::unique_ptr<Document> open(const std::string& path);

    std::string path;
    bool isArchive = true;
    bool imported = false;  // an SMD / DAE / FBX / glTF / GLB / PMX file (view and export only)
    std::vector<std::string> importNotes;
    Game game = Game::Unknown;
    Fsys fsys;
    std::vector<EntryModel> models;  // one per FSYS entry
    bool dirty = false;

    Bytes& entryData(int e) { return fsys.entries[e].data; }
    const char* entryLabel(int e) const;
    void reparse(int e);
    void save(const std::string& outPath);

    // ---- edits (all patch entry bytes in place, then re-parse) ----
    double readField(int e, const Field& f) const;
    void writeField(int e, const Field& f, double value);  // scalar types
    void writeColor(int e, const Field& f, const float rgba[4]);
    void readColor(int e, const Field& f, float rgba[4]) const;
    // Encode RGBA into the image's original GX format (resized to fit) and
    // rebuild its mip chain.
    void replaceImage(int e, int image, const std::vector<uint8_t>& rgba, int w, int h, bool keepPalette = false);
    bool setKeyValue(int e, const Curve& c, size_t key, float value);
    void replaceEntry(int e, const Bytes& raw);
    void setBoneRest(int e, int bone, const Vec3& r, const Vec3& s, const Vec3& t);

    // ---- skeleton edits (resize the entry; see edit/bone_edit.h). Throws on
    // error and leaves the entry unchanged.
    // With alsoMatching the same edit is applied to every other model entry
    // with an identical skeleton (e.g. the normal and shiny PBR models).
    BoneEditResult editBones(int e, const BoneEdit& edit, bool alsoMatching = false);
    std::vector<int> matchingSkeletons(int e) const;
};

}  // namespace fv
