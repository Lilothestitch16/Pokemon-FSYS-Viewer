// PMX 2.0 writer (MikuMikuDance) with MikuMikuEffect shaders.
//
// PMX layout written (little-endian, text UTF-16LE):
//   "PMX " f32 2.0, u8 8, globals {encoding 0, additional UVs 3, index sizes
//   vertex/texture/material/bone/morph/rigid}, model name/English name/
//   comment/English comment, then vertices, faces, textures, materials,
//   bones, morphs, display frames, rigid bodies (0) and joints (0).
//
// Conversion: MMD is left-handed (x right, y up, z into the screen) and its
// models face -z: positions and normals are mirrored in z (x, y, -z), which
// also turns the game's clockwise front faces into the clockwise front faces
// Direct3D expects, so the triangle order is kept. UVs keep the GX origin
// (top-left), which is also Direct3D's.
//
// Vertices: position and normal in the bind pose (T-pose by default), UV0,
// additional UV1 = vertex colour, UV2 = (UV1.xy, UV2.xy), UV3 = (UV3.xy, 0, 0),
// weights BDEF1 / BDEF2 / BDEF4 (the four largest influences, renormalised).
// One PMX material per mesh (so MME subsets and the hidden-mesh morphs map to
// meshes); opaque meshes first, translucent ones after them.
// Bones: world position, parent, tail = first child, local axes from the bind
// pose; all rotatable, movable, visible and operable.
// Morphs: vertex morphs for the game's shape targets; a material morph
// "show <mesh>" for each hidden mesh (written with diffuse alpha 0).
// Display frames: Root, 表情 (morphs) and Bones.
//
// Effects: <stem>_fx/<material>.fx per game material, from tev::mmeEffect(),
// textures loaded from <stem>_tex/ by ResourceName; <stem>.emd (MME effect
// map: [Info] Version = 3, [Effect] Obj[subset] = path) assigns them, and MME
// loads it automatically for the model of the same name.
#include "export/mmd.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include "scene/tev.h"
#include "formats/fsys.h"
#include "util/binary.h"
#include "util/image_io.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

std::string fileSafe(const std::string& s) {
    std::string r;
    for (char c : s) r += (std::isalnum(uint8_t(c)) || c == '_' || c == '-' || c == '.') ? c : '_';
    return r.empty() ? "unnamed" : r;
}

struct Unique {
    std::set<std::string> used;
    std::string operator()(std::string s) {
        std::string b = s;
        for (int i = 2; used.count(s); ++i) s = b + "_" + std::to_string(i);
        used.insert(s);
        return s;
    }
};

struct W {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void i8(int8_t v) { b.push_back(uint8_t(v)); }
    void u16(uint16_t v) { u8(uint8_t(v)); u8(uint8_t(v >> 8)); }
    void i32(int32_t v) { for (int i = 0; i < 4; ++i) u8(uint8_t(uint32_t(v) >> (8 * i))); }
    void f(float v) { uint32_t u; std::memcpy(&u, &v, 4); i32(int32_t(u)); }
    void v2(float x, float y) { f(x); f(y); }
    void v3(const Vec3& v) { f(v.x); f(v.y); f(v.z); }
    void v4(float x, float y, float z, float w) { f(x); f(y); f(z); f(w); }
    void idx(int size, int v) {  // signed index (-1 = none)
        if (size == 1) i8(int8_t(v));
        else if (size == 2) u16(uint16_t(int16_t(v)));
        else i32(v);
    }
    void vidx(int size, uint32_t v) {  // unsigned vertex index
        if (size == 1) u8(uint8_t(v));
        else if (size == 2) u16(uint16_t(v));
        else i32(int32_t(v));
    }
    // UTF-8 -> UTF-16LE, prefixed with the byte length
    void text(const std::string& s) {
        std::vector<uint16_t> u;
        for (size_t i = 0; i < s.size();) {
            uint32_t c = uint8_t(s[i]);
            int n = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
            if (n) c &= (0x3F >> n);
            ++i;
            for (int k = 0; k < n && i < s.size(); ++k, ++i) c = (c << 6) | (uint8_t(s[i]) & 0x3F);
            if (c >= 0x10000) { c -= 0x10000; u.push_back(uint16_t(0xD800 + (c >> 10))); u.push_back(uint16_t(0xDC00 + (c & 0x3FF))); }
            else u.push_back(uint16_t(c));
        }
        i32(int32_t(u.size() * 2));
        for (uint16_t c : u) u16(c);
    }
};

