#include "exporters.h"
#include "export/brres.h"

#include <cctype>
#include <cfloat>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <tuple>
#include <sstream>

#include "formats/fsys.h"
#include "formats/gxtexture.h"
#include "util/binary.h"
#include "util/image_io.h"

namespace fs = std::filesystem;

namespace fv {

static std::string safeName(std::string s) {
    for (char& c : s)
        if (!(std::isalnum(uint8_t(c)) || c == '_' || c == '-' || c == '.')) c = '_';
    return s.empty() ? "unnamed" : s;
}

int exportTextures(const Model& m, const std::string& dir, const std::string& prefix) {
    fs::create_directories(dir);
    int n = 0;
    for (const Image& im : m.images) {
        if (im.rgba.empty()) continue;
        if (writePng((fs::path(dir) / (prefix + safeName(im.name) + ".png")).string(), im.rgba, im.width, im.height)) ++n;
    }
    return n;
}

TexFileFormat texFormatFromName(const std::string& n) {
    std::string e = n;
    size_t dot = e.find_last_of('.');
    if (dot != std::string::npos) e = e.substr(dot + 1);
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (e == "tga") return TexFileFormat::Tga;
    if (e == "dds") return TexFileFormat::Dds;
    if (e == "tex0" || e == "brawl") return TexFileFormat::Tex0;
    return TexFileFormat::Png;
}

const char* texFormatExtension(TexFileFormat f) {
    switch (f) {
        case TexFileFormat::Tga: return ".tga";
        case TexFileFormat::Dds: return ".dds";
        case TexFileFormat::Tex0: return ".tex0";
        default: return ".png";
    }
}

static bool writeDecoded(const Image& im, const std::string& path, TexFileFormat f) {
    if (im.rgba.empty()) return false;
    switch (f) {
        case TexFileFormat::Tga: return writeTga(path, im.rgba, im.width, im.height);
        case TexFileFormat::Dds: return writeDds(path, im.rgba, im.width, im.height, std::max(1, im.mipLevels));
        default: return writePng(path, im.rgba, im.width, im.height);
    }
}

int exportTexturesAs(const Model& m, const Bytes* src, const std::string& dir, TexFileFormat f, const std::string& prefix,
                     const BrresOptions& tex0) {
    fs::create_directories(dir);
    int n = 0;
    if (f == TexFileFormat::Tex0) {
        if (!src) throw FormatError("TEX0 export needs the archive entry the model came from");
        for (const Tex0File& t : exportTex0Files(m, *src, tex0)) {
            writeFile((fs::path(dir) / (prefix + t.name + t.extension)).string(), t.data);
            n += t.extension == ".tex0";
        }
        return n;
    }
    for (const Image& im : m.images)
        if (writeDecoded(im, (fs::path(dir) / (prefix + safeName(im.name) + texFormatExtension(f))).string(), f)) ++n;
    return n;
}

bool exportTextureFile(const Model& m, const Bytes* src, int image, const std::string& path, const BrresOptions& tex0) {
    if (image < 0 || size_t(image) >= m.images.size()) return false;
    TexFileFormat f = texFormatFromName(path);
    if (f != TexFileFormat::Tex0) return writeDecoded(m.images[size_t(image)], path, f);
    if (!src) throw FormatError("TEX0 export needs the archive entry the model came from");
    fs::path p(path);
    for (const Tex0File& t : exportTex0Files(m, *src, tex0)) {
        if (std::find(t.images.begin(), t.images.end(), image) == t.images.end()) continue;
        fs::path out = t.extension == ".tex0" ? p : fs::path(p).replace_extension(".plt0");
        writeFile(out.string(), t.data);
    }
    return fs::exists(p);
}

void exportObj(const Model& m, const std::string& objPath, const Animation* anim, float frame, bool tpose) {
    fs::path p(objPath);
    fs::path dir = p.parent_path().empty() ? fs::path(".") : p.parent_path();
    fs::create_directories(dir);
    std::string base = p.stem().string();
    std::string mtlName = base + ".mtl";
    exportTextures(m, (dir / (base + "_textures")).string());

    Pose pose;
    if (tpose && !anim) tPose(m, pose);  // an explicit animation frame wins over the T-pose
    else evaluatePose(m, anim, frame, pose);
    std::ofstream obj(objPath), mtl((dir / mtlName).string());
    if (!obj || !mtl) throw FormatError("cannot write " + objPath);
    obj << "# exported by fsysview from " << m.name << "\nmtllib " << mtlName << "\n";
    for (size_t i = 0; i < m.materials.size(); ++i) {
        const Material& mt = m.materials[i];
        mtl << "newmtl mat" << i << "\n";
        mtl << "Kd " << mt.diffuse.x << " " << mt.diffuse.y << " " << mt.diffuse.z << "\n";
        mtl << "Ka " << mt.ambient.x << " " << mt.ambient.y << " " << mt.ambient.z << "\n";
        mtl << "Ks " << mt.specular.x << " " << mt.specular.y << " " << mt.specular.z << "\n";
        mtl << "Ns " << mt.shininess << "\nd " << mt.alpha << "\n";
        for (const TexLayer& l : mt.layers)
            if (l.image >= 0 && l.coordType == COORD_UV && l.colorOp != COP_NONE) {
                mtl << "map_Kd " << base << "_textures/" << safeName(m.images[l.image].name) << ".png\n";
                break;
            }
    }
    size_t vbase = 1;
    std::vector<Vec3> pos, nrm;
    for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
        const Mesh& me = m.meshes[mi];
        skinMesh(m, me, pose, pos, nrm);
        obj << "o " << safeName(me.name) << "\n";
        if (me.material >= 0) obj << "usemtl mat" << me.material << "\n";
        for (auto& v : pos) obj << "v " << v.x << " " << v.y << " " << v.z << "\n";
        for (auto& v : me.verts) obj << "vt " << v.uv[0].x << " " << 1.f - v.uv[0].y << "\n";
        for (auto& v : nrm) obj << "vn " << v.x << " " << v.y << " " << v.z << "\n";
        for (size_t i = 0; i + 2 < me.indices.size(); i += 3) {
            obj << "f";
            // GX front faces are clockwise; OBJ expects counter-clockwise
            for (int k : {0, 2, 1}) {
                size_t id = me.indices[i + k] + vbase;
                obj << " " << id << "/" << id << "/" << id;
            }
            obj << "\n";
        }
        vbase += me.verts.size();
    }
}

