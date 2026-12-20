#include "import/import.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <filesystem>
#include <map>
#include <set>

#include "util/binary.h"
#include "util/image_io.h"

namespace fs = std::filesystem;

namespace fv {

namespace {
std::string lowerExt(const std::string& path) {
    std::string e = fs::path(path).extension().string();
    for (char& c : e) c = char(std::tolower(uint8_t(c)));
    return e;
}
constexpr uint32_t RENDER_VERTEX = 1u << 1, RENDER_DIFFUSE = 1u << 2, RENDER_XLU = 1u << 30;
constexpr uint32_t LM_DIFFUSE = 1u << 4;
}  // namespace

bool isImportable(const std::string& path) {
    std::string e = lowerExt(path);
    return e == ".smd" || e == ".dae" || e == ".fbx" || e == ".gltf" || e == ".glb" || e == ".pmx";
}

bool loadImage(const std::vector<uint8_t>& bytes, IImage& out) {
    return !bytes.empty() && decodeImage(bytes.data(), bytes.size(), out.rgba, out.w, out.h);
}
bool loadImageFile(const std::string& path, IImage& out) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::u8path(path), ec)) return false;
    return readImage(path, out.rgba, out.w, out.h);
}

std::vector<Mat4> restWorld(const ImportScene& s) {
    std::vector<Mat4> w(s.bones.size());
    std::vector<int> state(s.bones.size(), 0);
    std::function<void(size_t)> go = [&](size_t i) {
        if (state[i] == 2) return;
        if (state[i] == 1) throw FormatError("bone hierarchy has a cycle");
        state[i] = 1;
        int p = s.bones[i].parent;
        if (p >= 0 && size_t(p) < s.bones.size()) { go(size_t(p)); w[i] = w[size_t(p)] * s.bones[i].local; }
        else w[i] = s.bones[i].local;
        state[i] = 2;
    };
    for (size_t i = 0; i < s.bones.size(); ++i) go(i);
    return w;
}

void transformScene(ImportScene& s, const Mat4& A) {
    for (IBone& b : s.bones) {
        if (b.parent < 0) b.local = A * b.local;
        if (b.hasBind) b.bindWorld = A * b.bindWorld;
    }
    for (IMesh& m : s.meshes) {
        for (IVert& v : m.v) { v.p = A.point(v.p); v.n = A.dir(v.n); }
        for (IMorph& mo : m.morphs) {
            for (Vec3& p : mo.pos) p = A.point(p);
            for (Vec3& n : mo.nrm) n = A.dir(n);
        }
    }
    for (IAnim& a : s.anims)
        for (size_t b = 0; b < a.local.size() && b < s.bones.size(); ++b)
            if (s.bones[b].parent < 0) for (Mat4& m : a.local[b]) m = A * m;
}

namespace {

void smoothNormals(IMesh& m) {
    for (IVert& v : m.v) v.n = {0, 0, 0};
    for (size_t t = 0; t + 2 < m.tri.size(); t += 3) {
        IVert &a = m.v[m.tri[t]], &b = m.v[m.tri[t + 1]], &c = m.v[m.tri[t + 2]];
        Vec3 n = cross(b.p - a.p, c.p - a.p);
        a.n = a.n + n; b.n = b.n + n; c.n = c.n + n;
    }
    for (IVert& v : m.v) {
        float l = length(v.n);
        v.n = l > 0 ? v.n * (1 / l) : Vec3(0, 1, 0);
    }
}

Curve keyCurve(int channel, const std::vector<float>& vals) {
    Curve c;
    c.channel = channel;
    c.kind = CurveKind::HsdFobj;
    bool constant = true;
    for (float v : vals) if (std::fabs(v - vals[0]) > 1e-6f) constant = false;
    size_t n = constant ? 1 : vals.size();
    for (size_t f = 0; f < n; ++f) {
        Key k;
        k.frame = float(f);
        k.value = vals[f];
        k.op = 2;  // linear
        c.keys.push_back(k);
    }
    return c;
}

}  // namespace