int sidx(size_t count) { return count <= 127 ? 1 : count <= 32767 ? 2 : 4; }
int vsize(size_t count) { return count <= 255 ? 1 : count <= 65535 ? 2 : 4; }

Vec3 cv(const Vec3& p, float s) { return {p.x * s, p.y * s, -p.z * s}; }  // game -> MMD

const TexLayer* baseLayer(const Material& mt) {
    for (const TexLayer& l : mt.layers)
        if (l.image >= 0 && l.coordType == COORD_UV && l.colorOp != COP_NONE) return &l;
    return nullptr;
}
const TexLayer* sphereLayer(const Material& mt) {
    for (const TexLayer& l : mt.layers)
        if (l.image >= 0 && (l.coordType == COORD_REFLECTION || l.coordType == COORD_HIGHLIGHT) && l.colorOp != COP_NONE) return &l;
    return nullptr;
}

// Direct3D 9 render states and alpha test of a material (the renderer's pixel-engine rules)
void peFor(const Material& mt, tev::MmeOptions& o) {
    static const char* srcF[] = {"ZERO", "ONE", "DESTCOLOR", "INVDESTCOLOR", "SRCALPHA", "INVSRCALPHA", "DESTALPHA", "INVDESTALPHA"};
    static const char* dstF[] = {"ZERO", "ONE", "SRCCOLOR", "INVSRCCOLOR", "SRCALPHA", "INVSRCALPHA", "DESTALPHA", "INVDESTALPHA"};
    static const char* zf[] = {"NEVER", "LESS", "EQUAL", "LESSEQUAL", "GREATER", "NOTEQUAL", "GREATEREQUAL", "ALWAYS"};
    std::string s;
    if (mt.sdr.valid) {
        bool depthWrite = !mt.xlu || (mt.alpha >= 0.999f && mt.alphaCutout);
        s = mt.xlu ? "AlphaBlendEnable = TRUE; SrcBlend = SRCALPHA; DestBlend = INVSRCALPHA; " : "AlphaBlendEnable = FALSE; ";
        s += std::string("ZWriteEnable = ") + (depthWrite ? "TRUE;" : "FALSE;");
        if (mt.xlu) { o.alphaTest = true; o.comp0 = o.comp1 = 4; o.op = 0; o.ref0 = o.ref1 = 0; }
    } else if (mt.hasPE) {
        bool blend = mt.blendMode == 1 || mt.blendMode == 3, sub = mt.blendMode == 3;
        if (blend) {
            s = "AlphaBlendEnable = TRUE; ";
            s += sub ? "BlendOp = REVSUBTRACT; SrcBlend = ONE; DestBlend = ONE; "
                     : std::string("BlendOp = ADD; SrcBlend = ") + srcF[std::clamp(mt.srcFactor, 0, 7)] + "; DestBlend = " +
                           dstF[std::clamp(mt.dstFactor, 0, 7)] + "; ";
        } else {
            s = "AlphaBlendEnable = FALSE; ";
        }
        if (!(mt.peFlags & 1)) s += "ColorWriteEnable = 0; ";
        s += std::string("ZEnable = ") + ((mt.peFlags & 0x10) ? "TRUE" : "FALSE") + "; ZFunc = " + zf[std::clamp(mt.depthFunc, 0, 7)] +
             "; ZWriteEnable = " + ((mt.peFlags & 0x20) ? "TRUE;" : "FALSE;");
        o.comp0 = mt.alphaComp0; o.comp1 = mt.alphaComp1; o.op = mt.alphaOp;
        o.ref0 = mt.alphaRef0 / 255.f; o.ref1 = mt.alphaRef1 / 255.f;
        o.alphaTest = !(o.comp0 == 7 && o.comp1 == 7 && (o.op == 0 || o.op == 1));
    } else {
        uint32_t rf = mt.renderFlags;
        bool xlu = rf & (1u << 30), noZ = rf & (1u << 29);
        s = xlu ? "AlphaBlendEnable = TRUE; SrcBlend = SRCALPHA; DestBlend = INVSRCALPHA; " : "AlphaBlendEnable = FALSE; ";
        s += std::string("ZFunc = ") + ((rf & (1u << 27)) ? "ALWAYS" : "LESSEQUAL") + "; ZWriteEnable = " + (noZ ? "FALSE;" : "TRUE;");
        if (!noZ && xlu) { o.alphaTest = true; o.comp0 = o.comp1 = 4; o.op = 0; }
    }
    o.passStates = s;
}