// ------------------------------------------------------------------ glTF
namespace {
struct Glb {
    std::vector<uint8_t> bin;
    std::ostringstream views, accessors;
    int nViews = 0, nAcc = 0;
    bool firstView = true, firstAcc = true;
    Glb() { accessors.precision(9); }

    int addView(const void* data, size_t len, int target = 0) {
        while (bin.size() % 4) bin.push_back(0);
        size_t off = bin.size();
        const uint8_t* p = static_cast<const uint8_t*>(data);
        bin.insert(bin.end(), p, p + len);
        if (!firstView) views << ",";
        firstView = false;
        views << "{\"buffer\":0,\"byteOffset\":" << off << ",\"byteLength\":" << len;
        if (target) views << ",\"target\":" << target;
        views << "}";
        return nViews++;
    }
    int addAccessor(int view, int compType, size_t count, const char* type, const float* mn = nullptr,
                    const float* mx = nullptr, int ncomp = 0, bool normalized = false) {
        if (!firstAcc) accessors << ",";
        firstAcc = false;
        accessors << "{\"bufferView\":" << view << ",\"componentType\":" << compType << ",\"count\":" << count
                  << ",\"type\":\"" << type << "\"";
        if (normalized) accessors << ",\"normalized\":true";
        if (mn && mx) {
            accessors << ",\"min\":[";
            for (int i = 0; i < ncomp; ++i) accessors << (i ? "," : "") << mn[i];
            accessors << "],\"max\":[";
            for (int i = 0; i < ncomp; ++i) accessors << (i ? "," : "") << mx[i];
            accessors << "]";
        }
        accessors << "}";
        return nAcc++;
    }
    template <class T>
    int addData(const std::vector<T>& v, int compType, const char* type, int ncomp, int target, bool minmax = false) {
        int view = addView(v.data(), v.size() * sizeof(T), target);
        size_t count = v.size() * sizeof(T) / (sizeof(float) == 4 && compType == 5126 ? 4 * ncomp : 1);
        if (compType == 5126) count = v.size() * sizeof(T) / (4 * ncomp);
        else if (compType == 5123) count = v.size() * sizeof(T) / (2 * ncomp);
        else if (compType == 5125) count = v.size() * sizeof(T) / (4 * ncomp);
        else if (compType == 5121) count = v.size() * sizeof(T) / ncomp;
        if (minmax && compType == 5126) {
            const float* f = reinterpret_cast<const float*>(v.data());
            float mn[16], mx[16];
            for (int k = 0; k < ncomp; ++k) { mn[k] = FLT_MAX; mx[k] = -FLT_MAX; }
            for (size_t i = 0; i < count; ++i)
                for (int k = 0; k < ncomp; ++k) { mn[k] = std::min(mn[k], f[i * ncomp + k]); mx[k] = std::max(mx[k], f[i * ncomp + k]); }
            if (count == 0) for (int k = 0; k < ncomp; ++k) mn[k] = mx[k] = 0;
            return addAccessor(view, compType, count, type, mn, mx, ncomp);
        }
        return addAccessor(view, compType, count, type);
    }
};

std::string jsonStr(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (uint8_t(c) < 0x20) o += ' ';
        else o += c;
    }
    return o + "\"";
}
int wrapGl(int w) { return w == 0 ? 33071 : w == 2 ? 33648 : 10497; }
}  // namespace