std::unique_ptr<Model> buildModel(ImportScene& s, const std::string& name) {
    auto mp = std::make_unique<Model>();
    Model& m = *mp;
    m.name = name;
    m.game = Game::Unknown;
    m.container = s.container + " (imported)";
    m.notes = s.notes;

    if (s.bones.empty()) {
        IBone r;
        r.name = "root";
        s.bones.push_back(r);
    }
    // parents first
    size_t nb = s.bones.size();
    for (IBone& b : s.bones) if (b.parent >= int(nb)) b.parent = -1;
    std::vector<int> order, newIndex(nb, -1);
    std::vector<std::vector<int>> kids(nb);
    for (size_t i = 0; i < nb; ++i) if (s.bones[i].parent >= 0) kids[size_t(s.bones[i].parent)].push_back(int(i));
    std::function<void(int)> visit = [&](int i) {
        newIndex[size_t(i)] = int(order.size());
        order.push_back(i);
        for (int k : kids[size_t(i)]) visit(k);
    };
    for (size_t i = 0; i < nb; ++i) if (s.bones[i].parent < 0) visit(int(i));
    if (order.size() != nb) throw FormatError("bone hierarchy has a cycle");
    std::vector<Mat4> rw = restWorld(s);
    std::set<std::string> used;
    for (int oi : order) {
        const IBone& ib = s.bones[size_t(oi)];
        Bone b;
        b.name = ib.name.empty() ? "bone_" + std::to_string(m.bones.size()) : ib.name;
        for (int k = 2; used.count(b.name); ++k) b.name = (ib.name.empty() ? "bone" : ib.name) + "_" + std::to_string(k);
        used.insert(b.name);
        b.kind = BoneKind::HsdJoint;
        b.parent = ib.parent >= 0 ? newIndex[size_t(ib.parent)] : -1;
        Vec4 q;
        decompose(ib.local, b.trans, q, b.scale);
        float ql = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
        b.quat = ql > 0 ? Vec4(q.x / ql, q.y / ql, q.z / ql, q.w / ql) : Vec4(0, 0, 0, 1);
        b.useQuat = true;
        b.hasInvBind = true;
        b.invBind = (ib.hasBind ? ib.bindWorld : rw[size_t(oi)]).inverse();
        if (b.parent >= 0) m.bones[size_t(b.parent)].children.push_back(int(m.bones.size()));
        m.bones.push_back(b);
    }

    // images
    for (const IImage& im : s.images) {
        Image i;
        i.name = im.name;
        i.width = im.w;
        i.height = im.h;
        i.rgba = im.rgba;
        if (i.rgba.size() != size_t(i.width) * size_t(i.height) * 4) { i.width = i.height = 1; i.rgba = {255, 0, 255, 255}; }
        m.images.push_back(std::move(i));
    }
    // materials
    std::vector<bool> matColour(s.mats.size(), false);
    for (const IMesh& me : s.meshes) if (me.material >= 0 && size_t(me.material) < s.mats.size() && me.hasColor) matColour[size_t(me.material)] = true;
    for (size_t i = 0; i < s.mats.size(); ++i) {
        const IMat& im = s.mats[i];
        Material mt;
        mt.name = im.name.empty() ? "material_" + std::to_string(i) : im.name;
        mt.diffuse = {im.diffuse.x, im.diffuse.y, im.diffuse.z, 1};
        mt.alpha = std::clamp(im.diffuse.w, 0.f, 1.f);
        mt.ambient = im.ambient;
        mt.specular = im.specular;
        mt.shininess = im.shininess;
        mt.lighting = !im.unlit;
        mt.renderFlags = (im.unlit ? 0 : RENDER_DIFFUSE) | ((im.vertexColor || matColour[i]) ? RENDER_VERTEX : 0) |
                         ((im.blend || mt.alpha < 0.999f) ? RENDER_XLU : 0);
        mt.xlu = im.blend || mt.alpha < 0.999f;
        mt.useVertexColor = im.vertexColor || matColour[i];
        if (im.mask && !mt.xlu) {
            mt.hasPE = true;
            mt.peFlags = 0x01 | 0x10 | 0x20;  // colour write, depth test, depth write
            mt.blendMode = 0;
            mt.depthFunc = 3;
            mt.alphaComp0 = 4; mt.alphaRef0 = 127;  // GREATER 0.5
            mt.alphaComp1 = 7; mt.alphaOp = 0;
            mt.alphaCutout = true;
        }
        if (im.image >= 0 && size_t(im.image) < m.images.size()) {
            TexLayer l;
            l.name = m.images[size_t(im.image)].name;
            l.image = im.image;
            l.uvSet = std::clamp(im.uvSet, 0, 3);
            l.wrapS = im.wrapS;
            l.wrapT = im.wrapT;
            l.flags = LM_DIFFUSE;
            l.colorOp = COP_MODULATE;
            l.alphaOp = AOP_MODULATE;
            mt.layers.push_back(l);
            // texture alpha decides cut-out vs. blend for viewers that ask
            const auto& px = m.images[size_t(im.image)].rgba;
            bool anyAlpha = false;
            for (size_t k = 3; k < px.size(); k += 4) if (px[k] < 250) { anyAlpha = true; break; }
            mt.alphaFromTexture = anyAlpha;
        }
        m.materials.push_back(std::move(mt));
    }

    // meshes
    for (IMesh& im : s.meshes) {
        if (im.v.empty() || im.tri.size() < 3) continue;
        if (!im.hasNormals) smoothNormals(im);
        Mesh me;
        me.name = im.name;
        me.material = im.material >= 0 && size_t(im.material) < m.materials.size() ? im.material : -1;
        if (me.material < 0) {
            if (m.materials.empty() || m.materials.back().name != "default") {
                Material d;
                d.name = "default";
                d.diffuse = {0.8f, 0.8f, 0.8f, 1};
                d.renderFlags = RENDER_DIFFUSE;
                m.materials.push_back(d);
            }
            me.material = int(m.materials.size()) - 1;
        }
        me.uvCount = std::clamp(im.uvCount, 1, 4);
        me.hasColor = im.hasColor;
        me.cull = im.doubleSided ? 0 : 1;
        me.visible = !im.hidden;
        me.attribs = "imported: position, normal, " + std::to_string(me.uvCount) + " UV" + (im.hasColor ? ", colour" : "") + ", weights";
        std::map<int, float> owner;
        for (const IVert& iv : im.v) {
            Vertex v;
            v.pos = iv.p;
            v.nrm = iv.n;
            for (int k = 0; k < 4; ++k) v.uv[k] = iv.uv[k];
            v.color = iv.col;
            v.rigid = false;
            std::vector<std::pair<float, int>> inf;
            for (auto [b, w] : iv.w) {
                if (w <= 0 || b < 0 || size_t(b) >= nb) continue;
                int nbi = newIndex[size_t(b)];
                bool merged = false;
                for (auto& e : inf) if (e.second == nbi) { e.first += w; merged = true; }
                if (!merged) inf.emplace_back(w, nbi);
            }
            if (inf.empty()) inf.emplace_back(1.f, 0);
            std::sort(inf.begin(), inf.end(), [](auto& a, auto& b) { return a.first > b.first; });
            if (inf.size() > 4) inf.resize(4);
            float sum = 0;
            for (auto& e : inf) sum += e.first;
            v.nInf = int(inf.size());
            for (int k = 0; k < v.nInf; ++k) {
                v.bone[k] = inf[size_t(k)].second;
                v.weight[k] = inf[size_t(k)].first / sum;
                owner[v.bone[k]] += v.weight[k];
            }
            me.verts.push_back(v);
        }
        int best = 0;
        float bw = -1;
        for (auto& [b, w] : owner) if (w > bw) { bw = w; best = b; }
        me.ownerBone = best;
        for (size_t t = 0; t + 2 < im.tri.size(); t += 3) {
            uint32_t a = im.tri[t], b = im.tri[t + 1], c = im.tri[t + 2];
            if (a >= me.verts.size() || b >= me.verts.size() || c >= me.verts.size()) continue;
            me.indices.insert(me.indices.end(), {a, c, b});  // counter-clockwise -> GX clockwise
        }
        for (const IMorph& mo : im.morphs) {
            MorphTarget t;
            t.name = mo.name;
            t.pos = mo.pos;
            t.nrm = mo.nrm.size() == mo.pos.size() ? mo.nrm : std::vector<Vec3>();
            if (t.nrm.empty()) for (const IVert& v : im.v) t.nrm.push_back(v.n);
            if (t.pos.size() == me.verts.size()) me.morphs.push_back(std::move(t));
        }
        m.meshes.push_back(std::move(me));
    }

    // animations: a key per frame (translation, quaternion, scale)
    for (const IAnim& ia : s.anims) {
        Animation a;
        a.name = ia.name;
        a.fps = ia.fps > 0 ? ia.fps : 30;
        a.frameCount = float(std::max(1, ia.frames - 1));
        for (size_t ob = 0; ob < ia.local.size() && ob < nb; ++ob) {
            const auto& frames = ia.local[ob];
            if (frames.empty()) continue;
            std::vector<float> ch[CH_COUNT];
            Vec4 prev{0, 0, 0, 1};
            for (size_t f = 0; f < frames.size(); ++f) {
                Vec3 t, sc;
                Vec4 q;
                decompose(frames[f], t, q, sc);
                float ql = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
                if (ql > 0) q = Vec4(q.x / ql, q.y / ql, q.z / ql, q.w / ql);
                if (f && q.x * prev.x + q.y * prev.y + q.z * prev.z + q.w * prev.w < 0) q = Vec4(-q.x, -q.y, -q.z, -q.w);
                prev = q;
                ch[CH_TRAX].push_back(t.x); ch[CH_TRAY].push_back(t.y); ch[CH_TRAZ].push_back(t.z);
                ch[CH_SCAX].push_back(sc.x); ch[CH_SCAY].push_back(sc.y); ch[CH_SCAZ].push_back(sc.z);
                ch[CH_QUATX].push_back(q.x); ch[CH_QUATY].push_back(q.y); ch[CH_QUATZ].push_back(q.z); ch[CH_QUATW].push_back(q.w);
            }
            BoneTrack bt;
            bt.bone = newIndex[ob];
            for (int c : {CH_TRAX, CH_TRAY, CH_TRAZ, CH_QUATX, CH_QUATY, CH_QUATZ, CH_QUATW, CH_SCAX, CH_SCAY, CH_SCAZ})
                bt.curves.push_back(keyCurve(c, ch[c]));
            a.bones.push_back(std::move(bt));
        }
        m.anims.push_back(std::move(a));
    }
    m.computeBounds();
    return mp;
}