bool meshHidden(const Model& m, const Mesh& me) {
    return !me.visible || (me.ownerBone >= 0 && m.bones[size_t(me.ownerBone)].hidden);
}
bool meshXlu(const Model& m, const Mesh& me) {
    if (me.material < 0) return false;
    const Material& mt = m.materials[size_t(me.material)];
    if (mt.sdr.valid) return mt.xlu;
    if (mt.hasPE) return mt.blendMode == 1 || mt.blendMode == 3;
    return mt.renderFlags & (1u << 30);
}

}  // namespace

std::vector<std::string> exportPmx(const Model& m, const std::string& path, const MmdOptions& opt) {
    fs::path p(path);
    fs::path dir = p.parent_path().empty() ? fs::path(".") : p.parent_path();
    fs::create_directories(dir);
    std::string stem = p.stem().string();
    std::string texDir = fileSafe(stem) + "_tex", fxDir = opt.fxPerMaterial ? fileSafe(stem) + "_fx" : std::string("fx");
    std::string allFx = fileSafe(stem) + "_all.fx";
    std::vector<std::string> written;
    const float S = opt.scale;

    Pose pose;
    if (opt.tpose) tPose(m, pose);
    else restPose(m, pose);

    // ---- textures
    fs::create_directories(dir / texDir);
    std::vector<std::string> texFile;
    {
        Unique u;
        for (const Image& im : m.images) {
            texFile.push_back(u(fileSafe(im.name)) + ".png");
            fs::path tp = dir / texDir / texFile.back();
            if (!im.rgba.empty() && writePng(tp.string(), im.rgba, im.width, im.height)) written.push_back(tp.string());
        }
    }

    // ---- mesh order: opaque first, translucent after
    std::vector<size_t> order;
    for (size_t i = 0; i < m.meshes.size(); ++i)
        if (!meshXlu(m, m.meshes[i]) && (opt.hiddenMeshes || !meshHidden(m, m.meshes[i]))) order.push_back(i);
    for (size_t i = 0; i < m.meshes.size(); ++i)
        if (meshXlu(m, m.meshes[i]) && (opt.hiddenMeshes || !meshHidden(m, m.meshes[i]))) order.push_back(i);

    // ---- vertices
    struct PV { Vec3 pos, nrm; Vec2 uv[4]; Vec4 col; int bone[4]; float w[4]; int n; };
    std::vector<PV> verts;
    std::vector<uint32_t> base(m.meshes.size(), 0);
    std::vector<std::vector<Vec3>> skinnedPos(m.meshes.size());
    for (size_t mi : order) {
        const Mesh& me = m.meshes[mi];
        std::vector<Vec3> pos, nrm;
        skinMesh(m, me, pose, pos, nrm);
        base[mi] = uint32_t(verts.size());
        for (size_t v = 0; v < me.verts.size(); ++v) {
            const Vertex& vx = me.verts[v];
            PV q{};
            q.pos = cv(pos[v], S);
            q.nrm = normalize(cv(nrm[v], 1.f));
            for (int k = 0; k < 4; ++k) q.uv[k] = vx.uv[k];
            q.col = me.hasColor ? vx.color : Vec4(1, 1, 1, 1);
            std::vector<std::pair<float, int>> inf;
            for (int j = 0; j < vx.nInf; ++j) {
                if (vx.weight[j] <= 0) continue;
                bool merged = false;
                for (auto& e : inf) if (e.second == vx.bone[j]) { e.first += vx.weight[j]; merged = true; }
                if (!merged) inf.emplace_back(vx.weight[j], vx.bone[j]);
            }
            if (inf.empty()) inf.emplace_back(1.f, std::max(0, me.ownerBone));
            std::sort(inf.begin(), inf.end(), [](auto& a, auto& b) { return a.first > b.first; });
            if (inf.size() > 4) inf.resize(4);
            float sum = 0;
            for (auto& e : inf) sum += e.first;
            q.n = int(inf.size());
            for (int k = 0; k < 4; ++k) {
                q.bone[k] = k < q.n ? inf[size_t(k)].second : 0;
                q.w[k] = k < q.n ? inf[size_t(k)].first / sum : 0.f;
            }
            verts.push_back(q);
        }
        skinnedPos[mi] = std::move(pos);
    }

    // ---- materials (one per mesh)
    struct PM { size_t mesh; std::string name, en; bool hidden; float alpha; };
    std::vector<PM> mats;
    {
        Unique u;
        for (size_t mi : order) {
            const Mesh& me = m.meshes[mi];
            std::string n = me.material >= 0 ? m.materials[size_t(me.material)].name : "no_material";
            if (n.empty()) n = "material_" + std::to_string(me.material);
            PM pm{mi, u(n), me.name.empty() ? "mesh_" + std::to_string(mi) : me.name, meshHidden(m, me),
                  me.material >= 0 ? std::clamp(m.materials[size_t(me.material)].alpha, 0.f, 1.f) : 1.f};
            if (pm.alpha <= 0) pm.alpha = 1;  // a fully transparent game material still needs a non-zero base for the fx
            mats.push_back(pm);
        }
    }

    // ---- effects: fx/<stem>_all.fx for the whole model (default), or one .fx per game material
    std::vector<std::string> fxOfMaterial(m.materials.size());
    std::vector<tev::MmePart> parts;
    if (opt.effects) {
        fs::create_directories(dir / fxDir);
        Unique u;
        for (size_t i = 0; i < m.materials.size(); ++i) {
            bool used = false;
            for (const PM& pm : mats) if (m.meshes[pm.mesh].material == int(i)) used = true;
            if (!used) continue;
            const Material& mt = m.materials[i];
            tev::Program prog = tev::build(m, &mt);
            tev::MmeOptions mo;
            mo.title = m.name + " / " + mt.name;
            mo.texPath.resize(mt.layers.size());
            for (size_t l = 0; l < mt.layers.size(); ++l)
                if (mt.layers[l].image >= 0) mo.texPath[l] = "../" + texDir + "/" + texFile[size_t(mt.layers[l].image)];
            mo.baseAlpha = std::clamp(mt.alpha, 0.f, 1.f) > 0 ? std::clamp(mt.alpha, 0.f, 1.f) : 1.f;
            peFor(mt, mo);
            if (!opt.fxPerMaterial) {
                mo.keepMarkers = true;
                std::string subs;
                for (size_t k = 0; k < mats.size(); ++k)
                    if (m.meshes[mats[k].mesh].material == int(i)) subs += (subs.empty() ? "" : ",") + std::to_string(k);
                parts.push_back({mt.name, tev::mmeEffect(prog, m, mt, mo), subs, mo.passStates});
                fxOfMaterial[i] = fxDir + "\\" + allFx;
                continue;
            }
            std::string fx = tev::mmeEffect(prog, m, mt, mo);
            std::string file = u(fileSafe(mt.name.empty() ? "material_" + std::to_string(i) : mt.name)) + ".fx";
            fs::path fp = dir / fxDir / file;
            std::ofstream f(fp, std::ios::binary);
            if (!f) throw FormatError("cannot write " + fp.string());
            f.write(fx.data(), std::streamsize(fx.size()));
            written.push_back(fp.string());
            fxOfMaterial[i] = fxDir + "\\" + file;
        }
        if (!opt.fxPerMaterial) {
            std::string fx = tev::mmeCombined(m.name + " (" + stem + ")", parts);
            fs::path fp = dir / fxDir / allFx;
            std::ofstream f(fp, std::ios::binary);
            if (!f) throw FormatError("cannot write " + fp.string());
            f.write(fx.data(), std::streamsize(fx.size()));
            written.push_back(fp.string());
        }
    }

    // ---- morphs
    struct VOff { uint32_t v; Vec3 d; };
    struct Morph { std::string name, en; int panel, type; std::vector<VOff> voffs; int material = -1; float alpha = 0; };
    std::vector<Morph> morphs;
    for (size_t mi : order) {
        const Mesh& me = m.meshes[mi];
        for (const MorphTarget& mt : me.morphs) {
            Mesh tmp = me;
            for (size_t v = 0; v < tmp.verts.size() && v < mt.pos.size(); ++v) tmp.verts[v].pos = mt.pos[v];
            std::vector<Vec3> pos, nrm;
            skinMesh(m, tmp, pose, pos, nrm);
            Morph mo{mt.name.empty() ? me.name + "_morph" : mt.name, mt.name, 4, 1, {}, -1, 0};
            for (size_t v = 0; v < pos.size(); ++v) {
                Vec3 d = cv(pos[v], S) - cv(skinnedPos[mi][v], S);
                if (std::fabs(d.x) + std::fabs(d.y) + std::fabs(d.z) > 1e-6f) mo.voffs.push_back({base[mi] + uint32_t(v), d});
            }
            morphs.push_back(std::move(mo));
        }
    }
    for (size_t k = 0; k < mats.size(); ++k)
        if (mats[k].hidden) morphs.push_back({"show " + mats[k].en, "show " + mats[k].en, 4, 8, {}, int(k), mats[k].alpha});

    // ---- write
    size_t nb = m.bones.size();
    int VI = vsize(verts.size()), TI = sidx(m.images.size()), MI = sidx(std::max<size_t>(mats.size(), 1)),
        BI = sidx(std::max<size_t>(nb, 1)), MO = sidx(std::max<size_t>(morphs.size(), 1)), RI = 1;
    W w;
    w.b.insert(w.b.end(), {'P', 'M', 'X', ' '});
    w.f(2.0f);
    w.u8(8);
    for (int g : {0, 3, VI, TI, MI, BI, MO, RI}) w.u8(uint8_t(g));
    // PBR entries are called entry_N; their root bone carries the Pokemon's name
    std::string name = m.name;
    if (name.empty() || name.rfind("entry_", 0) == 0) name = !m.bones.empty() && !m.bones[0].name.empty() ? m.bones[0].name : stem;
    w.text(name);
    w.text(name);
    std::string comment = "Converted by fsysview from " + std::string(gameName(m.game)) + " (" + m.container + ").";
    if (opt.effects)
        comment += "\r\nMikuMikuEffect: " + stem + ".emd assigns " + fxDir + "\\" + (opt.fxPerMaterial ? std::string("*.fx") : allFx) +
                   " (the game's decompiled shaders).";
    if (!opt.comment.empty()) comment += "\r\n" + opt.comment;
    w.text(comment);
    w.text(comment);

    w.i32(int32_t(verts.size()));
    for (const PV& v : verts) {
        w.v3(v.pos);
        w.v3(v.nrm);
        w.v2(v.uv[0].x, v.uv[0].y);
        w.v4(v.col.x, v.col.y, v.col.z, v.col.w);
        w.v4(v.uv[1].x, v.uv[1].y, v.uv[2].x, v.uv[2].y);
        w.v4(v.uv[3].x, v.uv[3].y, 0, 0);
        if (v.n == 1) { w.u8(0); w.idx(BI, v.bone[0]); }
        else if (v.n == 2) { w.u8(1); w.idx(BI, v.bone[0]); w.idx(BI, v.bone[1]); w.f(v.w[0]); }
        else {
            w.u8(2);
            for (int k = 0; k < 4; ++k) w.idx(BI, v.bone[k]);
            for (int k = 0; k < 4; ++k) w.f(v.w[k]);
        }
        w.f(1.f);  // edge scale
    }

    size_t nidx = 0;
    for (const PM& pm : mats) nidx += m.meshes[pm.mesh].indices.size() / 3 * 3;
    w.i32(int32_t(nidx));
    for (const PM& pm : mats) {
        const Mesh& me = m.meshes[pm.mesh];
        for (size_t i = 0; i + 2 < me.indices.size(); i += 3)
            for (int k = 0; k < 3; ++k) w.vidx(VI, base[pm.mesh] + me.indices[i + size_t(k)]);
    }

    w.i32(int32_t(m.images.size()));
    for (const std::string& f : texFile) w.text(texDir + "\\" + f);

    w.i32(int32_t(mats.size()));
    for (const PM& pm : mats) {
        const Mesh& me = m.meshes[pm.mesh];
        static const Material defMat;
        const Material& mt = me.material >= 0 ? m.materials[size_t(me.material)] : defMat;
        w.text(pm.name);
        w.text(pm.en);
        w.v4(mt.diffuse.x, mt.diffuse.y, mt.diffuse.z, pm.hidden ? 0.f : pm.alpha);
        bool spec = mt.useSpecular || mt.sdr.valid;
        w.v3(spec ? Vec3(mt.specular.x, mt.specular.y, mt.specular.z) : Vec3(0, 0, 0));
        w.f(mt.shininess);
        w.v3({mt.ambient.x, mt.ambient.y, mt.ambient.z});
        uint8_t flags = 0x02 | 0x04 | 0x08;  // ground shadow, self-shadow map, self-shadow
        if (me.cull == 0) flags |= 0x01;     // double-sided
        w.u8(flags);
        w.v4(0, 0, 0, 1);  // edge colour
        w.f(0);            // edge size
        const TexLayer* bl = baseLayer(mt);
        const TexLayer* sl = sphereLayer(mt);
        w.idx(TI, bl ? bl->image : -1);
        w.idx(TI, sl ? sl->image : -1);
        w.u8(sl ? (sl->colorOp == COP_ADD ? 2 : 1) : 0);  // sphere: multiply / add
        w.u8(0);                                          // toon: texture reference
        w.idx(TI, -1);                                    // no toon texture
        std::string memo = "game material: " + mt.name;
        if (me.material >= 0 && !fxOfMaterial[size_t(me.material)].empty()) memo += "\r\nMME: " + fxOfMaterial[size_t(me.material)];
        w.text(memo);
        w.i32(int32_t(me.indices.size() / 3 * 3));
    }

    // bones
    w.i32(int32_t(nb));
    for (size_t b = 0; b < nb; ++b) {
        const Bone& bone = m.bones[b];
        std::string n = bone.name.empty() ? "bone_" + std::to_string(b) : bone.name;
        w.text(n);
        w.text(n);
        const Mat4& Wm = pose.world[b];
        w.v3(cv(Wm.translation(), S));
        w.idx(BI, bone.parent);
        w.i32(0);  // deform layer
        uint16_t flags = 0x0002 | 0x0004 | 0x0008 | 0x0010 | 0x0800;
        if (!bone.children.empty()) flags |= 0x0001;
        w.u16(flags);
        if (!bone.children.empty()) w.idx(BI, bone.children[0]);
        else w.v3({0, 0, 0});
        Vec3 ax = normalize(Vec3(Wm.at(0, 0), Wm.at(1, 0), -Wm.at(2, 0)));
        Vec3 az = normalize(Vec3(-Wm.at(0, 2), -Wm.at(1, 2), Wm.at(2, 2)));
        w.v3(ax);
        w.v3(az);
    }

    // morphs
    w.i32(int32_t(morphs.size()));
    for (const Morph& mo : morphs) {
        w.text(mo.name);
        w.text(mo.en);
        w.u8(uint8_t(mo.panel));
        w.u8(uint8_t(mo.type));
        if (mo.type == 1) {
            w.i32(int32_t(mo.voffs.size()));
            for (const VOff& o : mo.voffs) { w.vidx(VI, o.v); w.v3(o.d); }
        } else {
            w.i32(1);
            w.idx(MI, mo.material);
            w.u8(1);  // add
            w.v4(0, 0, 0, mo.alpha);   // diffuse
            w.v3({0, 0, 0});           // specular
            w.f(0);                    // specularity
            w.v3({0, 0, 0});           // ambient
            w.v4(0, 0, 0, 0);          // edge colour
            w.f(0);                    // edge size
            w.v4(0, 0, 0, 0);          // texture tint
            w.v4(0, 0, 0, 0);          // sphere tint
            w.v4(0, 0, 0, 0);          // toon tint
        }
    }

    // display frames
    w.i32(3);
    w.text("Root"); w.text("Root"); w.u8(1);
    w.i32(nb ? 1 : 0);
    if (nb) { w.u8(0); w.idx(BI, 0); }
    w.text("\xE8\xA1\xA8\xE6\x83\x85"); w.text("Exp"); w.u8(1);  // 表情
    w.i32(int32_t(morphs.size()));
    for (size_t k = 0; k < morphs.size(); ++k) { w.u8(1); w.idx(MO, int(k)); }
    w.text("Bones"); w.text("Bones"); w.u8(0);
    w.i32(int32_t(nb > 0 ? nb - 1 : 0));
    for (size_t b = 1; b < nb; ++b) { w.u8(0); w.idx(BI, int(b)); }

    w.i32(0);  // rigid bodies
    w.i32(0);  // joints

    {
        std::ofstream f(p, std::ios::binary);
        if (!f) throw FormatError("cannot write " + p.string());
        f.write(reinterpret_cast<const char*>(w.b.data()), std::streamsize(w.b.size()));
        written.push_back(p.string());
    }

    // ---- MME effect map (.emd), CRLF, ASCII paths relative to the .emd
    if (opt.effects) {
        std::string e = "[Info]\r\nVersion = 3\r\n\r\n[Effect]\r\n";
        // whole-model file (like map.emd: Obj = fx\\map_all.fx); the per-subset rows are only
        // needed for materials without a game material or with per-material files
        bool anyNone = false;
        for (const PM& pm : mats) anyNone |= m.meshes[pm.mesh].material < 0;
        if (!opt.fxPerMaterial) e += "Obj = " + fxDir + "\\" + allFx + "\r\n";
        else e += "Obj = none\r\n";
        for (size_t k = 0; k < mats.size(); ++k) {
            if (!opt.fxPerMaterial && !anyNone) break;
            int mat = m.meshes[mats[k].mesh].material;
            std::string fx = mat >= 0 ? fxOfMaterial[size_t(mat)] : "";
            e += "Obj[" + std::to_string(k) + "] = " + (fx.empty() ? std::string("none") : fx) + "\r\n";
        }
        e += "\r\n";
        fs::path ep = dir / (stem + ".emd");
        std::ofstream f(ep, std::ios::binary);
        if (!f) throw FormatError("cannot write " + ep.string());
        f.write(e.data(), std::streamsize(e.size()));
        written.push_back(ep.string());
    }
    return written;
}

}  // namespace fv