void exportGltf(const Model& m, const std::string& glbPath, bool withAnimations, bool tpose) {
    Glb g;
    Pose rest, bind;
    restPose(m, rest);
    tPose(m, bind);  // skin binding: the pose the meshes were modelled in
    const Pose& nodePose = tpose ? bind : rest;
    std::ostringstream nodes, meshes, mats, texs, imgs, samplers, anims;
    for (auto* o : {&nodes, &meshes, &mats, &texs, &imgs, &samplers, &anims}) o->precision(9);
    size_t nb = m.bones.size();

    // images & textures
    std::map<int, int> imgTex;
    int nTex = 0;
    for (size_t i = 0; i < m.images.size(); ++i) {
        const Image& im = m.images[i];
        auto png = encodePng(im.rgba, im.width, im.height);
        int view = g.addView(png.data(), png.size());
        if (i) imgs << ",";
        imgs << "{\"bufferView\":" << view << ",\"mimeType\":\"image/png\",\"name\":" << jsonStr(im.name) << "}";
    }
    // materials
    for (size_t i = 0; i < m.materials.size(); ++i) {
        const Material& mt = m.materials[i];
        int tex = -1;
        for (const TexLayer& l : mt.layers)
            if (l.image >= 0 && l.coordType == COORD_UV && l.colorOp != COP_NONE) {
                if (nTex) { texs << ","; samplers << ","; }
                samplers << "{\"wrapS\":" << wrapGl(l.wrapS) << ",\"wrapT\":" << wrapGl(l.wrapT) << "}";
                texs << "{\"source\":" << l.image << ",\"sampler\":" << nTex << "}";
                tex = nTex++;
                break;
            }
        if (i) mats << ",";
        mats << "{\"name\":" << jsonStr(mt.name) << ",\"pbrMetallicRoughness\":{\"baseColorFactor\":[" << mt.diffuse.x
             << "," << mt.diffuse.y << "," << mt.diffuse.z << "," << std::clamp(mt.alpha, 0.f, 1.f) << "],"
             << "\"metallicFactor\":0,\"roughnessFactor\":0.8";
        if (tex >= 0) mats << ",\"baseColorTexture\":{\"index\":" << tex << "}";
        mats << "},\"doubleSided\":true";
        if (mt.xlu) mats << ",\"alphaMode\":\"BLEND\"";
        else if (mt.hasPE && mt.alphaComp0 != 7) mats << ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5";
        mats << "}";
    }
    (void)imgTex;

    // bone nodes (indices 0..nb-1)
    for (size_t i = 0; i < nb; ++i) {
        Vec3 t, s;
        Vec4 q;
        decompose(nodePose.local[i], t, q, s);
        if (i) nodes << ",";
        nodes << "{\"name\":" << jsonStr(m.bones[i].name) << ",\"translation\":[" << t.x << "," << t.y << "," << t.z
              << "],\"rotation\":[" << q.x << "," << q.y << "," << q.z << "," << q.w << "],\"scale\":[" << s.x << ","
              << s.y << "," << s.z << "]";
        if (!m.bones[i].children.empty()) {
            nodes << ",\"children\":[";
            for (size_t c = 0; c < m.bones[i].children.size(); ++c) nodes << (c ? "," : "") << m.bones[i].children[c];
            nodes << "]";
        }
        nodes << "}";
    }
    // skin
    int skinIbm = -1;
    if (nb) {
        std::vector<float> ibm;
        for (size_t i = 0; i < nb; ++i) {
            Mat4 inv = bind.world[i].inverse();
            inv.at(3, 0) = inv.at(3, 1) = inv.at(3, 2) = 0.f;  // exact affine bottom row
            inv.at(3, 3) = 1.f;
            ibm.insert(ibm.end(), inv.m, inv.m + 16);
        }
        skinIbm = g.addData(ibm, 5126, "MAT4", 16, 0);
    }
    // meshes
    std::vector<Vec3> pos, nrm;
    int meshCount = 0;
    std::ostringstream meshNodes;
    for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
        const Mesh& me = m.meshes[mi];
        if (me.indices.empty()) continue;
        skinMesh(m, me, bind, pos, nrm);
        std::vector<float> P, N, T0, T1, C;
        std::vector<uint16_t> J;
        std::vector<float> W;
        for (size_t i = 0; i < me.verts.size(); ++i) {
            const Vertex& v = me.verts[i];
            P.insert(P.end(), {pos[i].x, pos[i].y, pos[i].z});
            N.insert(N.end(), {nrm[i].x, nrm[i].y, nrm[i].z});
            T0.insert(T0.end(), {v.uv[0].x, v.uv[0].y});
            T1.insert(T1.end(), {v.uv[1].x, v.uv[1].y});
            C.insert(C.end(), {v.color.x, v.color.y, v.color.z, v.color.w});
            uint16_t jj[4] = {0, 0, 0, 0};
            float ww[4] = {0, 0, 0, 0};
            if (v.nInf == 0) { jj[0] = uint16_t(std::max(0, me.ownerBone)); ww[0] = 1; }
            float sum = 0;
            for (int k = 0; k < v.nInf && k < 4; ++k) { jj[k] = uint16_t(v.bone[k]); ww[k] = v.weight[k]; sum += ww[k]; }
            if (v.nInf && sum > 0) for (float& w : ww) w /= sum;
            J.insert(J.end(), jj, jj + 4);
            W.insert(W.end(), ww, ww + 4);
        }
        // reverse winding to CCW
        std::vector<uint32_t> I;
        for (size_t i = 0; i + 2 < me.indices.size(); i += 3) I.insert(I.end(), {me.indices[i], me.indices[i + 2], me.indices[i + 1]});
        int aP = g.addData(P, 5126, "VEC3", 3, 34962, true);
        int aN = g.addData(N, 5126, "VEC3", 3, 34962);
        int aT0 = g.addData(T0, 5126, "VEC2", 2, 34962);
        int aT1 = me.uvCount > 1 ? g.addData(T1, 5126, "VEC2", 2, 34962) : -1;
        int aC = me.hasColor ? g.addData(C, 5126, "VEC4", 4, 34962) : -1;
        int aJ = nb ? g.addData(J, 5123, "VEC4", 4, 34962) : -1;
        int aW = nb ? g.addData(W, 5126, "VEC4", 4, 34962) : -1;
        int aI = g.addData(I, 5125, "SCALAR", 1, 34963);
        if (meshCount) meshes << ",";
        meshes << "{\"name\":" << jsonStr(me.name) << ",\"primitives\":[{\"attributes\":{\"POSITION\":" << aP
               << ",\"NORMAL\":" << aN << ",\"TEXCOORD_0\":" << aT0;
        if (aT1 >= 0) meshes << ",\"TEXCOORD_1\":" << aT1;
        if (aC >= 0) meshes << ",\"COLOR_0\":" << aC;
        if (aJ >= 0) meshes << ",\"JOINTS_0\":" << aJ << ",\"WEIGHTS_0\":" << aW;
        meshes << "},\"indices\":" << aI;
        if (me.material >= 0) meshes << ",\"material\":" << me.material;
        meshes << "}]}";
        meshNodes << ",{\"name\":" << jsonStr(me.name) << ",\"mesh\":" << meshCount;
        if (nb) meshNodes << ",\"skin\":0";
        meshNodes << "}";
        ++meshCount;
    }
    // animations
    int nAnim = 0;
    if (withAnimations && nb) {
        for (const Animation& a : m.anims) {
            if (a.bones.empty()) continue;
            int frames = std::max(1, int(std::ceil(a.frameCount)));
            std::vector<float> times;
            for (int f = 0; f <= frames; ++f) times.push_back(f / a.fps);
            std::vector<char> animated(nb, 0);
            for (auto& t : a.bones) if (t.bone >= 0) animated[t.bone] = 1;
            if (tpose) std::fill(animated.begin(), animated.end(), 1);  // other bones would hold the T-pose
            std::map<int, std::vector<float>> T, R, S;
            Pose p;
            for (int f = 0; f <= frames; ++f) {
                evaluatePose(m, &a, float(f), p);
                for (size_t b = 0; b < nb; ++b) {
                    if (!animated[b]) continue;
                    Vec3 t, s; Vec4 q;
                    decompose(p.local[b], t, q, s);
                    auto& rv = R[int(b)];
                    if (rv.size() >= 4) {  // keep quaternion hemisphere continuous
                        float d = rv[rv.size() - 4] * q.x + rv[rv.size() - 3] * q.y + rv[rv.size() - 2] * q.z + rv[rv.size() - 1] * q.w;
                        if (d < 0) { q.x = -q.x; q.y = -q.y; q.z = -q.z; q.w = -q.w; }
                    }
                    T[int(b)].insert(T[int(b)].end(), {t.x, t.y, t.z});
                    rv.insert(rv.end(), {q.x, q.y, q.z, q.w});
                    S[int(b)].insert(S[int(b)].end(), {s.x, s.y, s.z});
                }
            }
            int aTime = g.addData(times, 5126, "SCALAR", 1, 0, true);
            std::ostringstream ch, sm;
            int ns = 0;
            for (size_t b = 0; b < nb; ++b) {
                if (!animated[b]) continue;
                const char* paths[3] = {"translation", "rotation", "scale"};
                int acc[3] = {g.addData(T[int(b)], 5126, "VEC3", 3, 0), g.addData(R[int(b)], 5126, "VEC4", 4, 0),
                              g.addData(S[int(b)], 5126, "VEC3", 3, 0)};
                for (int k = 0; k < 3; ++k) {
                    if (ns) { ch << ","; sm << ","; }
                    sm << "{\"input\":" << aTime << ",\"output\":" << acc[k] << ",\"interpolation\":\"LINEAR\"}";
                    ch << "{\"sampler\":" << ns << ",\"target\":{\"node\":" << b << ",\"path\":\"" << paths[k] << "\"}}";
                    ++ns;
                }
            }
            if (nAnim) anims << ",";
            anims << "{\"name\":" << jsonStr(a.name) << ",\"channels\":[" << ch.str() << "],\"samplers\":[" << sm.str() << "]}";
            ++nAnim;
        }
    }

    std::ostringstream js;
    js << "{\"asset\":{\"version\":\"2.0\",\"generator\":\"fsysview\"},\"scene\":0,\"scenes\":[{\"nodes\":[";
    bool first = true;
    for (size_t i = 0; i < nb; ++i)
        if (m.bones[i].parent < 0) { js << (first ? "" : ",") << i; first = false; }
    for (int i = 0; i < meshCount; ++i) { js << (first ? "" : ",") << nb + size_t(i); first = false; }
    js << "]}],\"nodes\":[" << nodes.str();
    std::string mn = meshNodes.str();
    if (nb == 0 && !mn.empty()) mn = mn.substr(1);
    js << mn << "]";
    if (meshCount) js << ",\"meshes\":[" << meshes.str() << "]";
    if (!m.materials.empty()) js << ",\"materials\":[" << mats.str() << "]";
    if (nTex) js << ",\"textures\":[" << texs.str() << "],\"samplers\":[" << samplers.str() << "]";
    if (!m.images.empty()) js << ",\"images\":[" << imgs.str() << "]";
    if (nb) {
        js << ",\"skins\":[{\"inverseBindMatrices\":" << skinIbm << ",\"joints\":[";
        for (size_t i = 0; i < nb; ++i) js << (i ? "," : "") << i;
        js << "]}]";
    }
    if (nAnim) js << ",\"animations\":[" << anims.str() << "]";
    js << ",\"bufferViews\":[" << g.views.str() << "],\"accessors\":[" << g.accessors.str() << "]";
    while (g.bin.size() % 4) g.bin.push_back(0);
    js << ",\"buffers\":[{\"byteLength\":" << g.bin.size() << "}]}";
    std::string json = js.str();
    while (json.size() % 4) json += ' ';

    Bytes out;
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i))); };
    u32(0x46546C67); u32(2); u32(uint32_t(12 + 8 + json.size() + 8 + g.bin.size()));
    u32(uint32_t(json.size())); u32(0x4E4F534A);
    out.insert(out.end(), json.begin(), json.end());
    u32(uint32_t(g.bin.size())); u32(0x004E4942);
    out.insert(out.end(), g.bin.begin(), g.bin.end());
    fs::path gp(glbPath);
    if (gp.has_parent_path()) fs::create_directories(gp.parent_path());
    writeFile(glbPath, out);
}

