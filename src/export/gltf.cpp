// GLB (binary glTF 2.0) writer.
//
// Layout: one buffer (the BIN chunk); one bufferView per accessor or image.
//   nodes 0..n-1     the bones (TRS in the T-pose), then one node per mesh
//   skin 0           every bone as a joint, inverse bind matrices of the bind pose
//   meshes           one per game mesh, one primitive: POSITION, NORMAL,
//                    TEXCOORD_0..3 (GX and glTF both put the UV origin at the
//                    top left), COLOR_0, JOINTS_0/WEIGHTS_0 (+ _1 for vertices
//                    with more than four influences), counter-clockwise indices,
//                    morph targets (POSITION / NORMAL deltas, names in extras.targetNames)
//   materials        metallic-roughness: base colour factor + base texture (with
//                    its UV set and wrap modes), roughness from the shininess,
//                    alpha mode from XLU / cut-out, doubleSided from the meshes'
//                    culling, KHR_materials_unlit for unlit Battle Revolution materials
//   images           PNGs embedded in the BIN chunk
//   animations       one per game animation, a LINEAR sampler per bone and path
//                    with a key on every frame (one key if the channel never changes)
// Bones bound with scale: the bind scale moves into the children's locals (as in
// the FBX writer), keeping inverse bind matrices scale-free for importers that
// drop bone scale; the skinned result is the same.
#include "export/gltf.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include "util/binary.h"
#include "util/image_io.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

std::string js(const std::string& s) {
    std::string r = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { r += '\\'; r += char(c); }
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); r += b; }
        else r += char(c);
    }
    return r + "\"";
}
std::string num(double v) {
    if (!std::isfinite(v)) v = 0;
    char b[32];
    std::snprintf(b, sizeof b, "%.9g", v);
    return b;
}

struct Builder {
    std::string bin;
    std::vector<std::string> views, accessors;
    int view(const void* data, size_t bytes, int target) {
        while (bin.size() % 4) bin += '\0';
        size_t off = bin.size();
        bin.append(static_cast<const char*>(data), bytes);
        std::string v = "{\"buffer\":0,\"byteOffset\":" + std::to_string(off) + ",\"byteLength\":" + std::to_string(bytes);
        if (target) v += ",\"target\":" + std::to_string(target);
        views.push_back(v + "}");
        return int(views.size()) - 1;
    }
    // floats with min/max (POSITION needs them) or other component types
    template <class T>
    int acc(const std::vector<T>& d, int comp, const char* type, int ncomp, int target, bool minmax = false, bool normalized = false) {
        int v = view(d.data(), d.size() * sizeof(T), target);
        size_t count = d.size() / size_t(ncomp);
        std::string a = "{\"bufferView\":" + std::to_string(v) + ",\"componentType\":" + std::to_string(comp) +
                        ",\"count\":" + std::to_string(count) + ",\"type\":\"" + type + "\"";
        if (normalized) a += ",\"normalized\":true";
        if (minmax && count) {
            std::vector<double> mn(size_t(ncomp), 1e300), mx(size_t(ncomp), -1e300);
            for (size_t i = 0; i < count; ++i)
                for (int k = 0; k < ncomp; ++k) {
                    double x = double(d[i * size_t(ncomp) + size_t(k)]);
                    mn[size_t(k)] = std::min(mn[size_t(k)], x);
                    mx[size_t(k)] = std::max(mx[size_t(k)], x);
                }
            a += ",\"min\":[";
            for (int k = 0; k < ncomp; ++k) a += (k ? "," : "") + num(mn[size_t(k)]);
            a += "],\"max\":[";
            for (int k = 0; k < ncomp; ++k) a += (k ? "," : "") + num(mx[size_t(k)]);
            a += "]";
        }
        accessors.push_back(a + "}");
        return int(accessors.size()) - 1;
    }
};

