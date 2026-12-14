// Binary FBX 7.4 writer.
//
// File: "Kaydara FBX Binary  \0" 0x1A 0x00, u32 7400, then node records
// {u32 end offset, u32 property count, u32 property bytes, u8 name length,
// name, properties, children, 13-byte null record}, and the footer. The
// layout of the null records and the footer follows Blender's encoder, whose
// files every FBX reader accepts.
//
// Scene graph written:
//   Model "LimbNode" per bone (+ NodeAttribute LimbNode), local TRS in the
//     T-pose (Euler XYZ in degrees, R = Rz Ry Rx), parented like the game's bones
//   Model "Mesh" per mesh + Geometry "Mesh": control points in the bind pose,
//     polygon vertex indices (counter-clockwise), LayerElementNormal
//     (ByPolygonVertex), LayerElementUV per UV layer (V flipped to FBX's
//     bottom-left origin), LayerElementColor, LayerElementMaterial (AllSame)
//   Deformer "Skin" per mesh, SubDeformer "Cluster" per influencing bone
//     (Indexes, Weights, TransformLink = bone bind matrix, Transform = its inverse:
//     the mesh's bind matrix in bone space, as FBX files store it)
//   Pose "BindPose" with every bone and mesh
//   Deformer "BlendShape" + SubDeformer "BlendShapeChannel" + Geometry
//     "Shape" per shape target
//   Material (phong) per material; Texture + Video per image, connected to
//     the material's DiffuseColor (and TransparentColor for XLU materials)
//   AnimationStack + AnimationLayer per animation, AnimationCurveNode
//     T / R / S per bone with one AnimationCurve per axis, a key on every frame
#include "export/fbx.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include "util/binary.h"
#include "util/image_io.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

constexpr int64_t KTIME = 46186158000LL;  // FBX 7.x time units per second
constexpr double RAD2DEG = 57.29577951308232;

// ---------------------------------------------------------------- binary nodes
struct Node {
    std::string name;
    std::vector<std::pair<char, std::string>> props;  // type code + encoded bytes
    std::vector<Node> kids;

    explicit Node(std::string n = "") : name(std::move(n)) {}

    template <class T>
    static std::string raw(const T& v) { return std::string(reinterpret_cast<const char*>(&v), sizeof v); }

    Node& I(int32_t v) { props.emplace_back('I', raw(v)); return *this; }
    Node& L(int64_t v) { props.emplace_back('L', raw(v)); return *this; }
    Node& D(double v) { props.emplace_back('D', raw(v)); return *this; }
    Node& F(float v) { props.emplace_back('F', raw(v)); return *this; }
    Node& C(bool v) { props.emplace_back('C', std::string(1, v ? 1 : 0)); return *this; }
    Node& S(const std::string& s) { props.emplace_back('S', raw(uint32_t(s.size())) + s); return *this; }
    Node& R(const std::string& s) { props.emplace_back('R', raw(uint32_t(s.size())) + s); return *this; }
    template <class T>
    Node& arr(char code, const std::vector<T>& v) {
        std::string d = raw(uint32_t(v.size())) + raw(uint32_t(0)) + raw(uint32_t(v.size() * sizeof(T)));
        if (!v.empty()) d.append(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(T));
        props.emplace_back(code, d);
        return *this;
    }
    Node& di(const std::vector<double>& v) { return arr('d', v); }
    Node& fi(const std::vector<float>& v) { return arr('f', v); }
    Node& ii(const std::vector<int32_t>& v) { return arr('i', v); }
    Node& li(const std::vector<int64_t>& v) { return arr('l', v); }

    Node& add(const std::string& n) { kids.emplace_back(n); return kids.back(); }
};

constexpr size_t SENTINEL = 13;

size_t sizeOf(const Node& n, bool isLast);
size_t sizeKids(const Node& n, bool isLast) {
    size_t s = 0;
    if (!n.kids.empty()) {
        for (size_t i = 0; i < n.kids.size(); ++i) s += sizeOf(n.kids[i], i + 1 == n.kids.size());
        s += SENTINEL;
    } else if ((n.props.empty() && !isLast) || n.name == "AnimationStack" || n.name == "AnimationLayer") {
        s += SENTINEL;
    }
    return s;
}
size_t sizeOf(const Node& n, bool isLast) {
    size_t s = 12 + 1 + n.name.size();
    for (auto& p : n.props) s += 1 + p.second.size();
    return s + sizeKids(n, isLast);
}

void put32(std::string& o, uint32_t v) { o.append(reinterpret_cast<const char*>(&v), 4); }