// ------------------------------------------------------------------ 3ds Max
// .fvm layout (little-endian; strings are UTF-8, zero-terminated; matrices
// are 3ds Max matrix3 rows: X axis, Y axis, Z axis, translation = 12 floats)
//   "FVM1" u32 version=2
//   str model name, str game
//   u32 images    { str name, str png file (same folder), u8 hasAlpha }
//   u32 materials { str name, f32 diffuse[4], f32 ambient[3], f32 specular[3], f32 alpha,
//                   u8 xlu, u8 cutout, u8 unlit, i32 image, u8 wrapS, u8 wrapT }
//   u32 bones     { str name, i32 parent, f32 bind[12], f32 rest[12] }
//   u32 meshes    { str name, i32 material, i32 owner bone, u8 hidden,
//                   u32 nGeo { f32 pos[3], u8 n { u16 bone, f32 weight } }
//                   u32 nUv  { f32 u, v }            (v already flipped for Max)
//                   u8 hasColor, u32 nColor { f32 rgba[4] }
//                   u32 nNormal { f32 xyz[3] }   (game normals in the bind pose, indexed like the UVs)
//                   u32 nTri { u32 geo[3], u32 uv[3] }   (colour faces = uv faces) }
//   u32 anims     { str name, f32 fps, u32 frames { bone world matrix[12] for every bone } }
namespace {
struct Out {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v) { u8(uint8_t(v)); u8(uint8_t(v >> 8)); }
    void u32(uint32_t v) { for (int i = 0; i < 4; ++i) u8(uint8_t(v >> (8 * i))); }
    void i32(int32_t v) { u32(uint32_t(v)); }
    void f(float v) { uint32_t x; std::memcpy(&x, &v, 4); u32(x); }
    void str(const std::string& s) { b.insert(b.end(), s.begin(), s.end()); u8(0); }
};
// Y-up -> Z-up: (x, y, z) -> (x, -z, y)
Mat4 zUp(const Mat4& m) {
    Mat4 c;
    c.at(1, 1) = 0; c.at(1, 2) = -1;
    c.at(2, 1) = 1; c.at(2, 2) = 0;
    return c * m;
}
void maxMatrix(Out& o, const Mat4& m) {
    Mat4 z = zUp(m);
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 3; ++row) o.f(z.at(row, col));
}
}  // namespace