std::unique_ptr<Model> importModel(const std::string& path, std::vector<std::string>* notes) {
    ImportScene s;
    std::string e = lowerExt(path);
    if (e == ".smd") {
        readSmd(path, s);
        // animation SMDs exported next to it: <stem>_<animation>.smd
        fs::path p = fs::u8path(path);
        std::string stem = p.stem().string();
        std::error_code ec;
        std::vector<fs::path> anims;
        for (auto& de : fs::directory_iterator(p.parent_path().empty() ? fs::path(".") : p.parent_path(), ec)) {
            std::string fn = de.path().filename().string();
            if (de.path() == p || lowerExt(fn) != ".smd" || fn.rfind(stem + "_", 0) != 0) continue;
            anims.push_back(de.path());
        }
        std::sort(anims.begin(), anims.end());
        for (auto& ap : anims) {
            try {
                readSmdAnimation(ap.string(), s, ap.stem().string().substr(stem.size() + 1));
            } catch (const std::exception& ex) {
                s.notes.push_back(ap.filename().string() + ": " + ex.what());
            }
        }
    } else if (e == ".dae") readDae(path, s);
    else if (e == ".fbx") readFbx(path, s);
    else if (e == ".gltf" || e == ".glb") readGltf(path, s);
    else if (e == ".pmx") readPmx(path, s);
    else throw FormatError("not an importable model: " + path);
    auto m = buildModel(s, fs::u8path(path).stem().string());
    if (notes) *notes = m->notes;
    return m;
}

