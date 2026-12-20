// glTF 2.0 reader (.gltf with external or data: buffers and images, and .glb).
// Nodes that are skin joints (and their ancestors) become bones; skinned
// meshes use the skin's inverse bind matrices, other meshes are placed by
// their node. Primitives: POSITION, NORMAL, TEXCOORD_0..3, COLOR_0,
// JOINTS_0/1 + WEIGHTS_0/1, morph targets (POSITION / NORMAL), any accessor
// component type (normalized integers too), sparse accessors. Materials:
// baseColorFactor / baseColorTexture (texCoord, sampler wrap), alphaMode,
// doubleSided, KHR_materials_unlit. Animations: translation / rotation / scale
// channels (STEP, LINEAR, CUBICSPLINE values) sampled per frame.
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <set>

#include "import/import.h"
#include "util/binary.h"
#include "util/image_io.h"
#include "util/json.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

std::vector<uint8_t> base64(const std::string& s) {
    static int8_t t[256];
    static bool init = false;
    if (!init) {
        std::memset(t, -1, sizeof t);
        const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) t[uint8_t(a[i])] = int8_t(i);
        t[uint8_t('-')] = 62; t[uint8_t('_')] = 63;
        init = true;
    }
    std::vector<uint8_t> r;
    uint32_t acc = 0;
    int bits = 0;
    for (char c : s) {
        int v = t[uint8_t(c)];
        if (v < 0) continue;
        acc = acc << 6 | uint32_t(v);
        bits += 6;
        if (bits >= 8) { bits -= 8; r.push_back(uint8_t(acc >> bits)); }
    }
    return r;
}
std::string uriDecode(const std::string& s) {
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) { r += char(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)); i += 2; }
        else r += s[i];
    }
    return r;
}

struct Gltf {
    json::Value j;
    std::vector<std::vector<uint8_t>> buffers;
    fs::path dir;

