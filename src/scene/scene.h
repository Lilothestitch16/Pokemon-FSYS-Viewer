// Format-independent scene representation shared by the HSD (Colosseum / XD)
// and SDR (Battle Revolution) loaders, the renderer, the editor and exporters.
//
// Editing model: every editable value carries the byte offset of its source
// inside the decompressed archive entry. Edits patch those bytes in place and
// the model is re-parsed, so on-disk structure sizes never change and saving
// is always a faithful re-pack.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "formats/fsys.h"
#include "util/vmath.h"

namespace fv {

enum class FieldType { U8, S8, U16, S16, U32, Hex16, Hex32, F32, RGBA8, RGB8, Angle };

struct Field {
    std::string label;
    FieldType type = FieldType::U32;
    size_t offset = 0;  // absolute offset in entry data
    std::string tip;
    bool readOnly = false;
    bool noMerge = false;         // unknown meaning, differs between otherwise identical copies
    uint32_t mergeMask = 0;       // non-zero: only these bits are compared when merging, and only
                                  // these bits are copied to the mirrors (the others keep their value)
    std::vector<size_t> mirrors;  // merged duplicates: the same value at these offsets too
};
using Fields = std::vector<Field>;

// ------------------------------------------------------------------ skeleton
enum class BoneKind { HsdJoint, SdrNull, SdrJoint, SdrMesh, SdrOther };

struct Bone {
    std::string name;
    BoneKind kind = BoneKind::HsdJoint;
    uint32_t flags = 0;
    int sourceType = 0;
    int parent = -1;
    std::vector<int> children;

    Vec3 rot, scale{1, 1, 1}, trans;  // rest-pose local SRT (euler radians)
    bool useQuat = false;
    Vec4 quat{0, 0, 0, 1};

    bool hasJointOrient = false;  // SDR joints (Maya jointOrient)
    Vec3 jointOrient;
    bool hasPivots = false;       // SDR non-joint Maya pivots
    bool precomputedPivots = false;
    Vec3 scalePivot, scalePivotT, rotPivot, rotPivotT;

    bool hasInvBind = false;
    Mat4 invBind;
    bool hidden = false;