std::string exportMax(const Model& m, const std::string& dir, const std::string& base) {
    fs::create_directories(dir);
    Pose rest, bind;
    restPose(m, rest);
    tPose(m, bind);
    Out o;
    o.b.insert(o.b.end(), {'F', 'V', 'M', '1'});
    o.u32(2);
    o.str(m.name);
    o.str(gameName(m.game));
    // Each material's base texture layer.
    std::vector<const TexLayer*> baseLayer;
    for (const Material& mt : m.materials) {
        const TexLayer* b = nullptr;
        for (const TexLayer& l : mt.layers)
            if (l.image >= 0 && size_t(l.image) < m.images.size() && l.coordType == COORD_UV && l.colorOp != COP_NONE) { b = &l; break; }
        baseLayer.push_back(b);
    }
    // Mirrored wrapping: 3ds Max's bitmap "Mirror" flag also doubles the tiling,
    // so it shows a different part of the texture than the game does. Instead the
    // texture is written twice as wide / tall (the image, then its mirror image)
    // with plain tiling, and those meshes' UVs are halved along that axis. That is
    // exactly GX mirrored repeat, also for UVs outside 0..1 (Palkia's body).
    std::vector<Image> images = m.images;
    std::vector<int> matImage(m.materials.size(), -1);
    std::vector<Vec2> matUvScale(m.materials.size(), Vec2{1, 1});
    std::vector<int> matWrapS(m.materials.size(), 1), matWrapT(m.materials.size(), 1);
    std::map<std::tuple<int, bool, bool>, int> variants;
    for (size_t i = 0; i < m.materials.size(); ++i) {
        const TexLayer* b = baseLayer[i];
        if (!b) continue;
        matWrapS[i] = b->wrapS;
        matWrapT[i] = b->wrapT;
        matImage[i] = b->image;
        bool ms = b->wrapS == 2, mt = b->wrapT == 2;
        if (!ms && !mt) continue;
        auto key = std::make_tuple(b->image, ms, mt);
        auto it = variants.find(key);
        if (it == variants.end()) {
            const Image& src = m.images[size_t(b->image)];
            Image d = src;
            int w = src.width, h = src.height, W = ms ? w * 2 : w, H = mt ? h * 2 : h;
            d.width = W;
            d.height = H;
            d.rgba.assign(size_t(W) * size_t(H) * 4, 0);
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x) {
                    int sx = x < w ? x : 2 * w - 1 - x, sy = y < h ? y : 2 * h - 1 - y;
                    std::memcpy(&d.rgba[(size_t(y) * size_t(W) + size_t(x)) * 4], &src.rgba[(size_t(sy) * size_t(w) + size_t(sx)) * 4], 4);
                }
            d.name = src.name + (ms && mt ? "_mirrorST" : ms ? "_mirrorS" : "_mirrorT");
            it = variants.emplace(key, int(images.size())).first;
            images.push_back(std::move(d));
        }
        matImage[i] = it->second;
        if (ms) { matUvScale[i].x = 0.5f; matWrapS[i] = 1; }
        if (mt) { matUvScale[i].y = 0.5f; matWrapT[i] = 1; }
    }
    // images
    o.u32(uint32_t(images.size()));
    for (size_t i = 0; i < images.size(); ++i) {
        const Image& im = images[i];
        std::string file = safeName(base + "_" + std::to_string(i) + "_" + im.name) + ".png";
        auto png = encodePng(im.rgba, im.width, im.height);
        std::ofstream(fs::path(dir) / file, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
        bool alpha = false;
        for (size_t k = 3; k < im.rgba.size() && !alpha; k += 4) alpha = im.rgba[k] < 255;
        o.str(im.name);
        o.str(file);
        o.u8(alpha);
    }
    // materials
    o.u32(uint32_t(m.materials.size()));
    for (size_t mi = 0; mi < m.materials.size(); ++mi) {
        const Material& mt = m.materials[mi];
        o.str(mt.name);
        for (float v : {mt.diffuse.x, mt.diffuse.y, mt.diffuse.z, mt.diffuse.w}) o.f(v);
        for (float v : {mt.ambient.x, mt.ambient.y, mt.ambient.z}) o.f(v);
        for (float v : {mt.specular.x, mt.specular.y, mt.specular.z}) o.f(v);
        o.f(std::clamp(mt.alpha, 0.f, 1.f));
        bool cutout = mt.sdr.valid ? mt.alphaCutout : (mt.hasPE && mt.alphaComp0 != 7);
        o.u8(mt.xlu);
        o.u8(cutout);
        o.u8(mt.sdr.valid ? !mt.lighting : 0);
        o.i32(matImage[mi]);
        o.u8(uint8_t(matWrapS[mi]));
        o.u8(uint8_t(matWrapT[mi]));
    }
    // bones (names made unique: 3ds Max skinning finds bones by name)
    std::map<std::string, int> used;
    o.u32(uint32_t(m.bones.size()));
    for (size_t i = 0; i < m.bones.size(); ++i) {
        std::string n = m.bones[i].name.empty() ? "bone_" + std::to_string(i) : m.bones[i].name;
        if (used[n]++) n += "_" + std::to_string(i);
        o.str(n);
        o.i32(m.bones[i].parent);
        maxMatrix(o, bind.world[i]);
        maxMatrix(o, rest.world[i]);
    }
    // meshes: geometric vertices welded by position + weights, so smoothing
    // runs across UV seams; texture vertices keep the original split
    o.u32(uint32_t(m.meshes.size()));
    std::vector<Vec3> pos, nrm;
    Mat4 C = zUp(Mat4());
    for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
        const Mesh& me = m.meshes[mi];
        skinMesh(m, me, bind, pos, nrm);
        o.str(me.name.empty() ? "mesh_" + std::to_string(mi) : me.name);
        o.i32(me.material);
        o.i32(me.ownerBone);
        bool hidden = me.ownerBone >= 0 && m.bones[size_t(me.ownerBone)].hidden;
        o.u8(hidden);
        std::map<std::string, uint32_t> weld;
        std::vector<uint32_t> geoOf(me.verts.size());
        std::vector<size_t> geoSrc;
        for (size_t v = 0; v < me.verts.size(); ++v) {
            const Vertex& vx = me.verts[v];
            std::string k(reinterpret_cast<const char*>(&pos[v]), sizeof(Vec3));
            int n = vx.nInf ? vx.nInf : 1;
            for (int j = 0; j < n; ++j) {
                int bn = vx.nInf ? vx.bone[j] : std::max(0, me.ownerBone);
                float w = vx.nInf ? vx.weight[j] : 1.f;
                k.append(reinterpret_cast<const char*>(&bn), 4);
                k.append(reinterpret_cast<const char*>(&w), 4);
            }
            auto it = weld.find(k);
            if (it == weld.end()) {
                it = weld.emplace(k, uint32_t(geoSrc.size())).first;
                geoSrc.push_back(v);
            }
            geoOf[v] = it->second;
        }
        o.u32(uint32_t(geoSrc.size()));
        for (size_t v : geoSrc) {
            const Vertex& vx = me.verts[v];
            Vec3 p = C.point(pos[v]);
            o.f(p.x); o.f(p.y); o.f(p.z);
            float sum = 0;
            for (int j = 0; j < vx.nInf; ++j) sum += vx.weight[j];
            if (!vx.nInf || sum <= 0) {
                o.u8(1); o.u16(uint16_t(std::max(0, me.ownerBone))); o.f(1.f);
            } else {
                o.u8(uint8_t(vx.nInf));
                for (int j = 0; j < vx.nInf; ++j) { o.u16(uint16_t(vx.bone[j])); o.f(vx.weight[j] / sum); }
            }
        }
        o.u32(uint32_t(me.verts.size()));
        Vec2 us = me.material >= 0 && size_t(me.material) < matUvScale.size() ? matUvScale[size_t(me.material)] : Vec2{1, 1};
        for (const Vertex& vx : me.verts) { o.f(vx.uv[0].x * us.x); o.f(1.f - vx.uv[0].y * us.y); }
        o.u8(me.hasColor);
        o.u32(me.hasColor ? uint32_t(me.verts.size()) : 0);
        if (me.hasColor)
            for (const Vertex& vx : me.verts) for (float c : {vx.color.x, vx.color.y, vx.color.z, vx.color.w}) o.f(c);
        o.u32(uint32_t(me.verts.size()));
        for (size_t v = 0; v < me.verts.size(); ++v) {
            Vec3 n = normalize(C.dir(nrm[v]));
            o.f(n.x); o.f(n.y); o.f(n.z);
        }
        size_t nt = me.indices.size() / 3;
        o.u32(uint32_t(nt));
        for (size_t t = 0; t < nt; ++t) {
            uint32_t a = me.indices[t * 3], b = me.indices[t * 3 + 2], c = me.indices[t * 3 + 1];  // CCW
            o.u32(geoOf[a]); o.u32(geoOf[b]); o.u32(geoOf[c]);
            o.u32(a); o.u32(b); o.u32(c);
        }
    }
    // animations: every bone's world matrix on every frame
    o.u32(uint32_t(m.anims.size()));
    Pose p;
    for (const Animation& a : m.anims) {
        o.str(a.name);
        o.f(a.fps);
        int frames = std::max(1, int(std::ceil(a.frameCount - 1e-3f))) + 1;
        o.u32(uint32_t(frames));
        for (int f = 0; f < frames; ++f) {
            evaluatePose(m, &a, float(f), p);
            for (size_t b = 0; b < m.bones.size(); ++b) maxMatrix(o, p.world[b]);
        }
    }
    std::string path = (fs::path(dir) / (safeName(base) + ".fvm")).string();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(o.b.data()), std::streamsize(o.b.size()));
    return path;
}