    std::vector<uint8_t> load(const std::string& uri) {
        if (uri.rfind("data:", 0) == 0) {
            size_t c = uri.find(',');
            return c == std::string::npos ? std::vector<uint8_t>() : base64(uri.substr(c + 1));
        }
        Bytes b = readFile((dir / fs::u8path(uriDecode(uri))).string());
        return std::vector<uint8_t>(b.begin(), b.end());
    }
    // accessor as floats (normalized integers mapped to 0..1 / -1..1)
    std::vector<float> acc(int idx, int* compsOut = nullptr) {
        const json::Value& a = j["accessors"][size_t(idx)];
        if (a.type != json::Value::Object) throw FormatError("glTF: bad accessor " + std::to_string(idx));
        static const std::map<std::string, int> ncomp = {{"SCALAR", 1}, {"VEC2", 2}, {"VEC3", 3}, {"VEC4", 4}, {"MAT2", 4}, {"MAT3", 9}, {"MAT4", 16}};
        auto it = ncomp.find(a.str("type"));
        int nc = it == ncomp.end() ? 1 : it->second;
        if (compsOut) *compsOut = nc;
        size_t count = size_t(a.integer("count", 0));
        int ct = a.integer("componentType", 5126);
        bool norm = a.has("normalized") && a["normalized"].b;
        size_t csz = ct == 5126 || ct == 5125 ? 4 : ct == 5122 || ct == 5123 ? 2 : 1;
        if (count > (size_t(1) << 26)) throw FormatError("glTF: accessor too large");
        std::vector<float> out(count * size_t(nc), 0.f);
        auto conv = [&](const uint8_t* p) -> float {
            switch (ct) {
                case 5120: { int8_t v; std::memcpy(&v, p, 1); return norm ? std::max(v / 127.f, -1.f) : v; }
                case 5121: return norm ? *p / 255.f : *p;
                case 5122: { int16_t v; std::memcpy(&v, p, 2); return norm ? std::max(v / 32767.f, -1.f) : v; }
                case 5123: { uint16_t v; std::memcpy(&v, p, 2); return norm ? v / 65535.f : v; }
                case 5125: { uint32_t v; std::memcpy(&v, p, 4); return float(v); }
                default: { float v; std::memcpy(&v, p, 4); return v; }
            }
        };
        if (a.has("bufferView")) {
            const json::Value& bv = j["bufferViews"][size_t(a.integer("bufferView", 0))];
            size_t bi = size_t(bv.integer("buffer", 0));
            if (bi >= buffers.size()) throw FormatError("glTF: missing buffer");
            const auto& buf = buffers[bi];
            size_t off = size_t(bv.integer("byteOffset", 0)) + size_t(a.integer("byteOffset", 0));
            size_t stride = size_t(bv.integer("byteStride", 0));
            if (!stride) stride = csz * size_t(nc);
            // matrices of 1/2-byte components are column-padded to 4 bytes (glTF 3.6.2.4); ignored here
            if (count && off + stride * (count - 1) + csz * size_t(nc) > buf.size()) throw FormatError("glTF: accessor outside its buffer");
            for (size_t i = 0; i < count; ++i)
                for (int c = 0; c < nc; ++c) out[i * size_t(nc) + size_t(c)] = conv(buf.data() + off + i * stride + size_t(c) * csz);
        }
        if (a.has("sparse")) {
            const json::Value& sp = a["sparse"];
            size_t n = size_t(sp.integer("count", 0));
            const json::Value& ix = sp["indices"];
            const json::Value& vs = sp["values"];
            auto viewBytes = [&](const json::Value& v, size_t& off) -> const std::vector<uint8_t>& {
                const json::Value& bv = j["bufferViews"][size_t(v.integer("bufferView", 0))];
                off = size_t(bv.integer("byteOffset", 0)) + size_t(v.integer("byteOffset", 0));
                return buffers.at(size_t(bv.integer("buffer", 0)));
            };
            size_t io = 0, vo = 0;
            const auto& ib = viewBytes(ix, io);
            const auto& vb = viewBytes(vs, vo);
            int ict = ix.integer("componentType", 5125);
            size_t isz = ict == 5125 ? 4 : ict == 5123 ? 2 : 1;
            for (size_t k = 0; k < n; ++k) {
                if (io + (k + 1) * isz > ib.size() || vo + (k + 1) * csz * size_t(nc) > vb.size()) break;
                uint32_t target = 0;
                std::memcpy(&target, ib.data() + io + k * isz, isz);
                if (target >= count) continue;
                for (int c = 0; c < nc; ++c) out[target * size_t(nc) + size_t(c)] = conv(vb.data() + vo + (k * size_t(nc) + size_t(c)) * csz);
            }
        }
        return out;
    }
};

Mat4 nodeLocal(const json::Value& n) {
    if (n.has("matrix") && n["matrix"].size() == 16) {
        Mat4 m;
        for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) m.at(r, c) = float(n["matrix"][size_t(c * 4 + r)].num());
        return m;
    }
    Vec3 t{0, 0, 0}, s{1, 1, 1};
    Vec4 q{0, 0, 0, 1};
    if (n.has("translation")) t = {float(n["translation"][0].num()), float(n["translation"][1].num()), float(n["translation"][2].num())};
    if (n.has("scale")) s = {float(n["scale"][0].num(1)), float(n["scale"][1].num(1)), float(n["scale"][2].num(1))};
    if (n.has("rotation")) q = {float(n["rotation"][0].num()), float(n["rotation"][1].num()), float(n["rotation"][2].num()), float(n["rotation"][3].num(1))};
    return Mat4::translate(t) * Mat4::fromQuat(q.x, q.y, q.z, q.w) * Mat4::scale(s);
}

}  // namespace