void writeNode(std::string& o, const Node& n, bool isLast);
void writeKids(std::string& o, const Node& n, bool isLast) {
    if (!n.kids.empty()) {
        for (size_t i = 0; i < n.kids.size(); ++i) writeNode(o, n.kids[i], i + 1 == n.kids.size());
        o.append(SENTINEL, '\0');
    } else if ((n.props.empty() && !isLast) || n.name == "AnimationStack" || n.name == "AnimationLayer") {
        o.append(SENTINEL, '\0');
    }
}
void writeNode(std::string& o, const Node& n, bool isLast) {
    size_t start = o.size();
    size_t plen = 0;
    for (auto& p : n.props) plen += 1 + p.second.size();
    put32(o, uint32_t(start + sizeOf(n, isLast)));
    put32(o, uint32_t(n.props.size()));
    put32(o, uint32_t(plen));
    o += char(n.name.size());
    o += n.name;
    for (auto& p : n.props) { o += p.first; o += p.second; }
    writeKids(o, n, isLast);
    if (o.size() > 0xFFFFFFF0u) throw FormatError("FBX: file larger than 4 GB");
}

std::string serialize(const Node& root) {
    std::string o("Kaydara FBX Binary  \0\x1a\0", 23);
    put32(o, 7400);
    // the root's children are the top-level records; a null record ends them
    for (size_t i = 0; i < root.kids.size(); ++i) writeNode(o, root.kids[i], i + 1 == root.kids.size());
    o.append(SENTINEL, '\0');
    static const unsigned char footId[] = {0xfa, 0xbc, 0xab, 0x09, 0xd0, 0xc8, 0xd4, 0x66, 0xb1, 0x76, 0xfb, 0x83, 0x1c, 0xf7, 0x26, 0x7e};
    o.append(reinterpret_cast<const char*>(footId), 16);
    o.append(4, '\0');
    size_t pad = ((o.size() + 15) & ~size_t(15)) - o.size();
    o.append(pad ? pad : 16, '\0');
    put32(o, 7400);
    o.append(120, '\0');
    static const unsigned char magic[] = {0xf8, 0x5a, 0x8c, 0x6a, 0xde, 0xf5, 0xd9, 0x7e, 0xec, 0xe9, 0x0c, 0xe3, 0x75, 0x8f, 0x29, 0x0b};
    o.append(reinterpret_cast<const char*>(magic), 16);
    return o;
}

// ---------------------------------------------------------------- Properties70
struct P70 {
    Node& n;
    explicit P70(Node& parent) : n(parent.add("Properties70")) {}
    Node& p(const std::string& name, const std::string& type, const std::string& label, const std::string& flags) {
        return n.add("P").S(name).S(type).S(label).S(flags);
    }
    void i(const std::string& k, int v, const char* type = "int", const char* label = "Integer") { p(k, type, label, "").I(v); }
    void e(const std::string& k, int v) { p(k, "enum", "", "").I(v); }
    void b(const std::string& k, bool v) { p(k, "bool", "", "").I(v ? 1 : 0); }
    void d(const std::string& k, double v, const char* type = "double", const char* label = "Number", const char* flags = "") {
        p(k, type, label, flags).D(v);
    }
    void s(const std::string& k, const std::string& v, const char* type = "KString", const char* label = "") { p(k, type, label, "").S(v); }
    void t(const std::string& k, int64_t v) { p(k, "KTime", "Time", "").L(v); }
    void c(const std::string& k, const Vec3& v, const char* type = "ColorRGB", const char* label = "Color", const char* flags = "") {
        p(k, type, label, flags).D(v.x).D(v.y).D(v.z);
    }
    void v(const std::string& k, const Vec3& val, const char* type, const char* flags = "A") { p(k, type, "", flags).D(val.x).D(val.y).D(val.z); }
};

std::string nc(const std::string& name, const std::string& cls) { return name + std::string("\0\1", 2) + cls; }

std::vector<double> mat16(const Mat4& m, float scale) {  // FBX: column-major, translation at 12..14
    std::vector<double> r(16);
    for (int c = 0; c < 4; ++c)
        for (int rr = 0; rr < 4; ++rr) r[size_t(c * 4 + rr)] = m.at(rr, c) * (c == 3 && rr < 3 ? scale : 1.f);
    return r;
}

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

const TexLayer* baseLayer(const Material& mt) {
    for (const TexLayer& l : mt.layers)
        if (l.image >= 0 && l.coordType == COORD_UV && l.colorOp != COP_NONE) return &l;
    return nullptr;
}

// Euler angles (degrees) of a local matrix, kept close to the previous frame's
struct Trs { Vec3 t, r, s; };
Trs trs(const Mat4& m, float scale, const Trs* prev) {
    Trs o;
    Vec3 rr;
    decomposeEuler(m, o.s, rr, o.t);
    o.t = o.t * scale;
    Vec3 a{float(rr.x * RAD2DEG), float(rr.y * RAD2DEG), float(rr.z * RAD2DEG)};
    if (prev) {
        auto wrap = [](float v, float ref) {
            while (v - ref > 180.f) v -= 360.f;
            while (v - ref < -180.f) v += 360.f;
            return v;
        };
        // the same rotation as (x + 180, 180 - y, z + 180): take whichever is closer
        Vec3 b{a.x + 180.f, 180.f - a.y, a.z + 180.f};
        const Vec3& p = prev->r;
        Vec3 aw{wrap(a.x, p.x), wrap(a.y, p.y), wrap(a.z, p.z)}, bw{wrap(b.x, p.x), wrap(b.y, p.y), wrap(b.z, p.z)};
        auto dist = [&](const Vec3& q) { return std::fabs(q.x - p.x) + std::fabs(q.y - p.y) + std::fabs(q.z - p.z); };
        a = dist(bw) < dist(aw) - 1e-3f ? bw : aw;
    }
    o.r = a;
    return o;
}

