// FBX reader (binary 7.x, including zlib-compressed arrays and the 64-bit
// records of 7.5+, and ASCII FBX).
//
// Models: LimbNode / Null / Root / other non-mesh models become bones, Mesh
// models carry geometry. Node transforms follow the FBX SDK formula
//   L = T * Roff * Rp * Rpre * R * Rpost^-1 * Rp^-1 * Soff * Sp * S * Sp^-1
// with every Euler rotation order; geometric transforms apply to the mesh only.
// Skins: clusters (Indexes, Weights, TransformLink = bone bind matrix,
// Transform = mesh bind matrix in bone space). Blend shapes: Shape geometries.
// Materials: DiffuseColor / Opacity / TransparencyFactor / specular, the
// texture connected to DiffuseColor (file or embedded Video content).
// Animations: one per AnimationStack (first layer), Lcl Translation / Rotation
// / Scaling curves sampled linearly at the file's frame rate.
// GlobalSettings axes are converted to Y-up.
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>

#include "import/import.h"
#include "util/binary.h"
#include "util/image_io.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

constexpr double KTIME = 46186158000.0;
constexpr float DEG = 3.14159265358979f / 180.f;

struct Prop {
    char type = 0;      // Y C I F D L S R f d l i b
    double num = 0;
    int64_t i64 = 0;
    std::string str;
    std::vector<double> arr;
};
struct FNode {
    std::string name;
    std::vector<Prop> props;
    std::vector<FNode> kids;
    const FNode* child(const std::string& n) const {
        for (auto& k : kids) if (k.name == n) return &k;
        return nullptr;
    }
    const std::vector<double>* array(const std::string& n) const {
        const FNode* c = child(n);
        return c && !c->props.empty() ? &c->props[0].arr : nullptr;
    }
    std::string text(const std::string& n) const {
        const FNode* c = child(n);
        return c && !c->props.empty() ? c->props[0].str : "";
    }
    double number(const std::string& n, double def = 0) const {
        const FNode* c = child(n);
        return c && !c->props.empty() ? c->props[0].num : def;
    }
};

// ---------------------------------------------------------------- binary
struct Bin {
    const Bytes& b;
    size_t o = 0;
    bool wide = false;
    void need(size_t n) { if (o + n > b.size()) throw FormatError("FBX: unexpected end of file"); }
    template <class T> T rd() { need(sizeof(T)); T v; std::memcpy(&v, b.data() + o, sizeof(T)); o += sizeof(T); return v; }
    uint64_t off() { return wide ? rd<uint64_t>() : rd<uint32_t>(); }
    Prop prop() {
        Prop p;
        p.type = char(rd<uint8_t>());
        switch (p.type) {
            case 'Y': p.num = double(p.i64 = rd<int16_t>()); break;
            case 'C': p.num = double(p.i64 = rd<uint8_t>()); break;
            case 'I': p.num = double(p.i64 = rd<int32_t>()); break;
            case 'F': p.num = rd<float>(); break;
            case 'D': p.num = rd<double>(); break;
            case 'L': p.i64 = rd<int64_t>(); p.num = double(p.i64); break;
            case 'S': case 'R': {
                uint32_t n = rd<uint32_t>();
                need(n);
                p.str.assign(reinterpret_cast<const char*>(b.data() + o), n);
                o += n;
                break;
            }
            case 'f': case 'd': case 'l': case 'i': case 'b': {
                uint32_t count = rd<uint32_t>(), enc = rd<uint32_t>(), len = rd<uint32_t>();
                need(len);
                size_t esz = p.type == 'd' || p.type == 'l' ? 8 : p.type == 'b' ? 1 : 4;
                if (uint64_t(count) * esz > (uint64_t(1) << 31)) throw FormatError("FBX: array too large");
                std::vector<uint8_t> raw;
                if (enc == 1) {
                    if (!inflateZlib(b.data() + o, len, size_t(count) * esz, raw) || raw.size() != size_t(count) * esz)
                        throw FormatError("FBX: bad compressed array");
                } else {
                    if (size_t(count) * esz > len) throw FormatError("FBX: array shorter than its count");
                    raw.assign(b.data() + o, b.data() + o + size_t(count) * esz);
                }
                o += len;
                p.arr.resize(count);
                for (size_t k = 0; k < count; ++k) {
                    const uint8_t* q = raw.data() + k * esz;
                    switch (p.type) {
                        case 'f': { float v; std::memcpy(&v, q, 4); p.arr[k] = v; break; }
                        case 'd': { double v; std::memcpy(&v, q, 8); p.arr[k] = v; break; }
                        case 'l': { int64_t v; std::memcpy(&v, q, 8); p.arr[k] = double(v); break; }
                        case 'i': { int32_t v; std::memcpy(&v, q, 4); p.arr[k] = v; break; }
                        default: p.arr[k] = *q;
                    }
                }
                break;
            }
            default: throw FormatError(std::string("FBX: unknown property type '") + p.type + "'");
        }
        return p;
    }
    // false at a null record
    bool node(FNode& n, int depth) {
        if (depth > 64) throw FormatError("FBX: nesting too deep");
        uint64_t end = off(), np = off(), plen = off();
        uint8_t nl = rd<uint8_t>();
        if (end == 0 && np == 0 && plen == 0 && nl == 0) return false;
        need(nl);
        n.name.assign(reinterpret_cast<const char*>(b.data() + o), nl);
        o += nl;
        size_t propsEnd = o + size_t(plen);
        for (uint64_t k = 0; k < np; ++k) n.props.push_back(prop());
        o = propsEnd;
        while (o < end) {
            FNode c;
            if (!node(c, depth + 1)) break;
            n.kids.push_back(std::move(c));
        }
        if (end > b.size() || end < o) throw FormatError("FBX: bad record end offset");
        o = size_t(end);
        return true;
    }
};