void readGltf(const std::string& path, ImportScene& s) {
    Bytes raw = readFile(path);
    Gltf g;
    g.dir = fs::u8path(path).parent_path();
    std::vector<uint8_t> glbBin;
    bool haveGlbBin = false;
    if (raw.size() >= 12 && std::memcmp(raw.data(), "glTF", 4) == 0) {
        uint32_t total;
        std::memcpy(&total, raw.data() + 8, 4);
        size_t o = 12;
        std::string jsonText;
        while (o + 8 <= raw.size() && o + 8 <= total) {
            uint32_t len, type;
            std::memcpy(&len, raw.data() + o, 4);
            std::memcpy(&type, raw.data() + o + 4, 4);
            if (o + 8 + len > raw.size()) throw FormatError("GLB: chunk outside the file");
            if (type == 0x4E4F534A) jsonText.assign(reinterpret_cast<const char*>(raw.data() + o + 8), len);
            else if (type == 0x004E4942) { glbBin.assign(raw.begin() + long(o + 8), raw.begin() + long(o + 8 + len)); haveGlbBin = true; }
            o += 8 + len;
        }
        g.j = json::parse(jsonText);
        s.container = "glTF binary (GLB)";
    } else {
        g.j = json::parse(std::string(raw.begin(), raw.end()));
        s.container = "glTF";
    }
    const json::Value& j = g.j;
    for (size_t b = 0; b < j["buffers"].size(); ++b) {
        const json::Value& bv = j["buffers"][b];
        if (bv.has("uri")) g.buffers.push_back(g.load(bv.str("uri")));
        else if (haveGlbBin && b == 0) g.buffers.push_back(glbBin);
        else g.buffers.emplace_back();
    }

    // ---- images, materials
    std::vector<int> imageIndex(j["images"].size(), -2);
    auto imageFor = [&](int i) -> int {
        if (i < 0 || size_t(i) >= imageIndex.size()) return -1;
        if (imageIndex[size_t(i)] != -2) return imageIndex[size_t(i)];
        const json::Value& im = j["images"][size_t(i)];
        IImage img;
        bool ok = false;
        try {
            if (im.has("bufferView")) {
                const json::Value& bv = j["bufferViews"][size_t(im.integer("bufferView", 0))];
                const auto& buf = g.buffers.at(size_t(bv.integer("buffer", 0)));
                size_t off = size_t(bv.integer("byteOffset", 0)), len = size_t(bv.integer("byteLength", 0));
                if (off + len <= buf.size()) ok = loadImage(std::vector<uint8_t>(buf.begin() + long(off), buf.begin() + long(off + len)), img);
            } else if (im.has("uri")) {
                ok = loadImage(g.load(im.str("uri")), img);
            }
        } catch (const std::exception&) { ok = false; }
        int r = -1;
        if (ok) {
            img.name = im.str("name");
            if (img.name.empty() && im.has("uri") && im.str("uri").rfind("data:", 0) != 0) img.name = fs::u8path(uriDecode(im.str("uri"))).stem().string();
            if (img.name.empty()) img.name = "image_" + std::to_string(i);
            r = int(s.images.size());
            s.images.push_back(std::move(img));
        } else {
            s.notes.push_back("image " + std::to_string(i) + " could not be read");
        }
        imageIndex[size_t(i)] = r;
        return r;
    };
    for (size_t i = 0; i < j["materials"].size(); ++i) {
        const json::Value& m = j["materials"][i];
        IMat im;
        im.name = m.str("name", "material_" + std::to_string(i));
        const json::Value& pbr = m["pbrMetallicRoughness"];
        if (pbr.has("baseColorFactor"))
            im.diffuse = {float(pbr["baseColorFactor"][0].num(1)), float(pbr["baseColorFactor"][1].num(1)), float(pbr["baseColorFactor"][2].num(1)),
                          float(pbr["baseColorFactor"][3].num(1))};
        if (pbr.has("baseColorTexture")) {
            const json::Value& bt = pbr["baseColorTexture"];
            const json::Value& tex = j["textures"][size_t(bt.integer("index", 0))];
            im.image = imageFor(tex.integer("source", -1));
            im.uvSet = bt.integer("texCoord", 0);
            if (tex.has("sampler")) {
                const json::Value& sm = j["samplers"][size_t(tex.integer("sampler", 0))];
                auto wrap = [](int w) { return w == 33071 ? 0 : w == 33648 ? 2 : 1; };
                im.wrapS = wrap(sm.integer("wrapS", 10497));
                im.wrapT = wrap(sm.integer("wrapT", 10497));
            }
        }
        float rough = float(pbr.num("roughnessFactor", 1));
        im.shininess = std::max(1.f, 2.f / std::max(0.01f, rough * rough) - 2.f);
        im.specular = rough < 0.95f ? Vec4(0.3f, 0.3f, 0.3f, 1) : Vec4(0, 0, 0, 1);
        std::string mode = m.str("alphaMode", "OPAQUE");
        im.blend = mode == "BLEND";
        im.mask = mode == "MASK";
        im.unlit = m["extensions"].has("KHR_materials_unlit");
        s.mats.push_back(im);
    }

    // ---- nodes and bones
    size_t nn = j["nodes"].size();
    std::vector<int> parent(nn, -1);
    for (size_t i = 0; i < nn; ++i)
        for (size_t c = 0; c < j["nodes"][i]["children"].size(); ++c) {
            int k = j["nodes"][i]["children"][c].integer(-1);
            if (k >= 0 && size_t(k) < nn) parent[size_t(k)] = int(i);
        }
    std::vector<Mat4> local(nn), world(nn);
    for (size_t i = 0; i < nn; ++i) local[i] = nodeLocal(j["nodes"][i]);
    std::vector<int> st(nn, 0);
    std::function<void(size_t)> wfun = [&](size_t i) {
        if (st[i] == 2) return;
        if (st[i] == 1) throw FormatError("glTF: node cycle");
        st[i] = 1;
        if (parent[i] >= 0) { wfun(size_t(parent[i])); world[i] = world[size_t(parent[i])] * local[i]; }
        else world[i] = local[i];
        st[i] = 2;
    };
    for (size_t i = 0; i < nn; ++i) wfun(i);
    std::vector<bool> isBone(nn, false);
    for (size_t k = 0; k < j["skins"].size(); ++k)
        for (size_t q = 0; q < j["skins"][k]["joints"].size(); ++q) {
            int n = j["skins"][k]["joints"][q].integer(-1);
            if (n >= 0 && size_t(n) < nn) isBone[size_t(n)] = true;
        }
    for (size_t i = 0; i < nn; ++i)
        if (isBone[i]) for (int p = parent[i]; p >= 0; p = parent[size_t(p)]) isBone[size_t(p)] = true;
    // animated nodes without meshes count as bones too (rigid animation)
    for (size_t a = 0; a < j["animations"].size(); ++a)
        for (size_t c = 0; c < j["animations"][a]["channels"].size(); ++c) {
            int n = j["animations"][a]["channels"][c]["target"].integer("node", -1);
            if (n >= 0 && size_t(n) < nn) for (int p = n; p >= 0; p = parent[size_t(p)]) isBone[size_t(p)] = true;
        }
    std::vector<int> boneOf(nn, -1);
    std::function<void(size_t)> addBone = [&](size_t i) {
        if (!isBone[i] || boneOf[i] >= 0) return;
        if (parent[i] >= 0) addBone(size_t(parent[i]));
        IBone b;
        b.name = j["nodes"][i].str("name", "node_" + std::to_string(i));
        int p = parent[i];
        b.parent = p >= 0 ? boneOf[size_t(p)] : -1;
        b.local = p >= 0 && boneOf[size_t(p)] < 0 ? world[i] : local[i];
        boneOf[i] = int(s.bones.size());
        s.bones.push_back(b);
    };
    for (size_t i = 0; i < nn; ++i) addBone(i);
    for (size_t k = 0; k < j["skins"].size(); ++k) {
        const json::Value& sk = j["skins"][k];
        std::vector<float> ibm;
        if (sk.has("inverseBindMatrices")) ibm = g.acc(sk.integer("inverseBindMatrices", 0));
        for (size_t q = 0; q < sk["joints"].size(); ++q) {
            int n = sk["joints"][q].integer(-1);
            if (n < 0 || size_t(n) >= nn || boneOf[size_t(n)] < 0) continue;
            IBone& b = s.bones[size_t(boneOf[size_t(n)])];
            if (b.hasBind) continue;
            Mat4 inv;
            if (ibm.size() >= (q + 1) * 16) for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) inv.at(r, c) = ibm[q * 16 + size_t(c * 4 + r)];
            b.hasBind = true;
            b.bindWorld = inv.inverse();
        }
    }

    // ---- meshes
    for (size_t ni = 0; ni < nn; ++ni) {
        const json::Value& node = j["nodes"][ni];
        if (!node.has("mesh")) continue;
        const json::Value& mesh = j["meshes"][size_t(node.integer("mesh", 0))];
        int skin = node.integer("skin", -1);
        std::vector<int> jointBone;
        if (skin >= 0)
            for (size_t q = 0; q < j["skins"][size_t(skin)]["joints"].size(); ++q) {
                int n = j["skins"][size_t(skin)]["joints"][q].integer(-1);
                jointBone.push_back(n >= 0 && size_t(n) < nn ? boneOf[size_t(n)] : -1);
            }
        Mat4 M = skin >= 0 ? Mat4() : world[ni];
        int rigid = -1;
        if (skin < 0) for (int p = int(ni); p >= 0 && rigid < 0; p = parent[size_t(p)]) rigid = boneOf[size_t(p)];
        Mat4 N = M.inverse();
        std::vector<std::string> targetNames;
        if (mesh["extras"].has("targetNames"))
            for (size_t k = 0; k < mesh["extras"]["targetNames"].size(); ++k) targetNames.push_back(mesh["extras"]["targetNames"][k].str());
        bool hidden = node["extras"].has("hidden") || (node["extensions"].has("KHR_node_visibility") && !node["extensions"]["KHR_node_visibility"]["visible"].b &&
                                                       node["extensions"]["KHR_node_visibility"].has("visible"));
        for (size_t pi = 0; pi < mesh["primitives"].size(); ++pi) {
            const json::Value& prim = mesh["primitives"][pi];
            int mode = prim.integer("mode", 4);
            if (mode != 4 && mode != 5 && mode != 6) continue;
            const json::Value& at = prim["attributes"];
            if (!at.has("POSITION")) continue;
            IMesh me;
            me.name = mesh.str("name", node.str("name", "mesh")) + (mesh["primitives"].size() > 1 ? "_" + std::to_string(pi) : "");
            me.material = prim.integer("material", -1);
            if (me.material >= 0 && size_t(me.material) < j["materials"].size()) me.doubleSided = j["materials"][size_t(me.material)]["doubleSided"].b;
            me.hidden = hidden;
            std::vector<float> P = g.acc(at["POSITION"].integer());
            size_t nv = P.size() / 3;
            std::vector<float> Nn = at.has("NORMAL") ? g.acc(at["NORMAL"].integer()) : std::vector<float>();
            me.hasNormals = Nn.size() >= nv * 3;
            std::vector<std::vector<float>> T;
            for (int k = 0; k < 4; ++k) {
                std::string key = "TEXCOORD_" + std::to_string(k);
                if (!at.has(key)) break;
                T.push_back(g.acc(at[key].integer()));
            }
            me.uvCount = std::max(1, int(T.size()));
            int cc = 4;
            std::vector<float> C = at.has("COLOR_0") ? g.acc(at["COLOR_0"].integer(), &cc) : std::vector<float>();
            me.hasColor = C.size() >= nv * size_t(cc);
            std::vector<std::vector<float>> J, W;
            for (int k = 0; k < 2; ++k) {
                std::string jk = "JOINTS_" + std::to_string(k), wk = "WEIGHTS_" + std::to_string(k);
                if (!at.has(jk) || !at.has(wk)) break;
                J.push_back(g.acc(at[jk].integer()));
                W.push_back(g.acc(at[wk].integer()));
            }
            for (size_t v = 0; v < nv; ++v) {
                IVert x;
                x.p = M.point({P[v * 3], P[v * 3 + 1], P[v * 3 + 2]});
                if (me.hasNormals) {
                    Vec3 n{Nn[v * 3], Nn[v * 3 + 1], Nn[v * 3 + 2]};
                    x.n = normalize(Vec3(N.at(0, 0) * n.x + N.at(1, 0) * n.y + N.at(2, 0) * n.z, N.at(0, 1) * n.x + N.at(1, 1) * n.y + N.at(2, 1) * n.z,
                                         N.at(0, 2) * n.x + N.at(1, 2) * n.y + N.at(2, 2) * n.z));
                }
                for (size_t k = 0; k < T.size(); ++k) if (T[k].size() >= (v + 1) * 2) x.uv[k] = {T[k][v * 2], T[k][v * 2 + 1]};
                if (me.hasColor) x.col = {C[v * size_t(cc)], C[v * size_t(cc) + 1], C[v * size_t(cc) + 2], cc == 4 ? C[v * size_t(cc) + 3] : 1.f};
                for (size_t k = 0; k < J.size(); ++k)
                    for (int q = 0; q < 4; ++q) {
                        if (J[k].size() < (v + 1) * 4 || W[k].size() < (v + 1) * 4) continue;
                        int jt = int(J[k][v * 4 + size_t(q)]);
                        float wt = W[k][v * 4 + size_t(q)];
                        if (wt > 0 && jt >= 0 && size_t(jt) < jointBone.size() && jointBone[size_t(jt)] >= 0) x.w.emplace_back(jointBone[size_t(jt)], wt);
                    }
                if (x.w.empty() && rigid >= 0) x.w.emplace_back(rigid, 1.f);
                me.v.push_back(x);
            }
            std::vector<uint32_t> idx;
            if (prim.has("indices")) for (float f : g.acc(prim["indices"].integer())) idx.push_back(uint32_t(f));
            else for (size_t v = 0; v < nv; ++v) idx.push_back(uint32_t(v));
            if (mode == 4) me.tri = idx;
            else if (mode == 5) for (size_t k = 0; k + 2 < idx.size(); ++k) me.tri.insert(me.tri.end(), {idx[k], k & 1 ? idx[k + 2] : idx[k + 1], k & 1 ? idx[k + 1] : idx[k + 2]});
            else for (size_t k = 1; k + 1 < idx.size(); ++k) me.tri.insert(me.tri.end(), {idx[0], idx[k], idx[k + 1]});
            for (size_t t = 0; t < prim["targets"].size(); ++t) {
                const json::Value& tg = prim["targets"][t];
                IMorph mo;
                mo.name = t < targetNames.size() ? targetNames[t] : me.name + "_target_" + std::to_string(t);
                std::vector<float> dP = tg.has("POSITION") ? g.acc(tg["POSITION"].integer()) : std::vector<float>();
                std::vector<float> dN = tg.has("NORMAL") ? g.acc(tg["NORMAL"].integer()) : std::vector<float>();
                for (size_t v = 0; v < nv; ++v) {
                    Vec3 d = dP.size() >= (v + 1) * 3 ? Vec3(dP[v * 3], dP[v * 3 + 1], dP[v * 3 + 2]) : Vec3();
                    mo.pos.push_back(M.point(Vec3(P[v * 3], P[v * 3 + 1], P[v * 3 + 2]) + d));
                    Vec3 dn = dN.size() >= (v + 1) * 3 ? Vec3(dN[v * 3], dN[v * 3 + 1], dN[v * 3 + 2]) : Vec3();
                    mo.nrm.push_back(normalize(me.v[v].n + M.dir(dn)));
                }
                me.morphs.push_back(std::move(mo));
            }
            s.meshes.push_back(std::move(me));
        }
    }

    // ---- animations
    for (size_t ai = 0; ai < j["animations"].size(); ++ai) {
        const json::Value& an = j["animations"][ai];
        struct Ch { int node; std::string path; std::vector<float> t, v; int nc; std::string interp; };
        std::vector<Ch> chs;
        float tMax = 0, tMin = 1e30f, dtMin = 1e9f;
        for (size_t c = 0; c < an["channels"].size(); ++c) {
            const json::Value& ch = an["channels"][c];
            int node = ch["target"].integer("node", -1);
            std::string pth = ch["target"].str("path");
            if (node < 0 || size_t(node) >= nn || boneOf[size_t(node)] < 0 || (pth != "translation" && pth != "rotation" && pth != "scale")) continue;
            const json::Value& sm = an["samplers"][size_t(ch.integer("sampler", 0))];
            Ch x{node, pth, g.acc(sm.integer("input", 0)), {}, pth == "rotation" ? 4 : 3, sm.str("interpolation", "LINEAR")};
            x.v = g.acc(sm.integer("output", 0));
            if (x.t.empty()) continue;
            if (x.interp == "CUBICSPLINE") {  // (in-tangent, value, out-tangent) per key: keep the values
                std::vector<float> vals;
                for (size_t k = 0; k < x.t.size(); ++k)
                    for (int q = 0; q < x.nc; ++q) {
                        size_t at2 = (k * 3 + 1) * size_t(x.nc) + size_t(q);
                        vals.push_back(at2 < x.v.size() ? x.v[at2] : 0.f);
                    }
                x.v = vals;
            }
            if (x.v.size() < x.t.size() * size_t(x.nc)) continue;
            for (size_t k = 1; k < x.t.size(); ++k) if (x.t[k] - x.t[k - 1] > 1e-5f) dtMin = std::min(dtMin, x.t[k] - x.t[k - 1]);
            tMax = std::max(tMax, x.t.back());
            tMin = std::min(tMin, x.t.front());
            chs.push_back(std::move(x));
        }
        if (chs.empty()) continue;
        float fps = dtMin < 1e8f ? std::round(1.f / dtMin) : 30.f;
        if (fps < 10 || fps > 240) fps = 30;
        IAnim a;
        a.name = an.str("name", "animation_" + std::to_string(ai));
        a.fps = fps;
        tMin = std::min(tMin, 0.f);
        a.frames = int(std::round((tMax - tMin) * fps)) + 1;
        a.local.assign(s.bones.size(), {});
        std::set<int> animNodes;
        for (auto& c : chs) animNodes.insert(c.node);
        for (int node : animNodes) {
            const json::Value& n = j["nodes"][size_t(node)];
            int b = boneOf[size_t(node)];
            int p = parent[size_t(node)];
            Mat4 pre = p >= 0 && boneOf[size_t(p)] < 0 ? world[size_t(p)] : Mat4();
            for (int f = 0; f < a.frames; ++f) {
                float time = tMin + float(f) / fps;
                Vec3 t{0, 0, 0}, sc{1, 1, 1};
                Vec4 q{0, 0, 0, 1};
                {
                    Vec3 t0, s0;
                    Vec4 q0;
                    decompose(local[size_t(node)], t0, q0, s0);
                    t = t0; sc = s0; q = q0;
                    (void)n;
                }
                for (auto& c : chs) {
                    if (c.node != node) continue;
                    size_t k = 0, nk = c.t.size();
                    float u = 0;
                    if (time <= c.t[0]) k = 0;
                    else if (time >= c.t[nk - 1]) k = nk - 1;
                    else {
                        k = size_t(std::upper_bound(c.t.begin(), c.t.end(), time) - c.t.begin()) - 1;
                        u = c.interp == "STEP" ? 0.f : (time - c.t[k]) / std::max(1e-9f, c.t[k + 1] - c.t[k]);
                    }
                    size_t k1 = std::min(k + 1, nk - 1);
                    auto val = [&](size_t key, int comp) { return c.v[key * size_t(c.nc) + size_t(comp)]; };
                    if (c.path == "rotation") {
                        Vec4 a0{val(k, 0), val(k, 1), val(k, 2), val(k, 3)}, a1{val(k1, 0), val(k1, 1), val(k1, 2), val(k1, 3)};
                        float dot = a0.x * a1.x + a0.y * a1.y + a0.z * a1.z + a0.w * a1.w;
                        if (dot < 0) a1 = Vec4(-a1.x, -a1.y, -a1.z, -a1.w);
                        Vec4 r{a0.x * (1 - u) + a1.x * u, a0.y * (1 - u) + a1.y * u, a0.z * (1 - u) + a1.z * u, a0.w * (1 - u) + a1.w * u};
                        float l = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
                        q = l > 0 ? Vec4(r.x / l, r.y / l, r.z / l, r.w / l) : Vec4(0, 0, 0, 1);
                    } else {
                        Vec3 v{val(k, 0) * (1 - u) + val(k1, 0) * u, val(k, 1) * (1 - u) + val(k1, 1) * u, val(k, 2) * (1 - u) + val(k1, 2) * u};
                        (c.path == "translation" ? t : sc) = v;
                    }
                }
                a.local[size_t(b)].push_back(pre * Mat4::translate(t) * Mat4::fromQuat(q.x, q.y, q.z, q.w) * Mat4::scale(sc));
            }
        }
        s.anims.push_back(std::move(a));
    }
}

}  // namespace fv