int importAnimations(Model& m, const std::string& path, std::vector<std::string>* notes) {
    ImportScene s;
    std::string e = lowerExt(path);
    if (e == ".smd") {
        // the animation's own skeleton supplies the bone names; reuse the model's bones
        ImportScene ref;
        for (const Bone& b : m.bones) {
            IBone ib;
            ib.name = b.name;
            ib.parent = b.parent;
            ref.bones.push_back(ib);
        }
        readSmdAnimation(path, ref, fs::u8path(path).stem().string());
        s = std::move(ref);
    } else if (e == ".dae") readDae(path, s);
    else if (e == ".fbx") readFbx(path, s);
    else if (e == ".gltf" || e == ".glb") readGltf(path, s);
    else throw FormatError("no animations in this kind of file: " + path);
    if (notes) *notes = s.notes;
    int added = 0;
    for (const IAnim& ia : s.anims) {
        Animation a;
        a.name = ia.name;
        a.fps = ia.fps;
        a.frameCount = float(std::max(1, ia.frames - 1));
        for (size_t ob = 0; ob < ia.local.size() && ob < s.bones.size(); ++ob) {
            if (ia.local[ob].empty()) continue;
            int target = -1;
            for (size_t b = 0; b < m.bones.size(); ++b) if (m.bones[b].name == s.bones[ob].name) target = int(b);
            if (target < 0) continue;
            std::vector<float> ch[CH_COUNT];
            Vec4 prev{0, 0, 0, 1};
            for (size_t f = 0; f < ia.local[ob].size(); ++f) {
                Vec3 t, sc;
                Vec4 q;
                decompose(ia.local[ob][f], t, q, sc);
                if (f && q.x * prev.x + q.y * prev.y + q.z * prev.z + q.w * prev.w < 0) q = Vec4(-q.x, -q.y, -q.z, -q.w);
                prev = q;
                ch[CH_TRAX].push_back(t.x); ch[CH_TRAY].push_back(t.y); ch[CH_TRAZ].push_back(t.z);
                ch[CH_SCAX].push_back(sc.x); ch[CH_SCAY].push_back(sc.y); ch[CH_SCAZ].push_back(sc.z);
                ch[CH_QUATX].push_back(q.x); ch[CH_QUATY].push_back(q.y); ch[CH_QUATZ].push_back(q.z); ch[CH_QUATW].push_back(q.w);
            }
            BoneTrack bt;
            bt.bone = target;
            for (int c : {CH_TRAX, CH_TRAY, CH_TRAZ, CH_QUATX, CH_QUATY, CH_QUATZ, CH_QUATW, CH_SCAX, CH_SCAY, CH_SCAZ})
                bt.curves.push_back(keyCurve(c, ch[c]));
            a.bones.push_back(std::move(bt));
        }
        if (a.bones.empty()) continue;
        m.anims.push_back(std::move(a));
        ++added;
    }
    return added;
}

}  // namespace fv