// rotation + translation part of a matrix (scale and mirror removed)
Mat4 unscaled(const Mat4& W) {
    Vec3 t, sc;
    Vec4 q;
    decompose(W, t, q, sc);
    return Mat4::translate(t) * Mat4::fromQuat(q.x, q.y, q.z, q.w);
}

}  // namespace

std::vector<std::string> exportFbx(const Model& m, const std::string& path, const FbxOptions& opt) {
    fs::path p(path);
    fs::path dir = p.parent_path().empty() ? fs::path(".") : p.parent_path();
    fs::create_directories(dir);
    std::string stem = p.stem().string();
    std::string texDir = fileSafe(stem) + "_textures";
    std::vector<std::string> written;
    const float S = opt.scale;

    Pose bind, nodes;
    tPose(m, bind);
    if (opt.tpose) nodes = bind;
    else restPose(m, nodes);

    // Bind matrices without scale. Several readers (Blender among them) drop the scale of
    // bind matrices, so a bone bound with scale (Lugia's root is bound at 1.5) would break
    // them. Each bone's bind scale K = unscaled(W)^-1 W moves into its children's frames:
    // exported local = K(parent) x local x K(bone)^-1, so every exported world matrix is
    // world x K^-1 -- same positions, and the skin (world x bind^-1) is unchanged.
    size_t nbones = m.bones.size();
    std::vector<Mat4> bindW(nbones), K(nbones), Kinv(nbones);
    for (size_t b = 0; b < nbones; ++b) {
        bindW[b] = unscaled(bind.world[b]);
        K[b] = bindW[b].inverse() * bind.world[b];
        Kinv[b] = K[b].inverse();
    }
    auto exportLocal = [&](size_t b, const Mat4& local) {
        int par = m.bones[b].parent;
        return (par >= 0 ? K[size_t(par)] : Mat4()) * local * Kinv[b];
    };

    int64_t nextId = 1000000;
    auto newId = [&] { return nextId++; };

    Node root;
    Node conn("Connections");
    auto OO = [&](int64_t child, int64_t parent) { conn.add("C").S("OO").L(child).L(parent); };
    auto OP = [&](int64_t child, int64_t parent, const std::string& prop) { conn.add("C").S("OP").L(child).L(parent).S(prop); };

    // ---- header
    {
        Node& h = root.add("FBXHeaderExtension");
        h.add("FBXHeaderVersion").I(1003);
        h.add("FBXVersion").I(7400);
        h.add("EncryptionType").I(0);
        Node& ts = h.add("CreationTimeStamp");
        ts.add("Version").I(1000);
        for (auto kv : {std::pair<const char*, int>{"Year", 1970}, {"Month", 1}, {"Day", 1}, {"Hour", 10}, {"Minute", 0}, {"Second", 0}, {"Millisecond", 0}})
            ts.add(kv.first).I(kv.second);
        h.add("Creator").S("fsysview");
        Node& si = h.add("SceneInfo").S(nc("GlobalInfo", "SceneInfo")).S("UserData");
        si.add("Type").S("UserData");
        si.add("Version").I(100);
        Node& md = si.add("MetaData");
        md.add("Version").I(100);
        md.add("Title").S(m.name);
        md.add("Subject").S("");
        md.add("Author").S("");
        md.add("Keywords").S("");
        md.add("Revision").S("");
        md.add("Comment").S("Converted by fsysview");
        P70 sp(si);
        sp.s("DocumentUrl", path, "KString", "Url");
        sp.s("SrcDocumentUrl", path, "KString", "Url");
        sp.s("Original|ApplicationVendor", "fsysview");
        sp.s("Original|ApplicationName", "fsysview");
        sp.s("Original|ApplicationVersion", "1");
    }
    root.add("FileId").R(std::string("\x28\xb3\x2a\xeb\xb6\x24\xcc\xc2\xbf\xc8\xb0\x2a\xa9\x2b\xfc\xf1", 16));
    root.add("CreationTime").S("1970-01-01 10:00:00:000");
    root.add("Creator").S("fsysview");

    // ---- animations to write
    std::vector<const Animation*> anims;
    if (opt.anim == -1) for (const Animation& a : m.anims) anims.push_back(&a);
    else if (opt.anim >= 0 && size_t(opt.anim) < m.anims.size()) anims.push_back(&m.anims[size_t(opt.anim)]);
    double fps = anims.empty() || anims[0]->fps <= 0 ? 60.0 : anims[0]->fps;
    int64_t spanStop = KTIME;
    for (const Animation* a : anims) spanStop = std::max<int64_t>(spanStop, int64_t(std::ceil(a->frameCount) / fps * double(KTIME)));

    {
        Node& g = root.add("GlobalSettings");
        g.add("Version").I(1000);
        P70 gp(g);
        gp.i("UpAxis", 1); gp.i("UpAxisSign", 1);
        gp.i("FrontAxis", 2); gp.i("FrontAxisSign", 1);
        gp.i("CoordAxis", 0); gp.i("CoordAxisSign", 1);
        gp.i("OriginalUpAxis", 1); gp.i("OriginalUpAxisSign", 1);
        gp.d("UnitScaleFactor", 1.0); gp.d("OriginalUnitScaleFactor", 1.0);
        gp.c("AmbientColor", {0, 0, 0});
        gp.s("DefaultCamera", "Producer Perspective");
        gp.e("TimeMode", std::fabs(fps - 60.0) < 1e-6 ? 3 : 14);
        gp.p("TimeProtocol", "enum", "", "").I(2);
        gp.p("SnapOnFrameMode", "enum", "", "").I(0);
        gp.t("TimeSpanStart", 0);
        gp.t("TimeSpanStop", spanStop);
        gp.d("CustomFrameRate", fps);
    }
    int64_t docId = newId();
    {
        Node& d = root.add("Documents");
        d.add("Count").I(1);
        Node& doc = d.add("Document").L(docId).S("Scene").S("Scene");
        P70 dp(doc);
        dp.p("SourceObject", "object", "", "");
        dp.s("ActiveAnimStackName", anims.empty() ? "" : anims[0]->name);
        doc.add("RootNode").L(0);
    }
    root.add("References");

    Node objects("Objects");
    std::map<std::string, int> counts;
    auto obj = [&](const char* type, int64_t id, const std::string& name, const std::string& cls, const std::string& sub) -> Node& {
        counts[type]++;
        return objects.add(type).L(id).S(nc(name, cls)).S(sub);
    };

    // ---- textures (PNG files + Video/Texture objects)
    fs::create_directories(dir / texDir);
    std::vector<std::string> texFile;
    std::vector<int64_t> videoId(m.images.size()), texId(m.images.size(), 0);
    {
        Unique u;
        for (size_t i = 0; i < m.images.size(); ++i) {
            const Image& im = m.images[i];
            texFile.push_back(u(fileSafe(im.name)) + ".png");
            fs::path tp = dir / texDir / texFile.back();
            std::vector<unsigned char> png;
            if (!im.rgba.empty()) png = encodePng(im.rgba, im.width, im.height);
            if (!png.empty()) {
                std::ofstream f(tp, std::ios::binary);
                f.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
                written.push_back(tp.string());
            }
            std::string rel = texDir + "/" + texFile.back();
            std::string abs = fs::absolute(tp).string();
            videoId[i] = newId();
            Node& v = obj("Video", videoId[i], im.name, "Video", "Clip");
            v.add("Type").S("Clip");
            P70 vp(v);
            vp.s("Path", abs, "KString", "XRefUrl");
            vp.s("RelPath", rel, "KString", "XRefUrl");
            v.add("UseMipMap").I(0);
            v.add("Filename").S(abs);
            v.add("RelativeFilename").S(rel);
            if (opt.embedTextures && !png.empty()) v.add("Content").R(std::string(png.begin(), png.end()));
        }
    }

    // ---- materials
    std::vector<int64_t> matId(m.materials.size());
    for (size_t i = 0; i < m.materials.size(); ++i) {
        const Material& mt = m.materials[i];
        matId[i] = newId();
        Node& n = obj("Material", matId[i], mt.name.empty() ? "material_" + std::to_string(i) : mt.name, "Material", "");
        n.add("Version").I(102);
        n.add("ShadingModel").S(mt.sdr.valid && !mt.lighting ? "lambert" : "phong");
        n.add("MultiLayer").I(0);
        P70 mp(n);
        bool unlit = mt.sdr.valid && !mt.lighting;
        Vec3 dif{mt.diffuse.x, mt.diffuse.y, mt.diffuse.z}, amb{mt.ambient.x, mt.ambient.y, mt.ambient.z};
        bool spec = mt.useSpecular || mt.sdr.valid;
        if (unlit) { mp.c("EmissiveColor", dif); mp.d("EmissiveFactor", 1.0); }
        mp.c("AmbientColor", amb);
        mp.d("AmbientFactor", 1.0);
        mp.c("DiffuseColor", dif);
        mp.d("DiffuseFactor", 1.0);
        float a = std::clamp(mt.alpha, 0.f, 1.f);
        mp.c("TransparentColor", {1, 1, 1});
        mp.d("TransparencyFactor", 1.0 - a);
        mp.d("Opacity", a);
        if (spec) {
            mp.c("SpecularColor", {mt.specular.x, mt.specular.y, mt.specular.z});
            mp.d("SpecularFactor", 1.0);
        } else {
            mp.c("SpecularColor", {0, 0, 0});
            mp.d("SpecularFactor", 0.0);
        }
        mp.d("Shininess", mt.shininess);
        mp.d("ShininessExponent", mt.shininess);
        mp.c("Emissive", unlit ? dif : Vec3(0, 0, 0), "Vector3D", "Vector");
        mp.c("Ambient", amb, "Vector3D", "Vector");
        mp.c("Diffuse", dif, "Vector3D", "Vector");
        mp.c("Specular", spec ? Vec3(mt.specular.x, mt.specular.y, mt.specular.z) : Vec3(0, 0, 0), "Vector3D", "Vector");
        mp.d("Shininess", mt.shininess);
        mp.d("Opacity", a);

        if (const TexLayer* bl = baseLayer(mt)) {
            int64_t tid = newId();
            const Image& im = m.images[size_t(bl->image)];
            Node& t = obj("Texture", tid, im.name, "Texture", "");
            t.add("Type").S("TextureVideoClip");
            t.add("Version").I(202);
            t.add("TextureName").S(nc(im.name, "Texture"));
            P70 tp(t);
            tp.s("UVSet", "UVSet" + std::to_string(std::clamp(bl->uvSet, 0, 3)));
            tp.e("WrapModeU", bl->wrapS == 0 ? 1 : 0);  // 0 repeat, 1 clamp (mirror has no FBX mode)
            tp.e("WrapModeV", bl->wrapT == 0 ? 1 : 0);
            tp.b("UseMaterial", true);
            t.add("Media").S(nc(im.name, "Video"));
            t.add("FileName").S(fs::absolute(dir / texDir / texFile[size_t(bl->image)]).string());
            t.add("RelativeFilename").S(texDir + "/" + texFile[size_t(bl->image)]);
            t.add("ModelUVTranslation").D(0).D(0);
            t.add("ModelUVScaling").D(1).D(1);
            t.add("Texture_Alpha_Source").S(mt.xlu || mt.alphaCutout ? "Alpha_Black" : "None");
            t.add("Cropping").I(0).I(0).I(0).I(0);
            OO(videoId[size_t(bl->image)], tid);
            OP(tid, matId[i], unlit ? "EmissiveColor" : "DiffuseColor");
            if (unlit) {
                // a second texture object so the colour also reaches readers that only use DiffuseColor
                std::vector<Node> body = t.kids;  // copy before obj() moves the node list
                int64_t tid2 = newId();
                Node& t2 = obj("Texture", tid2, im.name + "_diffuse", "Texture", "");
                t2.kids = std::move(body);
                OO(videoId[size_t(bl->image)], tid2);
                OP(tid2, matId[i], "DiffuseColor");
            }
            if (mt.xlu) OP(tid, matId[i], "TransparentColor");
        }
    }

    // ---- skeleton
    size_t nb = m.bones.size();
    std::vector<int64_t> boneId(nb), boneAttr(nb);
    std::vector<std::string> boneName(nb);
    {
        Unique u;
        for (size_t b = 0; b < nb; ++b) boneName[b] = u(m.bones[b].name.empty() ? "bone_" + std::to_string(b) : m.bones[b].name);
    }
    for (size_t b = 0; b < nb; ++b) {
        boneId[b] = newId();
        boneAttr[b] = newId();
        Node& na = obj("NodeAttribute", boneAttr[b], boneName[b], "NodeAttribute", "LimbNode");
        P70 ap(na);
        ap.d("Size", 1.0);
        na.add("TypeFlags").S("Skeleton");
        Node& n = obj("Model", boneId[b], boneName[b], "Model", "LimbNode");
        n.add("Version").I(232);
        P70 mp(n);
        Trs t = trs(exportLocal(b, nodes.local[b]), S, nullptr);
        mp.e("RotationOrder", 0);
        mp.i("DefaultAttributeIndex", 0);
        mp.e("InheritType", 1);
        mp.v("Lcl Translation", t.t, "Lcl Translation");
        mp.v("Lcl Rotation", t.r, "Lcl Rotation");
        mp.v("Lcl Scaling", t.s, "Lcl Scaling");
        n.add("Shading").C(true);
        n.add("Culling").S("CullingOff");
        OO(boneAttr[b], boneId[b]);
        OO(boneId[b], m.bones[b].parent >= 0 ? boneId[size_t(m.bones[b].parent)] : 0);
    }

    // ---- meshes
    std::vector<int64_t> meshModel;
    std::vector<std::pair<int64_t, Mat4>> poseNodes;
    for (size_t b = 0; b < nb; ++b) poseNodes.emplace_back(boneId[b], bindW[b]);
    Unique meshNames;
    for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
        const Mesh& me = m.meshes[mi];
        bool hidden = !me.visible || (me.ownerBone >= 0 && m.bones[size_t(me.ownerBone)].hidden);
        if (hidden && !opt.hiddenMeshes) continue;
        if (me.indices.size() < 3) continue;
        std::string name = meshNames(me.name.empty() ? "mesh_" + std::to_string(mi) : me.name);
        std::vector<Vec3> pos, nrm;
        skinMesh(m, me, bind, pos, nrm);

        int64_t gid = newId(), mid = newId();
        Node& g = obj("Geometry", gid, name, "Geometry", "Mesh");
        g.add("Properties70");
        std::vector<double> v;
        v.reserve(pos.size() * 3);
        for (const Vec3& q : pos) { v.push_back(q.x * S); v.push_back(q.y * S); v.push_back(q.z * S); }
        g.add("Vertices").di(v);
        std::vector<int32_t> pvi, corner;
        size_t nt = me.indices.size() / 3;
        for (size_t t = 0; t < nt; ++t) {
            // GX front faces are clockwise; FBX's are counter-clockwise
            int32_t a = int32_t(me.indices[t * 3]), b = int32_t(me.indices[t * 3 + 2]), c = int32_t(me.indices[t * 3 + 1]);
            pvi.push_back(a); pvi.push_back(b); pvi.push_back(~c);
            corner.push_back(a); corner.push_back(b); corner.push_back(c);
        }
        g.add("PolygonVertexIndex").ii(pvi);
        g.add("GeometryVersion").I(124);
        {
            Node& ln = g.add("LayerElementNormal").I(0);
            ln.add("Version").I(101);
            ln.add("Name").S("");
            ln.add("MappingInformationType").S("ByPolygonVertex");
            ln.add("ReferenceInformationType").S("Direct");
            std::vector<double> nv;
            for (int32_t k : corner) { Vec3 q = normalize(nrm[size_t(k)]); nv.push_back(q.x); nv.push_back(q.y); nv.push_back(q.z); }
            ln.add("Normals").di(nv);
        }
        int uvs = std::clamp(me.uvCount, 0, 4);
        for (int s = 0; s < uvs; ++s) {
            Node& lu = g.add("LayerElementUV").I(s);
            lu.add("Version").I(101);
            lu.add("Name").S("UVSet" + std::to_string(s));
            lu.add("MappingInformationType").S("ByPolygonVertex");
            lu.add("ReferenceInformationType").S("IndexToDirect");
            std::vector<double> uv;
            for (const Vertex& vx : me.verts) { uv.push_back(vx.uv[s].x); uv.push_back(1.0 - vx.uv[s].y); }
            lu.add("UV").di(uv);
            lu.add("UVIndex").ii(corner);
        }
        if (me.hasColor) {
            Node& lc = g.add("LayerElementColor").I(0);
            lc.add("Version").I(101);
            lc.add("Name").S("Col");
            lc.add("MappingInformationType").S("ByPolygonVertex");
            lc.add("ReferenceInformationType").S("IndexToDirect");
            std::vector<double> col;
            for (const Vertex& vx : me.verts) for (float k : {vx.color.x, vx.color.y, vx.color.z, vx.color.w}) col.push_back(k);
            lc.add("Colors").di(col);
            lc.add("ColorIndex").ii(corner);
        }
        if (me.material >= 0) {
            Node& lm = g.add("LayerElementMaterial").I(0);
            lm.add("Version").I(101);
            lm.add("Name").S("");
            lm.add("MappingInformationType").S("AllSame");
            lm.add("ReferenceInformationType").S("IndexToDirect");
            lm.add("Materials").ii({0});
        }
        for (int s = 0; s < std::max(1, uvs); ++s) {
            Node& l = g.add("Layer").I(s);
            l.add("Version").I(100);
            auto le = [&](const char* type, int idx) {
                Node& e = l.add("LayerElement");
                e.add("Type").S(type);
                e.add("TypedIndex").I(idx);
            };
            if (s == 0) {
                le("LayerElementNormal", 0);
                if (me.hasColor) le("LayerElementColor", 0);
                if (me.material >= 0) le("LayerElementMaterial", 0);
            }
            if (s < uvs) le("LayerElementUV", s);
        }

        Node& mn = obj("Model", mid, name, "Model", "Mesh");
        mn.add("Version").I(232);
        P70 mp(mn);
        mp.e("RotationOrder", 0);
        mp.i("DefaultAttributeIndex", 0);
        mp.v("Lcl Translation", {0, 0, 0}, "Lcl Translation");
        mp.v("Lcl Rotation", {0, 0, 0}, "Lcl Rotation");
        mp.v("Lcl Scaling", {1, 1, 1}, "Lcl Scaling");
        if (hidden) mp.d("Visibility", 0.0, "Visibility", "", "A");
        mn.add("Shading").C(true);
        mn.add("Culling").S(me.cull == 0 ? "CullingOff" : "CullingOnCCW");
        OO(gid, mid);
        OO(mid, 0);
        if (me.material >= 0) OO(matId[size_t(me.material)], mid);
        poseNodes.emplace_back(mid, Mat4());
        meshModel.push_back(mid);

        // skin: one cluster per bone that has weight on this mesh
        std::map<int, std::pair<std::vector<int32_t>, std::vector<double>>> clusters;
        for (size_t vi = 0; vi < me.verts.size(); ++vi) {
            const Vertex& vx = me.verts[vi];
            float sum = 0;
            for (int j = 0; j < vx.nInf; ++j) sum += std::max(0.f, vx.weight[j]);
            if (!vx.nInf || sum <= 0) {
                auto& c = clusters[std::max(0, me.ownerBone)];
                c.first.push_back(int32_t(vi));
                c.second.push_back(1.0);
                continue;
            }
            std::map<int, float> acc;
            for (int j = 0; j < vx.nInf; ++j) if (vx.weight[j] > 0) acc[vx.bone[j]] += vx.weight[j] / sum;
            for (auto& [bone, w] : acc) {
                auto& c = clusters[bone];
                c.first.push_back(int32_t(vi));
                c.second.push_back(w);
            }
        }
        if (nb && !clusters.empty()) {
            int64_t skin = newId();
            Node& sk = obj("Deformer", skin, name, "Deformer", "Skin");
            sk.add("Version").I(101);
            sk.add("Link_DeformAcuracy").D(50.0);
            OO(skin, gid);
            for (auto& [bone, data] : clusters) {
                if (bone < 0 || size_t(bone) >= nb) continue;
                int64_t cid = newId();
                Node& c = obj("Deformer", cid, name + "_" + boneName[size_t(bone)], "SubDeformer", "Cluster");
                c.add("Version").I(100);
                c.add("UserData").S("").S("");
                c.add("Indexes").ii(data.first);
                c.add("Weights").di(data.second);
                // stored in bone space (the SDK's GetTransformMatrix gives it back in global space):
                // inverse(TransformLink) x mesh global (identity)
                Mat4 link = bindW[size_t(bone)];
                for (int r = 0; r < 3; ++r) link.at(r, 3) *= S;
                c.add("Transform").di(mat16(link.inverse(), 1.f));
                c.add("TransformLink").di(mat16(link, 1.f));
                c.add("TransformAssociateModel").di(mat16(Mat4(), 1.f));
                OO(cid, skin);
                OO(boneId[size_t(bone)], cid);
            }
        }

        // blend shapes
        if (!me.morphs.empty()) {
            int64_t bs = newId();
            Node& bsn = obj("Deformer", bs, name, "Deformer", "BlendShape");
            bsn.add("Version").I(100);
            OO(bs, gid);
            Unique mnames;
            for (const MorphTarget& mt : me.morphs) {
                Mesh tmp = me;
                for (size_t k = 0; k < tmp.verts.size() && k < mt.pos.size(); ++k) tmp.verts[k].pos = mt.pos[k];
                for (size_t k = 0; k < tmp.verts.size() && k < mt.nrm.size(); ++k) tmp.verts[k].nrm = mt.nrm[k];
                std::vector<Vec3> mp2, mn2;
                skinMesh(m, tmp, bind, mp2, mn2);
                std::vector<int32_t> idx;
                std::vector<double> off, noff;
                for (size_t k = 0; k < mp2.size(); ++k) {
                    Vec3 d = (mp2[k] - pos[k]) * S;
                    if (std::fabs(d.x) + std::fabs(d.y) + std::fabs(d.z) < 1e-7f) continue;
                    idx.push_back(int32_t(k));
                    off.push_back(d.x); off.push_back(d.y); off.push_back(d.z);
                    Vec3 dn = normalize(mn2[k]) - normalize(nrm[k]);
                    noff.push_back(dn.x); noff.push_back(dn.y); noff.push_back(dn.z);
                }
                std::string sn = mnames(mt.name.empty() ? name + "_shape" : mt.name);
                int64_t ch = newId(), sh = newId();
                Node& chn = obj("Deformer", ch, sn, "SubDeformer", "BlendShapeChannel");
                chn.add("Version").I(100);
                chn.add("DeformPercent").D(0.0);
                chn.add("FullWeights").di({100.0});
                Node& shn = obj("Geometry", sh, sn, "Geometry", "Shape");
                shn.add("Version").I(100);
                shn.add("Indexes").ii(idx);
                shn.add("Vertices").di(off);
                shn.add("Normals").di(noff);
                OO(sh, ch);
                OO(ch, bs);
            }
        }
    }

    // ---- bind pose
    {
        int64_t pid = newId();
        Node& pn = obj("Pose", pid, "BindPose", "Pose", "BindPose");
        pn.add("Type").S("BindPose");
        pn.add("Version").I(100);
        pn.add("NbPoseNodes").I(int32_t(poseNodes.size()));
        for (auto& [id, M] : poseNodes) {
            Node& n = pn.add("PoseNode");
            n.add("Node").L(id);
            n.add("Matrix").di(mat16(M, S));
        }
    }

    // ---- animations
    for (const Animation* a : anims) {
        int frames = std::max(1, int(std::ceil(a->frameCount - 1e-3f))) + 1;
        double afps = a->fps > 0 ? a->fps : 60.0;
        int64_t stop = int64_t(double(frames - 1) / afps * double(KTIME));
        int64_t stack = newId(), layer = newId();
        Node& sn = obj("AnimationStack", stack, a->name, "AnimStack", "");
        P70 spp(sn);
        spp.t("LocalStart", 0); spp.t("LocalStop", stop);
        spp.t("ReferenceStart", 0); spp.t("ReferenceStop", stop);
        obj("AnimationLayer", layer, "BaseLayer", "AnimLayer", "");
        OO(layer, stack);
        std::vector<std::vector<Trs>> keys(nb);
        Pose pz;
        for (int f = 0; f < frames; ++f) {
            evaluatePose(m, a, float(f), pz);
            for (size_t b = 0; b < nb; ++b) keys[b].push_back(trs(exportLocal(b, pz.local[b]), S, f ? &keys[b].back() : nullptr));
        }
        std::vector<int64_t> times;
        for (int f = 0; f < frames; ++f) times.push_back(int64_t(double(f) / afps * double(KTIME) + 0.5));
        for (size_t b = 0; b < nb; ++b) {
            for (int ch = 0; ch < 3; ++ch) {
                static const char* cn[] = {"T", "R", "S"};
                static const char* prop[] = {"Lcl Translation", "Lcl Rotation", "Lcl Scaling"};
                auto comp = [&](const Trs& t) { return ch == 0 ? t.t : ch == 1 ? t.r : t.s; };
                int64_t cnode = newId();
                Node& cnn = obj("AnimationCurveNode", cnode, cn[ch], "AnimCurveNode", "");
                P70 cp(cnn);
                Vec3 v0 = comp(keys[b][0]);
                cp.d("d|X", v0.x, "Number", "", "A");
                cp.d("d|Y", v0.y, "Number", "", "A");
                cp.d("d|Z", v0.z, "Number", "", "A");
                OO(cnode, layer);
                OP(cnode, boneId[b], prop[ch]);
                for (int axis = 0; axis < 3; ++axis) {
                    int64_t cv = newId();
                    Node& c = obj("AnimationCurve", cv, "", "AnimCurve", "");
                    std::vector<float> vals;
                    for (const Trs& t : keys[b]) vals.push_back(comp(t)[axis]);
                    // a channel that never changes needs one key
                    bool constant = true;
                    for (float x : vals) if (std::fabs(x - vals[0]) > 1e-6f * std::max(1.f, std::fabs(vals[0]))) constant = false;
                    std::vector<int64_t> kt = times;
                    if (constant) { vals.resize(1); kt.resize(1); }
                    c.add("Default").D(vals[0]);
                    c.add("KeyVer").I(4008);
                    c.add("KeyTime").li(kt);
                    c.add("KeyValueFloat").fi(vals);
                    c.add("KeyAttrFlags").ii({int32_t(1 << 2 | 1 << 8 | 1 << 13 | 1 << 14)});
                    c.add("KeyAttrDataFloat").fi({0.f, 0.f, 9.419963346924634e-30f, 0.f});
                    c.add("KeyAttrRefCount").ii({int32_t(vals.size())});
                    static const char* ax[] = {"d|X", "d|Y", "d|Z"};
                    OP(cv, cnode, ax[axis]);
                }
            }
        }
    }

    // ---- definitions (object counts per type)
    {
        Node& d = root.add("Definitions");
        d.add("Version").I(100);
        int total = 1;
        for (auto& kv : counts) total += kv.second;
        d.add("Count").I(total);
        d.add("ObjectType").S("GlobalSettings").add("Count").I(1);
        for (auto& kv : counts) d.add("ObjectType").S(kv.first).add("Count").I(kv.second);
    }
    root.kids.push_back(std::move(objects));
    root.kids.push_back(std::move(conn));
    {
        Node& t = root.add("Takes");
        t.add("Current").S(anims.empty() ? "" : anims[0]->name);
        for (const Animation* a : anims) {
            int frames = std::max(1, int(std::ceil(a->frameCount - 1e-3f))) + 1;
            int64_t stop = int64_t(double(frames - 1) / (a->fps > 0 ? a->fps : 60.0) * double(KTIME));
            Node& tk = t.add("Take").S(a->name);
            tk.add("FileName").S(fileSafe(a->name) + ".tak");
            tk.add("LocalTime").L(0).L(stop);
            tk.add("ReferenceTime").L(0).L(stop);
        }
    }

    std::string data = serialize(root);
    std::ofstream f(p, std::ios::binary);
    if (!f) throw FormatError("cannot write " + p.string());
    f.write(data.data(), std::streamsize(data.size()));
    written.push_back(p.string());
    return written;
}

}  // namespace fv