    size_t srcOffset = 0;
    size_t rotOffset = 0, scaleOffset = 0, transOffset = 0;  // for gizmo edits (0 = n/a)
    Fields fields;
};

// ----------------------------------------------------------------- materials
struct TevStage {
    int colorOp = 0, alphaOp = 0, colorBias = 0, alphaBias = 0, colorScale = 0, alphaScale = 0;
    int colorClamp = 1, alphaClamp = 1;
    int ca = 15, cb = 15, cc = 15, cd = 15, aa = 7, ab = 7, ac = 7, ad = 7;
    Vec4 konst, tev0, tev1;
    uint32_t active = 0;
};

enum ColorOp { COP_NONE, COP_ALPHA_MASK, COP_RGB_MASK, COP_BLEND, COP_MODULATE, COP_REPLACE, COP_PASS, COP_ADD, COP_SUB };
enum AlphaOp { AOP_NONE, AOP_ALPHA_MASK, AOP_BLEND, AOP_MODULATE, AOP_REPLACE, AOP_PASS, AOP_ADD, AOP_SUB };
enum CoordType { COORD_UV, COORD_REFLECTION, COORD_HIGHLIGHT, COORD_SHADOW, COORD_TOON, COORD_GRADATION };

struct TexLayer {
    std::string name;
    int image = -1;
    int texMapId = 0;
    int wrapS = 1, wrapT = 1;  // 0 clamp, 1 repeat, 2 mirror
    int coordType = COORD_UV;
    int uvSet = 0;
    int colorOp = COP_MODULATE, alphaOp = AOP_MODULATE;
    float blend = 1.f;
    bool lmDiffuse = true, lmSpecular = false, lmAmbient = false, lmExt = false, bump = false;
    Vec3 scale{1, 1, 1}, rot, trans;
    int repeatS = 1, repeatT = 1;
    int magFilter = 1;
    int texGenSrc = 4;          // GXTexGenSrc (4 = TEX0, 1 = NRM ...)
    Vec2 sdrScale{1, 1};        // SDR per-slot UV scale
    bool hasTev = false;
    TevStage tev;
    uint32_t flags = 0;
    size_t srcOffset = 0;
    Fields fields;
    Mat4 uvMatrix() const;  // HSD style texture matrix
};

struct Material {
    std::string name;
    Vec4 ambient{0.5f, 0.5f, 0.5f, 1}, diffuse{1, 1, 1, 1}, specular{1, 1, 1, 1};
    float alpha = 1.f, shininess = 50.f;
    uint32_t renderFlags = 0;
    bool lighting = true, useDiffuse = true, useSpecular = false, useConstant = false;
    bool useVertexColor = false, xlu = false, zUpdate = true;
    // PBR translucency: why the material is drawn in the XLU pass
    bool generatedName = false;     // listed name made up by the loader (not compared when merging)
    bool alphaFromTexture = false;  // the base texture has transparent texels
    bool alphaCutout = false;       // ...only fully transparent / opaque ones (alpha test, depth write kept)
    bool hasPE = false;
    int blendMode = 0, srcFactor = 4, dstFactor = 5, depthFunc = 3;
    int alphaComp0 = 7, alphaRef0 = 0, alphaOp = 0, alphaComp1 = 7, alphaRef1 = 0;
    uint8_t peFlags = 0;
    std::vector<TexLayer> layers;
    // Battle Revolution shading blocks (see formats/sdr.cpp)
    struct Sdr {
        bool valid = false;
        uint16_t flags = 0;
        int emisMask = -1, emisMap = -1, specMask = -1, specMap = -1;  // texture slot indices
        Vec4 emisColor, specColor;
        float unk68 = 0;
    } sdr;
    size_t srcOffset = 0;
    Fields fields;
};

// ------------------------------------------------------------------ textures
struct Image {
    std::string name;
    int width = 0, height = 0;
    int format = 0;          // GX format id
    int palFormat = -1;
    int mipLevels = 1;
    size_t dataOffset = 0;   // absolute offset of level 0 in entry data
    size_t dataCapacity = 0; // bytes available for all levels
    size_t palOffset = 0;
    size_t palCount = 0;
    std::vector<uint8_t> rgba;
    size_t srcOffset = 0;
    Fields fields;
};

// --------------------------------------------------------------------- meshes
struct Vertex {
    Vec3 pos, nrm;
    Vec2 uv[4];
    Vec4 color{1, 1, 1, 1};
    int nInf = 0;
    int bone[4] = {0, 0, 0, 0};
    float weight[4] = {0, 0, 0, 0};
    bool rigid = true;  // rigid: pos is local to bone[0]; else bind-space skin
};

struct MorphTarget {
    std::string name;
    std::vector<Vec3> pos, nrm;  // absolute values per vertex
};

struct Mesh {
    std::string name;
    int material = -1;
    int ownerBone = -1;
    int preBone = -1;       // extra parent transform applied before skinning
    Mat4 preMatrix;         // rest-pose value of meshPreMatrix() (set by computeBounds)
    std::vector<Vertex> verts;
    std::vector<uint32_t> indices;  // triangle list
    std::vector<MorphTarget> morphs;
    int cull = 0;           // 0 none, 1 back, 2 front, 3 all
    int uvCount = 0;
    bool hasColor = false;
    bool visible = true;
    size_t srcOffset = 0;
    std::string attribs;    // human readable vertex format
    Fields fields;
};

// ---------------------------------------------------------------- animation
enum Channel {
    CH_ROTX, CH_ROTY, CH_ROTZ, CH_TRAX, CH_TRAY, CH_TRAZ, CH_SCAX, CH_SCAY, CH_SCAZ,
    CH_QUATX, CH_QUATY, CH_QUATZ, CH_QUATW, CH_COUNT
};
const char* channelName(int ch);

enum class CurveKind { HsdFobj, SdrHermite };

struct Key {
    float frame = 0, value = 0, tanIn = 0, tanOut = 0;
    int op = 2;  // HSD: 1 con 2 lin 3 spl0 4 spl 5 slp 6 key ; SDR: 0 const 1 lin 2 hermite
};

struct Curve {
    int channel = 0;
    CurveKind kind = CurveKind::HsdFobj;
    std::vector<Key> keys;
    float startFrame = 0;
    // in-place value editing
    std::vector<size_t> valueOffsets;  // per key (SIZE_MAX if not writable)
    int valueFormat = 0;               // HSD: 0 f32 0x20 s16 0x40 u16 0x60 s8 0x80 u8 ; SDR type id
    float valueScale = 1.f;
    bool littleEndian = false;
    std::string desc;
    std::vector<Curve> mirrors;        // merged duplicates: key edits are written to these too
    float evaluate(float frame) const;
    float endFrame() const { return keys.empty() ? 0 : keys.back().frame; }
};

struct BoneTrack { int bone = -1; std::vector<Curve> curves; };

// HSD texture-animation (blinking eyes, scrolling UVs)
// TC_COLR..TC_COLA: per-layer colour (PBR material curves; for the emission map it scales the emission colour)
enum TexChannel { TC_TIMG = 1, TC_TRAU, TC_TRAV, TC_SCAU, TC_SCAV, TC_ROTX, TC_ROTY, TC_ROTZ, TC_BLEND, TC_COLR, TC_COLG, TC_COLB, TC_COLA };
struct TexTrack {
    int material = -1, layer = -1;
    std::vector<int> images;  // image indices for TIMG
    std::vector<std::pair<int, Curve>> curves;  // (TexChannel, curve)
};
// HSD material color animation
enum MatChannel { MC_AMB_R = 1, MC_AMB_G, MC_AMB_B, MC_DIF_R, MC_DIF_G, MC_DIF_B, MC_SPC_R, MC_SPC_G, MC_SPC_B, MC_ALPHA };
struct MatTrack { int material = -1; std::vector<std::pair<int, Curve>> curves; };
struct MorphTrack { int mesh = -1; Curve blend; };

struct Animation {
    std::string name;
    float frameCount = 0;
    float startFrame = 0;
    float fps = 60.f;
    bool loop = true;
    std::vector<BoneTrack> bones;
    std::vector<MatTrack> mats;
    std::vector<TexTrack> texs;
    std::vector<MorphTrack> morphs;
    size_t srcOffset = 0;
    Fields fields;
};

// --------------------------------------------------------------------- model
struct Model {
    std::string name;
    Game game = Game::Unknown;
    std::string container;  // "PKX (Colosseum)", "SDR", ...
    std::vector<Bone> bones;
    std::vector<Mesh> meshes;
    std::vector<Material> materials;
    std::vector<Image> images;
    std::vector<Animation> anims;
    std::vector<std::pair<std::string, Fields>> extraFields;  // container headers etc.
    std::vector<std::string> notes;  // parse diagnostics

