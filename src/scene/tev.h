// Shader decompiler.
//
// GameCube / Wii hardware has no programmable pixel shaders: each material's
// "shader" is a program for the TEV (texture environment) unit, built at
// runtime by the game engine from the material data.
//
//  * Colosseum / XD use HAL's sysdolphin library. buildHsd() is a port of
//    MObjMakeTExp / TObjMakeTExp / MakeColorGenTExp (sysdolphin mobj.c and
//    tobj.c, as decompiled by the doldecomp/melee project). It produces the
//    same TEV expression graph the game builds for the material.
//  * Battle Revolution uses Genius Sonority's own engine. buildSdr()
//    reconstructs its stage program from the SDR material's shading blocks
//    (base texture, emission layer, specular / env-map layer).
//
// A Program can be printed as a GX-style TEV stage listing and compiled to
// GLSL that the renderer uses for that material.
#pragma once
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv::tev {

enum class Src { Zero, Tex, Ras, Node, Const };
enum class Sel { Zero, One, Half, RGB, A, X };  // X = scalar constant

struct In {
    Sel sel = Sel::Zero;
    Src src = Src::Zero;
    int idx = -1;
};

enum class ConstId {
    MatAmbient, MatDiffuse, MatSpecular, MatAlpha, LayerBlend,
    Konst, KonstR, KonstG, KonstB, KonstA, Reg0, Reg0A, Reg1, Reg1A,
    SdrEmission, One
};

struct Const {
    ConstId id;
    int layer = -1;
    bool scalar = false;
};

struct Stage {
    int tex = -1;  // material layer sampled by this stage (GX tev order texmap)
    int ras = -1;  // 0 = COLOR0A0 (diffuse lighting), 1 = COLOR1A1 (specular)
    bool colorSet = false, alphaSet = false;
    In c[4], a[4];
    int cop = 0, cbias = 0, cscale = 0, aop = 0, abias = 0, ascale = 0;
    bool cclamp = true, aclamp = true;
    std::string comment;
};

enum class CoordKind { UV, Reflection, Highlight, Toon };
struct TexGen {
    int layer = -1;
    CoordKind kind = CoordKind::UV;
    int uvSet = 0;
};

enum class RasMode { White, Lit, Vertex, VertexLit };

struct Program {
    std::string engine;                // "sysdolphin TExp" / "GS SDR"
    std::vector<Stage> stages;
    std::vector<Const> consts;
    std::vector<TexGen> texgens;       // one per sampled layer
    std::vector<int> order;            // reachable stages, dependency order
    int root = -1;
    RasMode ras0 = RasMode::White;
    bool ras0VertexAlpha = false;
    bool usesRas1 = false;
    std::vector<std::string> notes;

    std::string listing(const Model& m, const Material* mat) const;
    std::string glsl() const;  // fragment shader source
};

// MikuMikuEffect (.fx, HLSL / Direct3D 9 effect) version of a program, for the
// PMX export. Constants and texture matrices are baked; lighting follows the
// MMD light (its colour scales fsysview's default light).
struct MmeOptions {
    std::string title;                  // header comment
    std::vector<std::string> texPath;   // per material layer: texture path relative to the .fx ("" = none)
    bool alphaTest = false;
    int comp0 = 7, comp1 = 7, op = 0;   // GX alpha compare
    float ref0 = 0, ref1 = 0;           // 0..1
    float baseAlpha = 1;                // PMX diffuse alpha the material was written with
    std::string passStates;             // render states for the pass (blend, z)
    bool keepMarkers = false;           // keep the //@@ section markers (for mmeCombined)
};
std::string mmeEffect(const Program& p, const Model& m, const Material& mat, const MmeOptions& o);

// One .fx for a whole model (like an MME "*_all.fx"): every material's shader,
// renamed, with techniques picked by `string Subset` (PMX material numbers).
struct MmePart {
    std::string name;        // game material
    std::string effect;      // mmeEffect(..., keepMarkers = true)
    std::string subsets;     // "0,3"
    std::string passStates;
};
std::string mmeCombined(const std::string& title, const std::vector<MmePart>& parts);

Program buildHsd(const Model& m, const Material& mat);
Program buildSdr(const Model& m, const Material& mat);
Program buildDefault();
Program build(const Model& m, const Material* mat);

// Value of a constant for the current material state (animated colours).
Vec4 constValue(const Const& c, const Material& mat, const MaterialState* st);

// 3x4 texture-generation matrix for a layer (stored as Mat4 rows 0..2).
Mat4 texGenMatrix(const Program& p, const TexGen& g, const Material& mat, const MaterialState* st,
                  const Vec3& lightDirView);

const char* vertexShaderSource();

}  // namespace fv::tev