std::string base64(const void* data, size_t n) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char* p = static_cast<const unsigned char*>(data);
    std::string r;
    r.reserve((n + 2) / 3 * 4);
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = uint32_t(p[i]) << 16 | (i + 1 < n ? uint32_t(p[i + 1]) << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        r += t[v >> 18 & 63];
        r += t[v >> 12 & 63];
        r += i + 1 < n ? t[v >> 6 & 63] : '=';
        r += i + 2 < n ? t[v & 63] : '=';
    }
    return r;
}
// relative URI (RFC 3986): keep unreserved characters and '/', percent-encode the rest
std::string uriEscape(const std::string& s) {
    std::string r;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '/') r += char(c);
        else { char b[4]; std::snprintf(b, sizeof b, "%%%02X", c); r += b; }
    }
    return r;
}

Mat4 unscaled(const Mat4& W) {
    Vec3 t, sc;
    Vec4 q;
    decompose(W, t, q, sc);
    return Mat4::translate(t) * Mat4::fromQuat(q.x, q.y, q.z, q.w);
}

struct Trs { Vec3 t; Vec4 r; Vec3 s; };
Trs trs(const Mat4& m, float scale, const Trs* prev) {
    Trs o;
    decompose(m, o.t, o.r, o.s);
    o.t = o.t * scale;
    float l = std::sqrt(o.r.x * o.r.x + o.r.y * o.r.y + o.r.z * o.r.z + o.r.w * o.r.w);
    if (l > 0) o.r = Vec4(o.r.x / l, o.r.y / l, o.r.z / l, o.r.w / l);
    if (prev && o.r.x * prev->r.x + o.r.y * prev->r.y + o.r.z * prev->r.z + o.r.w * prev->r.w < 0)
        o.r = Vec4(-o.r.x, -o.r.y, -o.r.z, -o.r.w);  // keep the shorter path between keys
    return o;
}

const TexLayer* baseLayer(const Material& mt) {
    for (const TexLayer& l : mt.layers)
        if (l.image >= 0 && l.coordType == COORD_UV && l.colorOp != COP_NONE) return &l;
    return nullptr;
}

}  // namespace