// ---------------------------------------------------------------- ASCII
struct Ascii {
    const std::string& t;
    size_t i = 0;
    void ws() {
        for (;;) {
            while (i < t.size() && std::isspace(uint8_t(t[i]))) ++i;
            if (i < t.size() && t[i] == ';') { while (i < t.size() && t[i] != '\n') ++i; continue; }
            break;
        }
    }
    std::string ident() {
        size_t s = i;
        while (i < t.size() && (std::isalnum(uint8_t(t[i])) || t[i] == '_' || t[i] == '|' || t[i] == '-')) ++i;
        return t.substr(s, i - s);
    }
    Prop value() {
        Prop p;
        ws();
        if (i < t.size() && t[i] == '"') {
            size_t e = t.find('"', i + 1);
            if (e == std::string::npos) throw FormatError("FBX: unterminated string");
            p.type = 'S';
            p.str = t.substr(i + 1, e - i - 1);
            i = e + 1;
            // ASCII "Name::Class" -> binary "Name\0\1Class"
            size_t c = p.str.find("::");
            if (c != std::string::npos) p.str = p.str.substr(c + 2) + std::string("\0\1", 2) + p.str.substr(0, c);
            return p;
        }
        if (i < t.size() && t[i] == '*') {  // *N { a: ... }
            ++i;
            size_t n = size_t(std::strtoull(t.c_str() + i, nullptr, 10));
            while (i < t.size() && t[i] != '{') ++i;
            ++i;
            ws();
            if (t.compare(i, 2, "a:") == 0) i += 2;
            p.type = 'd';
            p.arr.reserve(std::min<size_t>(n, 1 << 24));
            while (i < t.size() && t[i] != '}') {
                ws();
                const char* s = t.c_str() + i;
                char* e = nullptr;
                double v = std::strtod(s, &e);
                if (e == s) { ++i; continue; }
                p.arr.push_back(v);
                i += size_t(e - s);
                ws();
                if (i < t.size() && t[i] == ',') ++i;
            }
            ++i;
            return p;
        }
        const char* s = t.c_str() + i;
        char* e = nullptr;
        double v = std::strtod(s, &e);
        if (e != s) {
            p.type = 'D';
            p.num = v;
            p.i64 = int64_t(std::strtoll(s, nullptr, 10));
            if (std::fabs(v) < 9e15) p.i64 = int64_t(v);
            i += size_t(e - s);
            return p;
        }
        p.type = 'S';
        p.str = ident();  // bare word (T, Y, ...)
        if (p.str.empty()) ++i;
        return p;
    }
    void block(FNode& parent, int depth) {
        if (depth > 64) throw FormatError("FBX: nesting too deep");
        for (;;) {
            ws();
            if (i >= t.size()) return;
            if (t[i] == '}') { ++i; return; }
            FNode n;
            n.name = ident();
            if (n.name.empty()) { ++i; continue; }
            ws();
            if (i < t.size() && t[i] == ':') ++i;
            for (;;) {
                ws();
                if (i >= t.size() || t[i] == '{' || t[i] == '}' || t[i] == '\n') break;
                size_t before = i;
                n.props.push_back(value());
                // a value list ends at the end of the line
                size_t j = i;
                while (j < t.size() && (t[j] == ' ' || t[j] == '\t' || t[j] == '\r')) ++j;
                if (j < t.size() && t[j] == ',') { i = j + 1; continue; }
                i = j;
                if (i == before) ++i;
                break;
            }
            ws();
            if (i < t.size() && t[i] == '{') { ++i; block(n, depth + 1); }
            parent.kids.push_back(std::move(n));
        }
    }
};

// ---------------------------------------------------------------- helpers
struct P70 {
    std::map<std::string, std::vector<Prop>> v;
    void read(const FNode* n) {
        const FNode* p = n ? n->child("Properties70") : nullptr;
        if (!p) p = n ? n->child("Properties60") : nullptr;
        if (!p) return;
        for (const FNode& q : p->kids)
            if (!q.props.empty()) v[q.props[0].str] = std::vector<Prop>(q.props.begin() + std::min<size_t>(4, q.props.size()), q.props.end());
    }
    bool has(const std::string& k) const { return v.count(k) != 0; }
    double num(const std::string& k, double def) const {
        auto it = v.find(k);
        return it != v.end() && !it->second.empty() ? it->second[0].num : def;
    }
    Vec3 vec(const std::string& k, Vec3 def) const {
        auto it = v.find(k);
        if (it == v.end() || it->second.size() < 3) return def;
        return {float(it->second[0].num), float(it->second[1].num), float(it->second[2].num)};
    }
    std::string str(const std::string& k) const {
        auto it = v.find(k);
        return it != v.end() && !it->second.empty() ? it->second[0].str : "";
    }
};