    bool hasShiny = false;
    int shinySwizzle[4] = {0, 1, 2, 3};
    Vec4 shinyColor{0.5f, 0.5f, 0.5f, 0.5f};

    Vec3 bboxMin, bboxMax;
    void computeBounds();
    // Merges materials (and textures) that are identical in every respect;
    // their fields then write to every copy. Returns the number merged.
    int mergeDuplicates(const Bytes& entry);
};

// ------------------------------------------------------------- pose / skinning
struct LayerState { int image = -1; Vec3 uvTrans, uvScale{1, 1, 1}, uvRot; Vec4 color{1, 1, 1, 1}; bool animated = false; };
struct MaterialState { Vec4 ambient, diffuse, specular; float alpha = 1; std::vector<LayerState> layers; };

struct Pose {
    std::vector<Mat4> local, world, skin;  // skin = world * invBind
    std::vector<float> morph;              // per mesh blend value
    std::vector<MaterialState> mats;
};

Mat4 boneLocal(const Bone& b, const Vec3& r, const Vec3& s, const Vec3& t, const Vec4* quat);
void restPose(const Model& m, Pose& p);
// Envelope meshes whose owner joint is not a skeleton root are moved into the
// skeleton's space first (sysdolphin _HSD_mkEnvelopeModelNodeMtx): with x the
// nearest ancestor-or-self joint flagged SKELETON / SKELETON_ROOT,
//   x == owner        -> inverse(owner envelope matrix)  (= owner bind matrix)
//   x is SKELETON_ROOT -> inverse(x world) * owner world  (current pose)
//   otherwise          -> inverse(x world * x envelope) * owner world
Mat4 meshPreMatrix(const Model& m, const Mesh& mesh, const Pose& p);
// The bind ("T") pose the meshes were modelled in; false if the model has no
// inverse bind matrices (then tPose() equals restPose()).
bool hasTPose(const Model& m);
void tPose(const Model& m, Pose& p);
void evaluatePose(const Model& m, const Animation* anim, float frame, Pose& p);
void skinMesh(const Model& m, const Mesh& mesh, const Pose& p, std::vector<Vec3>& pos, std::vector<Vec3>& nrm);

}  // namespace fv