std::vector<std::string> exportGlb(const Model& m, const std::string& path, const GlbOptions& opt) {
    const float S = opt.scale;
    Pose bind, nodes;
    tPose(m, bind);
    if (opt.tpose) nodes = bind;
    else restPose(m, nodes);

    size_t nb = m.bones.size();
    std::vector<Mat4> bindW(nb), K(nb), Kinv(nb);
    for (size_t b = 0; b < nb; ++b) {
        bindW[b] = unscaled(bind.world[b]);
        K[b] = bindW[b].inverse() * bind.world[b];
        Kinv[b] = K[b].inverse();
    }
    auto exportLocal = [&](size_t b, const Mat4& local) {
        int par = m.bones[b].parent;
        return (par >= 0 ? K[size_t(par)] : Mat4()) * local * Kinv[b];
    };

    Builder g;
    std::vector<std::string> extUsed;
    auto useExt = [&](const std::string& e) { if (std::find(extUsed.begin(), extUsed.end(), e) == extUsed.end()) extUsed.push_back(e); };

    // ---- images, samplers, textures, materials
    // .gltf: JSON + <stem>.bin + <stem>_textures/*.png (or everything as data: URIs with embed)
    fs::path outPath(path);
    std::string ext = outPath.extension().string();
    for (char& c : ext) c = char(std::tolower(uint8_t(c)));
    const bool text = ext == ".gltf";
    const bool external = text && !opt.embed;
    fs::path dir = outPath.parent_path().empty() ? fs::path(".") : outPath.parent_path();
    std::string stem = outPath.stem().string(), safeStem;
    for (char c : stem) safeStem += (std::isalnum(uint8_t(c)) || c == '_' || c == '-' || c == '.') ? c : '_';
    std::string texDir = safeStem + "_textures";
    std::vector<std::string> written;
    std::map<std::string, int> texNames;

    std::vector<std::string> images, samplers, textures, materials;
    std::vector<int> imageIndex(m.images.size(), -1);
    for (size_t i = 0; i < m.images.size(); ++i) {
        const Image& im = m.images[i];
        if (im.rgba.empty()) continue;
        std::vector<unsigned char> png = encodePng(im.rgba, im.width, im.height);
        if (png.empty()) continue;
        if (external) {
            std::string fn;
            for (char c : im.name) fn += (std::isalnum(uint8_t(c)) || c == '_' || c == '-' || c == '.') ? c : '_';
            if (fn.empty()) fn = "texture";
            int k = texNames[fn]++;
            if (k) fn += "_" + std::to_string(k + 1);
            fn += ".png";
            fs::create_directories(dir / texDir);
            fs::path tp = dir / texDir / fn;
            std::ofstream tf(tp, std::ios::binary);
            if (!tf) throw FormatError("cannot write " + tp.string());
            tf.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
            written.push_back(tp.string());
            images.push_back("{\"name\":" + js(im.name) + ",\"uri\":" + js(uriEscape(texDir + "/" + fn)) + ",\"mimeType\":\"image/png\"}");
        } else if (text) {
            images.push_back("{\"name\":" + js(im.name) + ",\"uri\":\"data:image/png;base64," + base64(png.data(), png.size()) + "\"}");
        } else {
            int v = g.view(png.data(), png.size(), 0);
            images.push_back("{\"name\":" + js(im.name) + ",\"bufferView\":" + std::to_string(v) + ",\"mimeType\":\"image/png\"}");
        }
        imageIndex[i] = int(images.size()) - 1;
    }
    std::map<std::string, int> samplerIndex;
    for (size_t i = 0; i < m.materials.size(); ++i) {
        const Material& mt = m.materials[i];
        std::string j = "{\"name\":" + js(mt.name.empty() ? "material_" + std::to_string(i) : mt.name);
        float a = std::clamp(mt.alpha, 0.f, 1.f);
        j += ",\"pbrMetallicRoughness\":{\"baseColorFactor\":[" + num(std::clamp(mt.diffuse.x, 0.f, 1.f)) + "," +
             num(std::clamp(mt.diffuse.y, 0.f, 1.f)) + "," + num(std::clamp(mt.diffuse.z, 0.f, 1.f)) + "," + num(a) + "]";
        const TexLayer* bl = baseLayer(mt);
        if (bl && imageIndex[size_t(bl->image)] >= 0) {
            static const int wrap[] = {33071, 10497, 33648};  // clamp, repeat, mirror
            bool nearest = bl->magFilter == 0 && !mt.sdr.valid;
            std::string sk = std::to_string(wrap[std::clamp(bl->wrapS, 0, 2)]) + "," + std::to_string(wrap[std::clamp(bl->wrapT, 0, 2)]) +
                             (nearest ? "n" : "l");
            if (!samplerIndex.count(sk)) {
                samplerIndex[sk] = int(samplers.size());
                samplers.push_back(std::string("{\"magFilter\":") + (nearest ? "9728" : "9729") + ",\"minFilter\":9987,\"wrapS\":" +
                                   std::to_string(wrap[std::clamp(bl->wrapS, 0, 2)]) + ",\"wrapT\":" +
                                   std::to_string(wrap[std::clamp(bl->wrapT, 0, 2)]) + "}");
            }
            textures.push_back("{\"sampler\":" + std::to_string(samplerIndex[sk]) + ",\"source\":" +
                               std::to_string(imageIndex[size_t(bl->image)]) + "}");
            j += ",\"baseColorTexture\":{\"index\":" + std::to_string(textures.size() - 1) + ",\"texCoord\":" +
                 std::to_string(std::clamp(bl->uvSet, 0, 3)) + "}";
        }
        float rough = std::clamp(std::sqrt(2.f / (std::max(mt.shininess, 0.f) + 2.f)), 0.04f, 1.f);
        if (!(mt.useSpecular || mt.sdr.valid)) rough = 1.f;
        j += ",\"metallicFactor\":0,\"roughnessFactor\":" + num(rough) + "}";
        bool cutout = mt.alphaCutout || (mt.hasPE && !(mt.alphaComp0 == 7 && mt.alphaComp1 == 7));
        if (mt.xlu) j += ",\"alphaMode\":\"BLEND\"";
        else if (cutout) j += ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5";
        bool doubleSided = false;
        for (const Mesh& me : m.meshes) if (me.material == int(i) && me.cull == 0) doubleSided = true;
        if (doubleSided) j += ",\"doubleSided\":true";
        if (mt.sdr.valid && !mt.lighting) {
            j += ",\"extensions\":{\"KHR_materials_unlit\":{}}";
            useExt("KHR_materials_unlit");
        }
        materials.push_back(j + "}");
    }

    // ---- bone nodes
    std::vector<std::string> nodeJson;
    for (size_t b = 0; b < nb; ++b) {
        const Bone& bone = m.bones[b];
        Trs t = trs(exportLocal(b, nodes.local[b]), S, nullptr);
        std::string j = "{\"name\":" + js(bone.name.empty() ? "bone_" + std::to_string(b) : bone.name);
        j += ",\"translation\":[" + num(t.t.x) + "," + num(t.t.y) + "," + num(t.t.z) + "]";
        j += ",\"rotation\":[" + num(t.r.x) + "," + num(t.r.y) + "," + num(t.r.z) + "," + num(t.r.w) + "]";
        j += ",\"scale\":[" + num(t.s.x) + "," + num(t.s.y) + "," + num(t.s.z) + "]";
        if (!bone.children.empty()) {
            j += ",\"children\":[";
            for (size_t k = 0; k < bone.children.size(); ++k) j += (k ? "," : "") + std::to_string(bone.children[k]);
            j += "]";
        }
        nodeJson.push_back(j + "}");
    }
    int skinIbm = -1;
    if (nb) {
        std::vector<float> ibm;
        for (size_t b = 0; b < nb; ++b) {
            Mat4 w = bindW[b];
            for (int r = 0; r < 3; ++r) w.at(r, 3) *= S;
            Mat4 inv = w.inverse();
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r) ibm.push_back(r == 3 ? (c == 3 ? 1.f : 0.f) : inv.at(r, c));  // column-major
        }
        skinIbm = g.acc(ibm, 5126, "MAT4", 16, 0);
    }

    // ---- meshes
    std::vector<std::string> meshJson;
    std::vector<int> sceneNodes;
    for (size_t b = 0; b < nb; ++b) if (m.bones[b].parent < 0) sceneNodes.push_back(int(b));
    for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
        const Mesh& me = m.meshes[mi];
        bool hidden = !me.visible || (me.ownerBone >= 0 && m.bones[size_t(me.ownerBone)].hidden);
        if ((hidden && !opt.hiddenMeshes) || me.indices.size() < 3) continue;
        std::vector<Vec3> pos, nrm;
        skinMesh(m, me, bind, pos, nrm);
        size_t nv = me.verts.size();
        std::vector<float> P, N, C;
        std::vector<std::vector<float>> T(4);
        std::vector<uint16_t> J0, J1;
        std::vector<float> W0, W1;
        bool needSet2 = false;
        for (size_t i = 0; i < nv; ++i) {
            const Vertex& v = me.verts[i];
            P.insert(P.end(), {pos[i].x * S, pos[i].y * S, pos[i].z * S});
            Vec3 n = normalize(nrm[i]);
            if (!std::isfinite(n.x) || (n.x == 0 && n.y == 0 && n.z == 0)) n = {0, 1, 0};
            N.insert(N.end(), {n.x, n.y, n.z});
            for (int s = 0; s < 4; ++s) T[size_t(s)].insert(T[size_t(s)].end(), {v.uv[s].x, v.uv[s].y});
            C.insert(C.end(), {std::clamp(v.color.x, 0.f, 1.f), std::clamp(v.color.y, 0.f, 1.f), std::clamp(v.color.z, 0.f, 1.f),
                               std::clamp(v.color.w, 0.f, 1.f)});
            // influences: merged per bone, largest first, at most eight, normalised
            std::vector<std::pair<float, int>> inf;
            for (int k = 0; k < v.nInf; ++k) {
                if (v.weight[k] <= 0) continue;
                bool merged = false;
                for (auto& e : inf) if (e.second == v.bone[k]) { e.first += v.weight[k]; merged = true; }
                if (!merged) inf.emplace_back(v.weight[k], v.bone[k]);
            }
            if (inf.empty()) inf.emplace_back(1.f, std::max(0, me.ownerBone));
            std::sort(inf.begin(), inf.end(), [](auto& a, auto& b) { return a.first > b.first; });
            if (inf.size() > 8) inf.resize(8);
            float sum = 0;
            for (auto& e : inf) sum += e.first;
            if (inf.size() > 4) needSet2 = true;
            for (size_t k = 0; k < 8; ++k) {
                uint16_t jj = k < inf.size() ? uint16_t(inf[k].second) : 0;
                float ww = k < inf.size() ? inf[k].first / sum : 0.f;
                (k < 4 ? J0 : J1).push_back(jj);
                (k < 4 ? W0 : W1).push_back(ww);
            }
        }
        std::vector<uint32_t> I;
        for (size_t i = 0; i + 2 < me.indices.size(); i += 3) I.insert(I.end(), {me.indices[i], me.indices[i + 2], me.indices[i + 1]});

        std::string attrs = "\"POSITION\":" + std::to_string(g.acc(P, 5126, "VEC3", 3, 34962, true)) +
                            ",\"NORMAL\":" + std::to_string(g.acc(N, 5126, "VEC3", 3, 34962));
        int uvs = std::clamp(me.uvCount, 1, 4);
        for (int s = 0; s < uvs; ++s) attrs += ",\"TEXCOORD_" + std::to_string(s) + "\":" + std::to_string(g.acc(T[size_t(s)], 5126, "VEC2", 2, 34962));
        if (me.hasColor) attrs += ",\"COLOR_0\":" + std::to_string(g.acc(C, 5126, "VEC4", 4, 34962));
        if (nb) {
            attrs += ",\"JOINTS_0\":" + std::to_string(g.acc(J0, 5123, "VEC4", 4, 34962)) +
                     ",\"WEIGHTS_0\":" + std::to_string(g.acc(W0, 5126, "VEC4", 4, 34962));
            if (needSet2)
                attrs += ",\"JOINTS_1\":" + std::to_string(g.acc(J1, 5123, "VEC4", 4, 34962)) +
                         ",\"WEIGHTS_1\":" + std::to_string(g.acc(W1, 5126, "VEC4", 4, 34962));
        }
        std::string prim = "{\"attributes\":{" + attrs + "},\"indices\":" + std::to_string(g.acc(I, 5125, "SCALAR", 1, 34963)) +
                           ",\"mode\":4";
        if (me.material >= 0) prim += ",\"material\":" + std::to_string(me.material);
        std::string targetNames, weights;
        if (!me.morphs.empty()) {
            prim += ",\"targets\":[";
            for (size_t k = 0; k < me.morphs.size(); ++k) {
                const MorphTarget& mt = me.morphs[k];
                Mesh tmp = me;
                for (size_t i = 0; i < nv && i < mt.pos.size(); ++i) tmp.verts[i].pos = mt.pos[i];
                for (size_t i = 0; i < nv && i < mt.nrm.size(); ++i) tmp.verts[i].nrm = mt.nrm[i];
                std::vector<Vec3> p2, n2;
                skinMesh(m, tmp, bind, p2, n2);
                std::vector<float> dP, dN;
                for (size_t i = 0; i < nv; ++i) {
                    Vec3 d = (p2[i] - pos[i]) * S, dn = normalize(n2[i]) - normalize(nrm[i]);
                    if (!std::isfinite(dn.x)) dn = {0, 0, 0};
                    dP.insert(dP.end(), {d.x, d.y, d.z});
                    dN.insert(dN.end(), {dn.x, dn.y, dn.z});
                }
                prim += (k ? ",{" : "{") + std::string("\"POSITION\":") + std::to_string(g.acc(dP, 5126, "VEC3", 3, 34962, true)) +
                        ",\"NORMAL\":" + std::to_string(g.acc(dN, 5126, "VEC3", 3, 34962)) + "}";
                targetNames += (k ? "," : "") + js(mt.name.empty() ? me.name + "_shape_" + std::to_string(k) : mt.name);
                weights += k ? ",0" : "0";
            }
            prim += "]";
        }
        std::string mj = "{\"name\":" + js(me.name.empty() ? "mesh_" + std::to_string(mi) : me.name) + ",\"primitives\":[" + prim + "}]";
        if (!me.morphs.empty()) mj += ",\"weights\":[" + weights + "],\"extras\":{\"targetNames\":[" + targetNames + "]}";
        meshJson.push_back(mj + "}");
        std::string nj = "{\"name\":" + js(me.name.empty() ? "mesh_" + std::to_string(mi) : me.name) + ",\"mesh\":" +
                         std::to_string(meshJson.size() - 1);
        if (nb) nj += ",\"skin\":0";
        if (hidden) {
            nj += ",\"extras\":{\"hidden\":true},\"extensions\":{\"KHR_node_visibility\":{\"visible\":false}}";
            useExt("KHR_node_visibility");
        }
        nodeJson.push_back(nj + "}");
        sceneNodes.push_back(int(nodeJson.size()) - 1);
    }

    // ---- animations
    std::vector<const Animation*> anims;
    if (opt.anim == -1) for (const Animation& a : m.anims) anims.push_back(&a);
    else if (opt.anim >= 0 && size_t(opt.anim) < m.anims.size()) anims.push_back(&m.anims[size_t(opt.anim)]);
    std::vector<std::string> animJson;
    for (const Animation* a : anims) {
        if (!nb) break;
        int frames = std::max(1, int(std::ceil(a->frameCount - 1e-3f))) + 1;
        double fps = a->fps > 0 ? a->fps : 60.0;
        std::vector<std::vector<Trs>> keys(nb);
        Pose p;
        for (int f = 0; f < frames; ++f) {
            evaluatePose(m, a, float(f), p);
            for (size_t b = 0; b < nb; ++b) keys[b].push_back(trs(exportLocal(b, p.local[b]), S, f ? &keys[b].back() : nullptr));
        }
        std::vector<float> times;
        for (int f = 0; f < frames; ++f) times.push_back(float(f / fps));
        int tAll = g.acc(times, 5126, "SCALAR", 1, 0, true);
        int tOne = -1;
        std::string samplersJ, channelsJ;
        int ns = 0;
        for (size_t b = 0; b < nb; ++b) {
            for (int path = 0; path < 3; ++path) {
                static const char* names[] = {"translation", "rotation", "scale"};
                int nc = path == 1 ? 4 : 3;
                std::vector<float> v;
                for (const Trs& t : keys[b]) {
                    if (path == 0) v.insert(v.end(), {t.t.x, t.t.y, t.t.z});
                    else if (path == 1) v.insert(v.end(), {t.r.x, t.r.y, t.r.z, t.r.w});
                    else v.insert(v.end(), {t.s.x, t.s.y, t.s.z});
                }
                bool constant = true;
                for (size_t i = size_t(nc); i < v.size() && constant; ++i)
                    if (std::fabs(v[i] - v[i % size_t(nc)]) > 1e-6f * std::max(1.f, std::fabs(v[i % size_t(nc)]))) constant = false;
                int input = tAll;
                if (constant) {
                    v.resize(size_t(nc));
                    if (tOne < 0) tOne = g.acc(std::vector<float>{0.f}, 5126, "SCALAR", 1, 0, true);
                    input = tOne;
                }
                int out = g.acc(v, 5126, path == 1 ? "VEC4" : "VEC3", nc, 0);
                samplersJ += (ns ? "," : "") + std::string("{\"input\":") + std::to_string(input) + ",\"output\":" + std::to_string(out) +
                             ",\"interpolation\":\"LINEAR\"}";
                channelsJ += (ns ? "," : "") + std::string("{\"sampler\":") + std::to_string(ns) + ",\"target\":{\"node\":" +
                             std::to_string(b) + ",\"path\":\"" + names[path] + "\"}}";
                ++ns;
            }
        }
        animJson.push_back("{\"name\":" + js(a->name) + ",\"samplers\":[" + samplersJ + "],\"channels\":[" + channelsJ + "]}");
    }

    // ---- JSON
    auto list = [](const std::vector<std::string>& v) {
        std::string r = "[";
        for (size_t i = 0; i < v.size(); ++i) r += (i ? "," : "") + v[i];
        return r + "]";
    };
    std::string j = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"fsysview\"}";
    if (!extUsed.empty()) {
        j += ",\"extensionsUsed\":[";
        for (size_t i = 0; i < extUsed.size(); ++i) j += (i ? "," : "") + js(extUsed[i]);
        j += "]";
    }
    j += ",\"scene\":0,\"scenes\":[{\"name\":" + js(m.name) + ",\"nodes\":[";
    for (size_t i = 0; i < sceneNodes.size(); ++i) j += (i ? "," : "") + std::to_string(sceneNodes[i]);
    j += "]}],\"nodes\":" + list(nodeJson);
    if (!meshJson.empty()) j += ",\"meshes\":" + list(meshJson);
    if (!materials.empty()) j += ",\"materials\":" + list(materials);
    if (!textures.empty()) j += ",\"textures\":" + list(textures) + ",\"samplers\":" + list(samplers);
    if (!images.empty()) j += ",\"images\":" + list(images);
    if (nb) {
        int root = -1;
        for (size_t b = 0; b < nb; ++b) if (m.bones[b].parent < 0) { root = int(b); break; }
        j += ",\"skins\":[{\"name\":\"skeleton\",\"inverseBindMatrices\":" + std::to_string(skinIbm);
        if (root >= 0) j += ",\"skeleton\":" + std::to_string(root);
        j += ",\"joints\":[";
        for (size_t b = 0; b < nb; ++b) j += (b ? "," : "") + std::to_string(b);
        j += "]}]";
    }
    if (!animJson.empty()) j += ",\"animations\":" + list(animJson);
    while (g.bin.size() % 4) g.bin += '\0';
    std::string bufUri;
    if (external) bufUri = ",\"uri\":" + js(uriEscape(safeStem + ".bin"));
    else if (text) bufUri = ",\"uri\":\"data:application/octet-stream;base64," + base64(g.bin.data(), g.bin.size()) + "\"";
    j += ",\"accessors\":" + list(g.accessors) + ",\"bufferViews\":" + list(g.views) + ",\"buffers\":[{\"byteLength\":" +
         std::to_string(g.bin.size()) + bufUri + "}]}";

    if (text) {
        if (external) {
            fs::path bp = dir / (safeStem + ".bin");
            std::ofstream bf(bp, std::ios::binary);
            if (!bf) throw FormatError("cannot write " + bp.string());
            bf.write(g.bin.data(), std::streamsize(g.bin.size()));
            written.push_back(bp.string());
        }
        fs::create_directories(dir);
        std::ofstream f(outPath, std::ios::binary);
        if (!f) throw FormatError("cannot write " + path);
        f.write(j.data(), std::streamsize(j.size()));
        written.push_back(path);
        return written;
    }
    while (j.size() % 4) j += ' ';

    std::string out;
    auto u32 = [&](uint32_t v) { out.append(reinterpret_cast<const char*>(&v), 4); };
    u32(0x46546C67);  // "glTF"
    u32(2);
    u32(uint32_t(12 + 8 + j.size() + 8 + g.bin.size()));
    u32(uint32_t(j.size()));
    u32(0x4E4F534A);  // JSON
    out += j;
    u32(uint32_t(g.bin.size()));
    u32(0x004E4942);  // BIN
    out += g.bin;

    fs::create_directories(dir);
    std::ofstream f(outPath, std::ios::binary);
    if (!f) throw FormatError("cannot write " + path);
    f.write(out.data(), std::streamsize(out.size()));
    written.push_back(path);
    return written;
}

}  // namespace fv