Mat4 euler(const Vec3& deg, int order) {
    Mat4 X = Mat4::rotateXYZ({deg.x * DEG, 0, 0}), Y = Mat4::rotateXYZ({0, deg.y * DEG, 0}), Z = Mat4::rotateXYZ({0, 0, deg.z * DEG});
    switch (order) {  // eEulerXYZ applies X first: Z * Y * X
        case 1: return Y * Z * X;  // XZY
        case 2: return X * Z * Y;  // YZX
        case 3: return Z * X * Y;  // YXZ
        case 4: return Y * X * Z;  // ZXY
        case 5: return X * Y * Z;  // ZYX
        default: return Z * Y * X;
    }
}

struct Obj { int64_t id; std::string name, cls, sub; const FNode* n; P70 p; };

std::string objName(const std::string& s) {
    size_t z = s.find(std::string("\0\1", 2));
    return z == std::string::npos ? s : s.substr(0, z);
}

}  // namespace

void readFbx(const std::string& path, ImportScene& s) {
    Bytes raw = readFile(path);
    FNode root;
    s.container = "FBX";
    if (raw.size() > 27 && std::memcmp(raw.data(), "Kaydara FBX Binary", 18) == 0) {
        uint32_t version;
        std::memcpy(&version, raw.data() + 23, 4);
        Bin bin{raw, 27, version >= 7500};
        while (bin.o < raw.size()) {
            FNode n;
            if (!bin.node(n, 0)) break;
            root.kids.push_back(std::move(n));
        }
        s.container = "FBX " + std::to_string(version / 1000) + "." + std::to_string(version % 1000 / 100) + " (binary)";
    } else {
        std::string text(raw.begin(), raw.end());
        if (text.find("FBXHeaderExtension") == std::string::npos) throw FormatError(path + " is not an FBX file");
        Ascii a{text};
        a.block(root, 0);
        s.container = "FBX (ASCII)";
    }

    // ---- objects and connections
    std::map<int64_t, Obj> objs;
    if (const FNode* on = root.child("Objects"))
        for (const FNode& n : on->kids) {
            if (n.props.empty()) continue;
            Obj o;
            o.n = &n;
            o.cls = n.name;
            o.id = n.props[0].type == 'S' ? int64_t(std::hash<std::string>()(n.props[0].str)) : n.props[0].i64;
            size_t nameProp = n.props[0].type == 'S' ? 0 : 1;
            o.name = nameProp < n.props.size() ? objName(n.props[nameProp].str) : "";
            o.sub = nameProp + 1 < n.props.size() ? n.props[nameProp + 1].str : "";
            o.p.read(&n);
            objs[o.id] = std::move(o);
        }
    struct Conn { int64_t child, parent; std::string prop; bool op; };
    std::vector<Conn> conns;
    if (const FNode* cn = root.child("Connections"))
        for (const FNode& c : cn->kids) {
            if (c.props.size() < 3) continue;
            auto idOf = [](const Prop& p) { return p.type == 'S' ? int64_t(std::hash<std::string>()(p.str)) : p.i64; };
            conns.push_back({idOf(c.props[1]), idOf(c.props[2]), c.props.size() > 3 ? c.props[3].str : "", c.props[0].str == "OP"});
        }
    auto parentsOf = [&](int64_t id, const char* cls) {
        std::vector<int64_t> r;
        for (auto& c : conns) if (c.child == id) { auto it = objs.find(c.parent); if (it != objs.end() && (!cls || it->second.cls == cls)) r.push_back(c.parent); }
        return r;
    };
    auto childrenOf = [&](int64_t id, const char* cls) {
        std::vector<int64_t> r;
        for (auto& c : conns) if (c.parent == id) { auto it = objs.find(c.child); if (it != objs.end() && (!cls || it->second.cls == cls)) r.push_back(c.child); }
        return r;
    };

    // ---- global settings
    P70 gs;
    gs.read(root.child("GlobalSettings"));
    double fps = 30;
    {
        static const double modes[] = {30, 120, 100, 60, 50, 48, 30, 30, 29.97, 30, 25, 24, 1000, 23.976, 30, 96, 72, 59.94, 119.88};
        int tm = int(gs.num("TimeMode", 0));
        fps = tm == 14 ? gs.num("CustomFrameRate", 30) : (tm >= 0 && tm < 19 ? modes[tm] : 30);
        if (fps <= 0) fps = 30;
    }

    // ---- models: rest locals
    std::vector<int64_t> models;
    for (auto& [id, o] : objs) if (o.cls == "Model") models.push_back(id);
    std::map<int64_t, int64_t> modelParent;
    for (int64_t m : models) {
        modelParent[m] = 0;
        for (int64_t p : parentsOf(m, "Model")) modelParent[m] = p;
    }
    auto localOf = [&](const Obj& o, const Vec3* t, const Vec3* r, const Vec3* sc) {
        const P70& p = o.p;
        Vec3 T = t ? *t : p.vec("Lcl Translation", {0, 0, 0});
        Vec3 R = r ? *r : p.vec("Lcl Rotation", {0, 0, 0});
        Vec3 S = sc ? *sc : p.vec("Lcl Scaling", {1, 1, 1});
        int order = int(p.num("RotationOrder", 0));
        Mat4 Roff = Mat4::translate(p.vec("RotationOffset", {0, 0, 0})), Rp = Mat4::translate(p.vec("RotationPivot", {0, 0, 0}));
        Mat4 Soff = Mat4::translate(p.vec("ScalingOffset", {0, 0, 0})), Sp = Mat4::translate(p.vec("ScalingPivot", {0, 0, 0}));
        Mat4 Rpre = euler(p.vec("PreRotation", {0, 0, 0}), 0), Rpost = euler(p.vec("PostRotation", {0, 0, 0}), 0);
        return Mat4::translate(T) * Roff * Rp * Rpre * euler(R, order) * Rpost.inverse() * Rp.inverse() * Soff * Sp * Mat4::scale(S) * Sp.inverse();
    };
    std::map<int64_t, Mat4> restLocal, restWorldM;
    for (int64_t m : models) restLocal[m] = localOf(objs[m], nullptr, nullptr, nullptr);
    std::function<Mat4(int64_t, std::map<int64_t, Mat4>&, std::map<int64_t, Mat4>&)> worldOf =
        [&](int64_t m, std::map<int64_t, Mat4>& loc, std::map<int64_t, Mat4>& cache) -> Mat4 {
        auto it = cache.find(m);
        if (it != cache.end()) return it->second;
        cache[m] = Mat4();  // cycle guard
        int64_t p = modelParent[m];
        Mat4 w = p && objs.count(p) ? worldOf(p, loc, cache) * loc[m] : loc[m];
        cache[m] = w;
        return w;
    };
    for (int64_t m : models) worldOf(m, restLocal, restWorldM);

    // bones: every model that is not a mesh, camera or light
    std::map<int64_t, int> boneIndex;
    std::vector<int64_t> boneModel;
    for (int64_t m : models) {
        const std::string& sub = objs[m].sub;
        if (sub == "Mesh" || sub == "Camera" || sub == "Light" || sub == "CameraSwitcher") continue;
        boneIndex[m] = int(boneModel.size());
        boneModel.push_back(m);
    }
    auto boneParentModel = [&](int64_t m) {
        for (int64_t p = modelParent[m]; p; p = modelParent[p]) if (boneIndex.count(p)) return p;
        return int64_t(0);
    };
    for (int64_t m : boneModel) {
        IBone b;
        b.name = objs[m].name;
        int64_t pm = boneParentModel(m);
        b.parent = pm ? boneIndex[pm] : -1;
        b.local = pm ? restWorldM[pm].inverse() * restWorldM[m] : restWorldM[m];
        s.bones.push_back(b);
    }

    // ---- textures and materials
    std::map<int64_t, int> imageOf;
    fs::path dir = fs::u8path(path).parent_path();
    auto textureImage = [&](int64_t tex) -> int {
        auto it = imageOf.find(tex);
        if (it != imageOf.end()) return it->second;
        const Obj& t = objs[tex];
        IImage img;
        bool ok = false;
        for (int64_t v : childrenOf(tex, "Video")) {
            const FNode* c = objs[v].n->child("Content");
            if (c && !c->props.empty() && !c->props[0].str.empty()) {
                std::vector<uint8_t> bytes(c->props[0].str.begin(), c->props[0].str.end());
                ok = loadImage(bytes, img);
            }
            if (ok) break;
        }
        std::string rel = t.n->text("RelativeFilename"), abs = t.n->text("FileName");
        if (!ok) {
            std::replace(rel.begin(), rel.end(), '\\', '/');
            std::replace(abs.begin(), abs.end(), '\\', '/');
            for (fs::path cand : {dir / fs::u8path(rel), fs::u8path(abs), dir / fs::u8path(abs).filename(), dir / fs::u8path(rel).filename()})
                if (!cand.empty() && loadImageFile(cand.string(), img)) { ok = true; break; }
        }
        int r = -1;
        if (ok) {
            img.name = !rel.empty() ? fs::u8path(rel).stem().string() : !abs.empty() ? fs::u8path(abs).stem().string() : t.name;
            r = int(s.images.size());
            s.images.push_back(std::move(img));
        } else {
            s.notes.push_back("texture not found: " + (rel.empty() ? abs : rel));
        }
        imageOf[tex] = r;
        return r;
    };
    std::map<int64_t, int> matOf;
    std::map<int64_t, std::string> matUvSet;
    auto materialIndex = [&](int64_t mid) -> int {
        auto it = matOf.find(mid);
        if (it != matOf.end()) return it->second;
        const Obj& o = objs[mid];
        IMat im;
        im.name = o.name;
        Vec3 dc = o.p.vec("DiffuseColor", o.p.vec("Diffuse", {0.8f, 0.8f, 0.8f}));
        float df = float(o.p.num("DiffuseFactor", 1));
        im.diffuse = {dc.x * df, dc.y * df, dc.z * df, 1};
        Vec3 sc = o.p.vec("SpecularColor", o.p.vec("Specular", {0, 0, 0}));
        float sf = float(o.p.num("SpecularFactor", 1));
        im.specular = {sc.x * sf, sc.y * sf, sc.z * sf, 1};
        im.shininess = float(o.p.num("ShininessExponent", o.p.num("Shininess", 20)));
        float a = 1;
        if (o.p.has("Opacity")) a = float(o.p.num("Opacity", 1));
        else if (o.p.has("TransparencyFactor")) {
            Vec3 tc = o.p.vec("TransparentColor", {1, 1, 1});
            a = 1 - float(o.p.num("TransparencyFactor", 0)) * (tc.x + tc.y + tc.z) / 3;
        }
        im.diffuse.w = std::clamp(a, 0.f, 1.f);
        im.blend = a < 0.999f;
        im.unlit = o.n->text("ShadingModel") == "unlit";
        for (auto& c : conns) {
            if (c.parent != mid || !c.op) continue;
            auto ot = objs.find(c.child);
            if (ot == objs.end() || ot->second.cls != "Texture") continue;
            if (c.prop == "DiffuseColor" || c.prop == "Diffuse" || c.prop == "Maya|baseColor" || c.prop == "BaseColor" ||
                (c.prop == "EmissiveColor" && im.image < 0)) {
                if (im.image < 0) {
                    im.image = textureImage(c.child);
                    matUvSet[mid] = ot->second.p.str("UVSet");
                    im.wrapS = int(ot->second.p.num("WrapModeU", 0)) == 1 ? 0 : 1;
                    im.wrapT = int(ot->second.p.num("WrapModeV", 0)) == 1 ? 0 : 1;
                }
            }
            if (c.prop == "TransparentColor" || c.prop == "Opacity") im.blend = true;
        }
        // A texture plugged into DiffuseColor replaces the colour in FBX (Max, Maya and
        // Blender all show the texture alone), so the stored colour must not tint it.
        if (im.image >= 0) im.diffuse = {1, 1, 1, im.diffuse.w};
        int r = int(s.mats.size());
        s.mats.push_back(im);
        matOf[mid] = r;
        return r;
    };

    // ---- meshes
    for (int64_t mm : models) {
        const Obj& mo = objs[mm];
        if (mo.sub != "Mesh") continue;
        std::vector<int64_t> geos = childrenOf(mm, "Geometry");
        if (geos.empty()) continue;
        const Obj& g = objs[geos[0]];
        const std::vector<double>* V = g.n->array("Vertices");
        const std::vector<double>* PVI = g.n->array("PolygonVertexIndex");
        if (!V || !PVI) continue;
        size_t ncp = V->size() / 3;
        Mat4 geom = Mat4::translate(mo.p.vec("GeometricTranslation", {0, 0, 0})) * euler(mo.p.vec("GeometricRotation", {0, 0, 0}), 0) *
                    Mat4::scale(mo.p.vec("GeometricScaling", {1, 1, 1}));
        // skin
        std::vector<std::vector<std::pair<int, float>>> cpw(ncp);
        Mat4 meshBind = restWorldM[mm];
        bool skinned = false;
        for (int64_t skin : childrenOf(geos[0], "Deformer")) {
            if (objs[skin].sub != "Skin") continue;
            for (int64_t cl : childrenOf(skin, "Deformer")) {
                const Obj& c = objs[cl];
                if (c.sub != "Cluster") continue;
                int bone = -1;
                for (int64_t bm : childrenOf(cl, "Model")) if (boneIndex.count(bm)) bone = boneIndex[bm];
                if (bone < 0) continue;
                auto readM = [](const std::vector<double>* a) {
                    Mat4 m;
                    if (a && a->size() >= 16) for (int col = 0; col < 4; ++col) for (int r = 0; r < 4; ++r) m.at(r, col) = float((*a)[size_t(col * 4 + r)]);
                    return m;
                };
                Mat4 link = readM(c.n->array("TransformLink")), tr = readM(c.n->array("Transform"));
                if (c.n->array("TransformLink")) {
                    if (!s.bones[size_t(bone)].hasBind) { s.bones[size_t(bone)].hasBind = true; s.bones[size_t(bone)].bindWorld = link; }
                    if (!skinned) meshBind = link * tr;
                }
                skinned = true;
                const auto* idx = c.n->array("Indexes");
                const auto* wts = c.n->array("Weights");
                if (!idx || !wts) continue;
                for (size_t k = 0; k < idx->size() && k < wts->size(); ++k) {
                    size_t cp = size_t((*idx)[k]);
                    if (cp < ncp) cpw[cp].emplace_back(bone, float((*wts)[k]));
                }
            }
        }
        Mat4 M = meshBind * geom;
        if (!skinned) {
            // static mesh: weighted to its nearest bone ancestor, positioned at rest
            int64_t pm = boneParentModel(mm);
            if (pm) for (auto& w : cpw) w = {{boneIndex[pm], 1.f}};
        }
        // layer elements
        struct LE { std::string map, ref; const std::vector<double>* data = nullptr; const std::vector<double>* index = nullptr; int stride = 3; std::string name; };
        auto layer = [&](const char* elem, const char* dataName, const char* idxName, int stride) {
            std::vector<LE> r;
            for (const FNode& k : g.n->kids) {
                if (k.name != elem) continue;
                LE e;
                e.map = k.text("MappingInformationType");
                e.ref = k.text("ReferenceInformationType");
                e.data = k.array(dataName);
                e.index = k.array(idxName);
                e.stride = stride;
                e.name = k.text("Name");
                if (e.data) r.push_back(e);
            }
            return r;
        };
        auto normals = layer("LayerElementNormal", "Normals", "NormalsIndex", 3);
        auto uvs = layer("LayerElementUV", "UV", "UVIndex", 2);
        auto colours = layer("LayerElementColor", "Colors", "ColorIndex", 4);
        auto mats = layer("LayerElementMaterial", "Materials", "", 1);
        auto fetch = [](const LE& e, size_t poly, size_t corner, size_t cp, size_t k) -> double {
            size_t i = e.map == "ByPolygonVertex" ? corner : e.map == "ByPolygon" ? poly : e.map == "AllSame" ? 0 : cp;
            if (e.ref == "IndexToDirect" || e.ref == "Index") {
                if (!e.index || i >= e.index->size()) return 0;
                i = size_t((*e.index)[i]);
            }
            size_t at = i * size_t(e.stride) + k;
            return e.data && at < e.data->size() ? (*e.data)[at] : 0;
        };
        // material per polygon -> one IMesh per material
        std::vector<int64_t> meshMats = childrenOf(mm, "Material");
        std::map<int, size_t> meshFor;
        size_t poly = 0, corner = 0;
        std::vector<std::map<std::vector<float>, uint32_t>> dedupe;
        std::vector<int> polyCorners;
        Mat4 N = M.inverse();
        auto nrmX = [&](Vec3 n) {
            return normalize(Vec3(N.at(0, 0) * n.x + N.at(1, 0) * n.y + N.at(2, 0) * n.z, N.at(0, 1) * n.x + N.at(1, 1) * n.y + N.at(2, 1) * n.z,
                                  N.at(0, 2) * n.x + N.at(1, 2) * n.y + N.at(2, 2) * n.z));
        };
        // blend shapes: control point offsets per shape
        struct Shape { std::string name; std::vector<Vec3> off, noff; };
        std::vector<Shape> shapes;
        for (int64_t bs : childrenOf(geos[0], "Deformer")) {
            if (objs[bs].sub != "BlendShape") continue;
            for (int64_t ch : childrenOf(bs, "Deformer"))
                for (int64_t sh : childrenOf(ch, "Geometry")) {
                    const Obj& so = objs[sh];
                    const auto* idx = so.n->array("Indexes");
                    const auto* vv = so.n->array("Vertices");
                    const auto* nn = so.n->array("Normals");
                    if (!idx || !vv) continue;
                    Shape shp;
                    shp.name = objs[ch].name.empty() ? so.name : objs[ch].name;
                    shp.off.assign(ncp, {0, 0, 0});
                    shp.noff.assign(ncp, {0, 0, 0});
                    for (size_t k = 0; k < idx->size(); ++k) {
                        size_t cp = size_t((*idx)[k]);
                        if (cp >= ncp || k * 3 + 2 >= vv->size()) continue;
                        shp.off[cp] = {float((*vv)[k * 3]), float((*vv)[k * 3 + 1]), float((*vv)[k * 3 + 2])};
                        if (nn && k * 3 + 2 < nn->size()) shp.noff[cp] = {float((*nn)[k * 3]), float((*nn)[k * 3 + 1]), float((*nn)[k * 3 + 2])};
                    }
                    shapes.push_back(std::move(shp));
                }
        }
        size_t first = s.meshes.size();
        std::vector<size_t> corners;
        for (size_t k = 0; k < PVI->size(); ++k) {
            int64_t v = int64_t((*PVI)[k]);
            bool last = v < 0;
            corners.push_back(size_t(last ? ~v : v));
            if (!last) continue;
            int matSlot = mats.empty() ? 0 : int(fetch(mats[0], poly, corner, 0, 0));
            int matId = matSlot >= 0 && size_t(matSlot) < meshMats.size() ? materialIndex(meshMats[size_t(matSlot)]) : -1;
            auto it = meshFor.find(matId);
            if (it == meshFor.end()) {
                IMesh me;
                me.name = mo.name + (meshFor.empty() ? "" : "_" + std::to_string(meshFor.size()));
                me.material = matId;
                me.uvCount = std::max(1, std::min(4, int(uvs.size())));
                me.hasColor = !colours.empty();
                me.hasNormals = !normals.empty();
                me.hidden = mo.p.num("Visibility", 1) < 0.5;
                const FNode* cul = mo.n->child("Culling");
                me.doubleSided = cul && !cul->props.empty() && cul->props[0].str == "CullingOff";
                for (auto& sh : shapes) me.morphs.push_back({sh.name, {}, {}});
                it = meshFor.emplace(matId, s.meshes.size()).first;
                s.meshes.push_back(std::move(me));
                dedupe.emplace_back();
                if (matId >= 0 && matUvSet.count(meshMats[size_t(matSlot)])) {
                    const std::string& set = matUvSet[meshMats[size_t(matSlot)]];
                    for (size_t u = 0; u < uvs.size(); ++u) if (uvs[u].name == set) s.mats[size_t(matId)].uvSet = int(u);
                }
            }
            IMesh& me = s.meshes[it->second];
            auto& dd = dedupe[it->second - first];
            std::vector<uint32_t> ids;
            for (size_t c = 0; c < corners.size(); ++c) {
                size_t cp = corners[c], cr = corner + c;
                std::vector<float> key{float(cp)};
                for (auto& e : normals) for (int k2 = 0; k2 < 3; ++k2) key.push_back(float(fetch(e, poly, cr, cp, size_t(k2))));
                for (auto& e : uvs) for (int k2 = 0; k2 < 2; ++k2) key.push_back(float(fetch(e, poly, cr, cp, size_t(k2))));
                for (auto& e : colours) for (int k2 = 0; k2 < 4; ++k2) key.push_back(float(fetch(e, poly, cr, cp, size_t(k2))));
                auto f = dd.find(key);
                if (f != dd.end()) { ids.push_back(f->second); continue; }
                IVert vx;
                Vec3 p0{cp < ncp ? float((*V)[cp * 3]) : 0, cp < ncp ? float((*V)[cp * 3 + 1]) : 0, cp < ncp ? float((*V)[cp * 3 + 2]) : 0};
                vx.p = M.point(p0);
                size_t q = 1;
                if (!normals.empty()) { vx.n = nrmX({key[q], key[q + 1], key[q + 2]}); q += 3 * normals.size(); }
                for (size_t u = 0; u < uvs.size(); ++u) if (u < 4) vx.uv[u] = {key[1 + 3 * normals.size() + u * 2], 1.f - key[1 + 3 * normals.size() + u * 2 + 1]};
                q = 1 + 3 * normals.size() + 2 * uvs.size();
                if (!colours.empty()) vx.col = {key[q], key[q + 1], key[q + 2], key[q + 3]};
                if (cp < ncp) vx.w = cpw[cp];
                for (size_t k2 = 0; k2 < shapes.size(); ++k2) {
                    Vec3 o2 = cp < ncp ? shapes[k2].off[cp] : Vec3();
                    me.morphs[k2].pos.push_back(M.point(p0 + o2));
                    Vec3 n0 = normals.empty() ? Vec3(0, 1, 0) : Vec3(key[1], key[2], key[3]);
                    me.morphs[k2].nrm.push_back(nrmX(n0 + (cp < ncp ? shapes[k2].noff[cp] : Vec3())));
                }
                uint32_t id = uint32_t(me.v.size());
                me.v.push_back(vx);
                dd[key] = id;
                ids.push_back(id);
            }
            for (size_t c = 1; c + 1 < ids.size(); ++c) me.tri.insert(me.tri.end(), {ids[0], ids[c], ids[c + 1]});
            corner += corners.size();
            corners.clear();
            ++poly;
        }
    }

    // ---- animations
    for (auto& [sid, so] : objs) {
        if (so.cls != "AnimationStack") continue;
        std::vector<int64_t> layers = childrenOf(sid, "AnimationLayer");
        if (layers.empty()) continue;
        if (layers.size() > 1) s.notes.push_back(so.name + ": only the first animation layer is read");
        // curve nodes on models: model -> property -> (axis -> curve)
        struct Track { std::vector<double> t, v; double def = 0; };
        std::map<int64_t, std::map<std::string, std::array<Track, 3>>> tracks;
        std::map<int64_t, std::map<std::string, std::array<bool, 3>>> has;
        double tMin = 1e300, tMax = -1e300;
        for (int64_t cn : childrenOf(layers[0], "AnimationCurveNode")) {
            for (auto& c : conns) {
                if (c.child != cn || !c.op || !objs.count(c.parent) || objs[c.parent].cls != "Model") continue;
                std::string prop = c.prop;
                if (prop != "Lcl Translation" && prop != "Lcl Rotation" && prop != "Lcl Scaling") continue;
                auto& tr = tracks[c.parent][prop];
                auto& hv = has[c.parent][prop];
                for (int ax = 0; ax < 3; ++ax) tr[size_t(ax)].def = objs[cn].p.num(std::string("d|") + char('X' + ax), 0);
                for (auto& cc : conns) {
                    if (cc.parent != cn || !cc.op || !objs.count(cc.child)) continue;
                    int ax = cc.prop == "d|X" ? 0 : cc.prop == "d|Y" ? 1 : cc.prop == "d|Z" ? 2 : -1;
                    if (ax < 0) continue;
                    const FNode* cv = objs[cc.child].n;
                    const auto* kt = cv->array("KeyTime");
                    const auto* kv = cv->array("KeyValueFloat");
                    if (!kt || !kv || kt->empty()) continue;
                    Track& t = tr[size_t(ax)];
                    for (size_t k = 0; k < kt->size() && k < kv->size(); ++k) { t.t.push_back((*kt)[k] / KTIME); t.v.push_back((*kv)[k]); }
                    hv[size_t(ax)] = true;
                    tMin = std::min(tMin, t.t.front());
                    tMax = std::max(tMax, t.t.back());
                }
            }
        }
        if (tracks.empty()) continue;
        P70 sp = so.p;
        if (sp.has("LocalStart") && sp.has("LocalStop")) {
            auto ks = [&](const char* k) { auto it = sp.v.find(k); return it != sp.v.end() && !it->second.empty() ? double(it->second[0].i64) / KTIME : 0.0; };
            double a0 = ks("LocalStart"), a1 = ks("LocalStop");
            if (a1 > a0) { tMin = a0; tMax = a1; }
        }
        if (tMax < tMin) tMax = tMin;
        // keys denser than the file's frame rate (exporters that keep their own rate): sample at the key rate
        double dtMin = 1e300;
        for (auto& [m, props] : tracks)
            for (auto& [prop, tr] : props)
                for (auto& t : tr)
                    for (size_t k = 1; k < t.t.size(); ++k) if (t.t[k] - t.t[k - 1] > 1e-6) dtMin = std::min(dtMin, t.t[k] - t.t[k - 1]);
        double animFps = fps;
        if (dtMin < 1e300 && 1.0 / dtMin > fps * 1.01) animFps = std::min(240.0, std::round(1.0 / dtMin));
        IAnim a;
        a.name = so.name;
        a.fps = float(animFps);
        a.frames = int(std::round((tMax - tMin) * animFps)) + 1;
        a.local.assign(s.bones.size(), {});
        auto eval = [](const Track& t, double time) {
            if (t.t.empty()) return t.def;
            if (time <= t.t.front()) return t.v.front();
            if (time >= t.t.back()) return t.v.back();
            size_t i = size_t(std::upper_bound(t.t.begin(), t.t.end(), time) - t.t.begin()) - 1;
            double u = (time - t.t[i]) / std::max(1e-12, t.t[i + 1] - t.t[i]);
            return t.v[i] * (1 - u) + t.v[i + 1] * u;
        };
        for (int f = 0; f < a.frames; ++f) {
            double time = tMin + f / animFps;
            std::map<int64_t, Mat4> loc = restLocal, cache;
            for (auto& [m, props] : tracks) {
                const Obj& o = objs[m];
                Vec3 T = o.p.vec("Lcl Translation", {0, 0, 0}), R = o.p.vec("Lcl Rotation", {0, 0, 0}), S = o.p.vec("Lcl Scaling", {1, 1, 1});
                for (auto& [prop, tr] : props) {
                    Vec3& dst = prop == "Lcl Translation" ? T : prop == "Lcl Rotation" ? R : S;
                    for (int ax = 0; ax < 3; ++ax)
                        if (has[m][prop][size_t(ax)]) (&dst.x)[ax] = float(eval(tr[size_t(ax)], time));
                }
                loc[m] = localOf(o, &T, &R, &S);
            }
            for (size_t b = 0; b < boneModel.size(); ++b) {
                int64_t m = boneModel[b];
                int64_t pm = boneParentModel(m);
                Mat4 w = worldOf(m, loc, cache);
                a.local[b].push_back(pm ? worldOf(pm, loc, cache).inverse() * w : w);
            }
        }
        s.anims.push_back(std::move(a));
    }
    if (!s.anims.empty()) s.notes.push_back("animation curves sampled with linear interpolation between keys");

    // ---- axes -> Y-up
    int up = int(gs.num("UpAxis", 1)), upS = int(gs.num("UpAxisSign", 1));
    int front = int(gs.num("FrontAxis", 2)), frontS = int(gs.num("FrontAxisSign", 1));
    int coord = int(gs.num("CoordAxis", 0)), coordS = int(gs.num("CoordAxisSign", 1));
    if (up >= 0 && up < 3 && front >= 0 && front < 3 && coord >= 0 && coord < 3 && up != front && up != coord && front != coord) {
        Mat4 A = Mat4::zero();
        A.at(0, coord) = float(coordS >= 0 ? 1 : -1);
        A.at(1, up) = float(upS >= 0 ? 1 : -1);
        A.at(2, front) = float(frontS >= 0 ? 1 : -1);
        A.at(3, 3) = 1;
        bool identity = coord == 0 && up == 1 && front == 2 && coordS >= 0 && upS >= 0 && frontS >= 0;
        // a mirrored axis system would turn the faces inside out: flip the third axis instead
        float det = A.at(0, 0) * (A.at(1, 1) * A.at(2, 2) - A.at(1, 2) * A.at(2, 1)) - A.at(0, 1) * (A.at(1, 0) * A.at(2, 2) - A.at(1, 2) * A.at(2, 0)) +
                    A.at(0, 2) * (A.at(1, 0) * A.at(2, 1) - A.at(1, 1) * A.at(2, 0));
        if (det < 0) for (int c = 0; c < 3; ++c) A.at(2, c) = -A.at(2, c);
        if (!identity) {
            transformScene(s, A);
            s.notes.push_back("file axes (up " + std::string(1, char('X' + up)) + ") turned to Y-up");
        }
    }
}

}  // namespace fv