std::string describeModel(const Model& m, bool verbose) {
    std::ostringstream s;
    size_t tris = 0, verts = 0;
    for (auto& me : m.meshes) { tris += me.indices.size() / 3; verts += me.verts.size(); }
    s << "  container : " << m.container << "  (" << gameName(m.game) << ")\n";
    s << "  bones     : " << m.bones.size() << "\n";
    s << "  meshes    : " << m.meshes.size() << " (" << verts << " vertices, " << tris << " triangles)\n";
    s << "  materials : " << m.materials.size() << "\n";
    s << "  textures  : " << m.images.size() << "\n";
    size_t morphs = 0;
    for (auto& me : m.meshes) morphs += me.morphs.size();
    s << "  morphs    : " << morphs << " shape targets\n";
    s << "  animations: " << m.anims.size() << "\n";
    s << "  bounds    : (" << m.bboxMin.x << ", " << m.bboxMin.y << ", " << m.bboxMin.z << ") - (" << m.bboxMax.x << ", "
      << m.bboxMax.y << ", " << m.bboxMax.z << ")\n";
    if (!verbose) return s.str();
    s << "  -- textures\n";
    for (auto& im : m.images)
        s << "    " << im.name << " " << im.width << "x" << im.height << " " << gx::texFmtName(im.format)
          << (im.palFormat >= 0 && gx::isPaletted(im.format) ? std::string(" pal ") + gx::tlutFmtName(im.palFormat) : "")
          << " mips " << im.mipLevels << " @0x" << std::hex << im.dataOffset << std::dec << "\n";
    s << "  -- materials\n";
    for (auto& mt : m.materials) {
        s << "    " << mt.name << " flags 0x" << std::hex << mt.renderFlags << std::dec << " layers " << mt.layers.size()
          << (mt.xlu ? " XLU" : "") << "\n";
        for (auto& l : mt.layers)
            s << "      layer img " << l.image << " coord " << l.coordType << " uv" << l.uvSet << " colorOp " << l.colorOp
              << " alphaOp " << l.alphaOp << " blend " << l.blend << (l.lmDiffuse ? " DIF" : "") << (l.lmSpecular ? " SPC" : "")
              << (l.lmAmbient ? " AMB" : "") << (l.lmExt ? " EXT" : "") << (l.hasTev ? " TEV" : "") << "\n";
    }
    s << "  -- meshes\n";
    for (auto& me : m.meshes) {
        int rigid = 0, skinned = 0;
        for (auto& v : me.verts) (v.rigid ? rigid : skinned)++;
        s << "    " << me.name << " mat " << me.material << " verts " << me.verts.size() << " tris "
          << me.indices.size() / 3 << " rigid " << rigid << " skinned " << skinned << " pre " << me.preBone << " cull "
          << me.cull << " morphs " << me.morphs.size() << " [" << me.attribs << "]\n";
    }
    s << "  -- animations\n";
    for (auto& a : m.anims) {
        size_t curves = 0;
        for (auto& b : a.bones) curves += b.curves.size();
        s << "    " << a.name << " frames " << a.frameCount << " bone tracks " << a.bones.size() << " curves " << curves
          << " mat " << a.mats.size() << " tex " << a.texs.size() << " morph " << a.morphs.size() << "\n";
    }
    s << "  -- bones\n";
    for (size_t i = 0; i < m.bones.size(); ++i) {
        auto& b = m.bones[i];
        s << "    [" << i << "] " << b.name << " parent " << b.parent << " flags 0x" << std::hex << b.flags << std::dec
          << " T(" << b.trans.x << "," << b.trans.y << "," << b.trans.z << ")" << (b.hasInvBind ? " bind" : "") << "\n";
    }
    for (auto& n : m.notes) s << "  note: " << n << "\n";
    return s.str();
}

}  // namespace fv
