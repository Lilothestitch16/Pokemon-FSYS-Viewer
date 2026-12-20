#include "edit/replace_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <functional>
#include <unordered_map>

#include "formats/datfile.h"
#include "formats/pkx.h"
#include "util/binary.h"

namespace fv {

namespace {

// "skin_2800 part 2.001" -> "skin_2800 part 2"
std::string baseName(std::string s) {
    size_t d = s.rfind('.');
    if (d != std::string::npos && d + 1 < s.size() && s.find_first_not_of("0123456789", d + 1) == std::string::npos) s.resize(d);
    return s;
}

Mat4 unscaled(const Mat4& W) {
    Vec3 t, sc;
    Vec4 q;
    decompose(W, t, q, sc);
    return Mat4::translate(t) * Mat4::fromQuat(q.x, q.y, q.z, q.w);
}

float det3(const Mat4& m) {
    return m.at(0, 0) * (m.at(1, 1) * m.at(2, 2) - m.at(1, 2) * m.at(2, 1)) - m.at(0, 1) * (m.at(1, 0) * m.at(2, 2) - m.at(1, 2) * m.at(2, 0)) +
           m.at(0, 2) * (m.at(1, 0) * m.at(2, 1) - m.at(1, 1) * m.at(2, 0));
}

// One output vertex in the game's bind pose.
struct OVert {
    Vec3 p, n;
    Vec2 uv;
    Vec4 col{1, 1, 1, 1};
    std::vector<std::pair<int, float>> w;  // game bones, largest first, sum 1
};
// One imported mesh converted: its target slot, game material, vertices and CW triangles.
struct OMesh {
    std::string name;
    int slot = -1;      // SDR: mesh node bone; HSD: owner joint
    int material = -1;  // game material index
    int importedMaterial = -1;
    std::vector<OVert> v;
    std::vector<uint32_t> tri;
    bool hasColor = false;
};

// imported bone -> game bone, by name; unmatched bones use their nearest matched ancestor
std::vector<int> matchedImp;
std::vector<Vec3> targetPoints;  // where the converted vertices should land in the game's T-pose
std::vector<int> mapBones(const Model& game, const Model& imp, std::vector<std::string>& notes) {
    std::map<std::string, int> byName;
    for (size_t b = 0; b < game.bones.size(); ++b) byName.emplace(game.bones[b].name, int(b));
    std::vector<int> map(imp.bones.size(), -1);
    int unmatched = 0;
    for (size_t b = 0; b < imp.bones.size(); ++b) {
        auto it = byName.find(baseName(imp.bones[b].name));
        if (it == byName.end()) it = byName.find(imp.bones[b].name);
        if (it != byName.end()) map[b] = it->second;
    }
    // matchedImp[b]: the imported bone whose name matched (b itself or an ancestor)
    matchedImp.assign(imp.bones.size(), -1);
    for (size_t b = 0; b < imp.bones.size(); ++b) if (map[b] >= 0) matchedImp[b] = int(b);
    for (size_t b = 0; b < imp.bones.size(); ++b) {
        if (map[b] >= 0) continue;
        ++unmatched;
        for (int p = imp.bones[b].parent; p >= 0; p = imp.bones[size_t(p)].parent)
            if (matchedImp[size_t(p)] == p) { map[b] = map[size_t(p)]; matchedImp[b] = p; break; }
    }
    if (unmatched) notes.push_back(std::to_string(unmatched) + " imported bones have no game bone of the same name; their weights go to the nearest matched parent");
    return map;
}

// Converts every imported mesh into game bind-pose vertices with game bone weights.
// `allowBone(b)` turns a game bone into one the format can weight (or -1).
std::vector<OMesh> convertMeshes(const Model& game, const Model& imp, const std::vector<int>& boneMap, int fallbackBone,
                                 const std::function<int(int)>& allowBone, std::vector<std::string>& notes) {
    Pose gT, iT;
    tPose(game, gT);
    tPose(imp, iT);
    std::vector<OMesh> out;
    std::vector<Vec3> pos, nrm;
    size_t lost = 0;
    for (const Mesh& me : imp.meshes) {
        if (me.indices.size() < 3) continue;
        skinMesh(imp, me, iT, pos, nrm);
        OMesh om;
        om.name = me.name;
        om.importedMaterial = me.material;
        om.hasColor = me.hasColor;
        for (size_t i = 0; i < me.verts.size(); ++i) {
            const Vertex& v = me.verts[i];
            OVert o;
            o.uv = v.uv[0];
            o.col = v.color;
            // game weights
            std::map<int, float> acc;
            Mat4 rebind = Mat4::zero();
            float tw = 0;
            for (int k = 0; k < v.nInf; ++k) {
                int ib = v.bone[k];
                float w = v.weight[k];
                if (w <= 0 || ib < 0 || size_t(ib) >= imp.bones.size()) continue;
                int gb = boneMap[size_t(ib)];
                int ab = gb >= 0 ? allowBone(gb) : -1;
                if (ab < 0) { ab = fallbackBone; ++lost; }
                acc[ab] += w;
                // follow a moved joint: the offset between the imported joint and the game joint.
                // Only the position is compared: bone orientations differ between tools (PMX bones
                // have none, Blender re-orients them, exporters may drop a bone's bind scale).
                int mb = size_t(ib) < matchedImp.size() ? matchedImp[size_t(ib)] : -1;
                Mat4 R = gb >= 0 && mb >= 0 ? Mat4::translate(gT.world[size_t(gb)].translation() - iT.world[size_t(mb)].translation()) : Mat4();
                rebind = rebind + R * w;
                tw += w;
            }
            if (acc.empty()) { acc[fallbackBone] = 1; rebind = Mat4(); tw = 1; }
            if (tw > 0) rebind = rebind * (1 / tw);
            rebind.at(3, 0) = rebind.at(3, 1) = rebind.at(3, 2) = 0;
            rebind.at(3, 3) = 1;
            o.p = rebind.point(pos[i]);
            targetPoints.push_back(o.p);
            o.n = normalize(rebind.dir(nrm[i]));
            std::vector<std::pair<int, float>> w(acc.begin(), acc.end());
            std::sort(w.begin(), w.end(), [](auto& a, auto& b) { return a.second > b.second; });
            if (w.size() > 4) w.resize(4);
            float sum = 0;
            for (auto& e : w) sum += e.second;
            for (auto& e : w) e.second /= sum;
            o.w = w;
            om.v.push_back(o);
        }
        om.tri = me.indices;  // already clockwise (GX)
        out.push_back(std::move(om));
    }
    if (lost) notes.push_back(std::to_string(lost) + " weights named bones the game cannot skin to; they went to the main bone");
    return out;
}

// game material for an imported mesh: same name, else the material of the original part with
// the mesh's name, else `fallback`
int pickMaterial(const Model& game, const Model& imp, const OMesh& om, int fallback) {
    if (om.importedMaterial >= 0 && size_t(om.importedMaterial) < imp.materials.size()) {
        std::string n = baseName(imp.materials[size_t(om.importedMaterial)].name);
        for (size_t i = 0; i < game.materials.size(); ++i) if (game.materials[i].name == n) return int(i);
    }
    std::string mn = baseName(om.name);
    for (const Mesh& gm : game.meshes) if (gm.name == mn && gm.material >= 0) return gm.material;
    return fallback;
}

// ===================================================================== SDR
struct SdrWriter {
    Bytes& b;
    uint32_t alloc(size_t n, size_t align = 32) {
        size_t p = alignUp(b.size(), align);
        b.resize(p + alignUp(n, 4), 0);
        return uint32_t(p);
    }
};

void replaceSdr(Bytes& bytes, const Model& game, const Model& imp, ReplaceReport& rep) {
    // mesh nodes and their parts
    std::vector<int> nodes;
    for (size_t b = 0; b < game.bones.size(); ++b)
        if (game.bones[b].kind == BoneKind::SdrMesh && rd32(bytes, game.bones[b].srcOffset + 0x30)) nodes.push_back(int(b));
    if (nodes.empty()) throw FormatError("this SDR model has no mesh nodes to replace");
    std::map<int, size_t> origVerts;
    for (const Mesh& me : game.meshes) origVerts[me.ownerBone] += me.verts.size();
    int mainNode = nodes[0];
    for (int n : nodes) if (origVerts[n] > origVerts[mainNode]) mainNode = n;
    auto rootOf = [&](int b) { while (game.bones[size_t(b)].parent >= 0) b = game.bones[size_t(b)].parent; return b; };
    // weights can name joints of the mesh node's skeleton only
    auto jointOf = [&](int b) {
        for (int x = b; x >= 0; x = game.bones[size_t(x)].parent)
            if (game.bones[size_t(x)].kind == BoneKind::SdrJoint) return x;
        return -1;
    };
    int fallback = -1;
    for (size_t b = 0; b < game.bones.size() && fallback < 0; ++b)
        if (game.bones[b].kind == BoneKind::SdrJoint && rootOf(int(b)) == rootOf(mainNode)) fallback = int(b);
    if (fallback < 0) throw FormatError("this SDR model has no joints");

    std::vector<int> boneMap = mapBones(game, imp, rep.notes);
    std::vector<OMesh> meshes = convertMeshes(game, imp, boneMap, fallback, jointOf, rep.notes);

    // slots: "<node name> part N" goes to that node
    std::map<int, std::vector<size_t>> slotMeshes;
    for (size_t i = 0; i < meshes.size(); ++i) {
        std::string n = baseName(meshes[i].name);
        int slot = mainNode;
        for (int nd : nodes) if (n.rfind(game.bones[size_t(nd)].name + " part", 0) == 0) slot = nd;
        meshes[i].slot = slot;
        // first material of that node's original parts as the fallback
        int fb = -1;
        for (const Mesh& gm : game.meshes) if (gm.ownerBone == slot && gm.material >= 0) { fb = gm.material; break; }
        if (fb < 0) fb = game.materials.empty() ? -1 : 0;
        meshes[i].material = pickMaterial(game, imp, meshes[i], fb);
        if (meshes[i].material < 0) throw FormatError("the game model has no material to use");
        slotMeshes[slot].push_back(i);
    }

    SdrWriter W{bytes};
    for (int nd : nodes) {
        uint32_t node = uint32_t(game.bones[size_t(nd)].srcOffset);
        uint32_t mh = rd32(bytes, node + 0x30);
        auto it = slotMeshes.find(nd);
        if (it == slotMeshes.end()) {  // no imported geometry here: no parts
            wr32(bytes, mh + 0x18, 0);
            continue;
        }
        // template part (for header words and the attribute list)
        uint32_t tmplPart = rd32(bytes, mh + 0x18);
        std::map<int, uint32_t> partOfMaterial;
        for (const Mesh& gm : game.meshes)
            if (gm.ownerBone == nd && gm.material >= 0 && !partOfMaterial.count(gm.material)) partOfMaterial[gm.material] = uint32_t(gm.srcOffset);
        if (!tmplPart) for (const Mesh& gm : game.meshes) if (gm.srcOffset) { tmplPart = uint32_t(gm.srcOffset); break; }
        if (!tmplPart) throw FormatError("no mesh part to copy the layout from");

        // all vertices of this node, then sorted into the weight table's sections
        struct V { const OVert* v; int mesh; uint32_t local; };
        std::vector<V> all;
        for (size_t mi : it->second)
            for (uint32_t k = 0; k < meshes[mi].v.size(); ++k) all.push_back({&meshes[mi].v[k], int(mi), k});
        if (all.size() > 65535) throw FormatError(game.bones[size_t(nd)].name + ": " + std::to_string(all.size()) + " vertices (an SDR mesh node holds 65535)");
        auto nodeId = [&](int bone) { return rd16(bytes, game.bones[size_t(bone)].srcOffset + 8); };
        std::stable_sort(all.begin(), all.end(), [&](const V& a, const V& c) {
            bool a1 = a.v->w.size() == 1, c1 = c.v->w.size() == 1;
            if (a1 != c1) return a1;
            int ab0 = a.v->w[0].first, cb0 = c.v->w[0].first;
            if (ab0 != cb0) return ab0 < cb0;
            if (!a1) return a.v->w[1].first < c.v->w[1].first;
            return false;
        });
        std::map<std::pair<int, uint32_t>, uint16_t> newIndex;
        for (size_t k = 0; k < all.size(); ++k) newIndex[{all[k].mesh, all[k].local}] = uint16_t(k);

        // the template's attributes: POS (+NRM, 0x18 stride) or POS + NBT (normal, binormal, tangent: 0x30)
        uint32_t attrList = rd32(bytes, tmplPart + 0x10);
        std::vector<uint8_t> attrIds;
        uint32_t vstride = 0x18;
        for (int i = 0; attrList && i < 16; ++i) {
            uint8_t a = bytes[attrList + uint32_t(i) * 8];
            if (a == 0xFF) break;
            attrIds.push_back(a);
            if (a == 9 && bytes[attrList + uint32_t(i) * 8 + 5]) vstride = bytes[attrList + uint32_t(i) * 8 + 5];
        }
        if (attrIds.empty()) attrIds = {9, 10, 13};
        bool nbt = vstride >= 0x30;
        uint32_t nv = uint32_t(all.size());
        // tangents from the UVs (for NBT layouts)
        std::vector<Vec3> tan(nbt ? nv : 0, Vec3()), bit(nbt ? nv : 0, Vec3());
        if (nbt)
            for (size_t mi : it->second) {
                const OMesh& om = meshes[mi];
                for (size_t t = 0; t + 2 < om.tri.size(); t += 3) {
                    uint16_t i0 = newIndex[{int(mi), om.tri[t]}], i1 = newIndex[{int(mi), om.tri[t + 1]}], i2 = newIndex[{int(mi), om.tri[t + 2]}];
                    const OVert &a = *all[i0].v, &b = *all[i1].v, &c = *all[i2].v;
                    Vec3 e1 = b.p - a.p, e2 = c.p - a.p;
                    float du1 = b.uv.x - a.uv.x, dv1 = b.uv.y - a.uv.y, du2 = c.uv.x - a.uv.x, dv2 = c.uv.y - a.uv.y;
                    float r = du1 * dv2 - du2 * dv1;
                    if (std::fabs(r) < 1e-12f) continue;
                    r = 1 / r;
                    Vec3 T = (e1 * dv2 - e2 * dv1) * r, B = (e2 * du1 - e1 * du2) * r;
                    for (uint16_t i : {i0, i1, i2}) { tan[i] = tan[i] + T; bit[i] = bit[i] + B; }
                }
            }
        uint32_t vb = W.alloc(nv * vstride), uvd = W.alloc(nv * 8);
        Vec3 mn{1e30f, 1e30f, 1e30f}, mx{-1e30f, -1e30f, -1e30f};
        for (uint32_t k = 0; k < nv; ++k) {
            const OVert& v = *all[k].v;
            uint32_t o = vb + k * vstride;
            wrf(bytes, o, v.p.x); wrf(bytes, o + 4, v.p.y); wrf(bytes, o + 8, v.p.z);
            wrf(bytes, o + 12, v.n.x); wrf(bytes, o + 16, v.n.y); wrf(bytes, o + 20, v.n.z);
            if (nbt) {
                // Gram-Schmidt against the normal; any perpendicular pair where the UVs give none
                Vec3 t = tan[k] - v.n * dot(v.n, tan[k]);
                if (length(t) < 1e-6f) t = cross(std::fabs(v.n.y) < 0.9f ? Vec3(0, 1, 0) : Vec3(1, 0, 0), v.n);
                t = normalize(t);
                Vec3 bn = cross(v.n, t);
                if (dot(bn, bit[k]) < 0) bn = bn * -1.f;
                wrf(bytes, o + 24, bn.x); wrf(bytes, o + 28, bn.y); wrf(bytes, o + 32, bn.z);
                wrf(bytes, o + 36, t.x); wrf(bytes, o + 40, t.y); wrf(bytes, o + 44, t.z);
            }
            wrf(bytes, uvd + k * 8, v.uv.x); wrf(bytes, uvd + k * 8 + 4, v.uv.y);
            mn = {std::min(mn.x, v.p.x), std::min(mn.y, v.p.y), std::min(mn.z, v.p.z)};
            mx = {std::max(mx.x, v.p.x), std::max(mx.y, v.p.y), std::max(mx.z, v.p.z)};
        }
        uint32_t uvl = W.alloc(8, 4);
        wr32(bytes, uvl, uvd);
        wr16(bytes, uvl + 4, uint16_t(nv));

        // weight table
        std::vector<std::pair<uint16_t, uint16_t>> runs1;                // count, id
        std::vector<std::array<uint16_t, 3>> runs2;                      // count, id1, id2
        std::vector<uint16_t> w2;
        std::vector<std::array<uint16_t, 5>> extra;                      // vertex, id1, id2, w1, w2
        for (uint32_t k = 0; k < nv; ++k) {
            const auto& w = all[k].v->w;
            if (w.size() == 1) {
                uint16_t id = nodeId(w[0].first);
                if (!runs1.empty() && runs1.back().second == id && k > 0 && all[k - 1].v->w.size() == 1) ++runs1.back().first;
                else runs1.push_back({1, id});
            } else {
                uint16_t i1 = nodeId(w[0].first), i2 = nodeId(w[1].first);
                if (!runs2.empty() && runs2.back()[1] == i1 && runs2.back()[2] == i2) ++runs2.back()[0];
                else runs2.push_back({1, i1, i2});
                float a = w[0].second, c = w[1].second;
                w2.push_back(uint16_t(std::lround(std::clamp(a / (a + c), 0.f, 1.f) * 65535.f)));
                if (w.size() > 2)
                    extra.push_back({uint16_t(k), nodeId(w[2].first), w.size() > 3 ? nodeId(w[3].first) : uint16_t(0xFFFF),
                                     uint16_t(std::lround(w[2].second * 65535.f)), uint16_t(w.size() > 3 ? std::lround(w[3].second * 65535.f) : 0)});
            }
        }
        uint32_t wt = W.alloc(0x1C, 4);
        uint32_t a1 = runs1.empty() ? 0 : W.alloc(runs1.size() * 4, 4);
        for (size_t k = 0; k < runs1.size(); ++k) { wr16(bytes, a1 + uint32_t(k) * 4, runs1[k].first); wr16(bytes, a1 + uint32_t(k) * 4 + 2, runs1[k].second); }
        uint32_t b1 = runs2.empty() ? 0 : W.alloc(runs2.size() * 6, 4);
        for (size_t k = 0; k < runs2.size(); ++k) for (int q = 0; q < 3; ++q) wr16(bytes, b1 + uint32_t(k) * 6 + uint32_t(q) * 2, runs2[k][size_t(q)]);
        uint32_t b2 = w2.empty() ? 0 : W.alloc(w2.size() * 2, 4);
        for (size_t k = 0; k < w2.size(); ++k) wr16(bytes, b2 + uint32_t(k) * 2, w2[k]);
        uint32_t c1 = extra.empty() ? 0 : W.alloc(extra.size() * 10, 4);
        for (size_t k = 0; k < extra.size(); ++k) for (int q = 0; q < 5; ++q) wr16(bytes, c1 + uint32_t(k) * 10 + uint32_t(q) * 2, extra[k][size_t(q)]);
        wr16(bytes, wt, uint16_t(runs1.size()));
        wr32(bytes, wt + 4, a1);
        wr16(bytes, wt + 8, uint16_t(runs2.size()));
        wr16(bytes, wt + 0x0A, uint16_t(w2.size()));
        wr32(bytes, wt + 0x0C, b1);
        wr32(bytes, wt + 0x10, b2);
        wr16(bytes, wt + 0x14, uint16_t(extra.size()));
        wr32(bytes, wt + 0x18, c1);

        // parts: one per game material, triangles in groups of at most 65535 corners
        std::map<int, std::vector<uint16_t>> corners;  // material -> (pos/nrm/tex index) per corner
        for (size_t mi : it->second) {
            const OMesh& om = meshes[mi];
            auto& c = corners[om.material];
            for (size_t t = 0; t + 2 < om.tri.size(); t += 3)
                for (int q = 0; q < 3; ++q) c.push_back(newIndex[{int(mi), om.tri[t + size_t(q)]}]);
            rep.triangles += om.tri.size() / 3;
        }
        uint32_t prev = 0, first = 0;
        for (auto& [mat, c] : corners) {
            uint32_t tp = partOfMaterial.count(mat) ? partOfMaterial[mat] : tmplPart;
            uint32_t part = W.alloc(0x20, 4);
            std::memcpy(&bytes[part], &bytes[tp], 0x20);
            const size_t maxGroup = 65535 - 65535 % 3;
            size_t groups = (c.size() + maxGroup - 1) / maxGroup;
            size_t per = attrIds.size() * 2;
            size_t dlLen = alignUp(groups * 3 + c.size() * per, 32);
            uint32_t dl = W.alloc(dlLen);
            uint32_t o = dl;
            for (size_t g0 = 0; g0 < c.size(); g0 += maxGroup) {
                size_t n = std::min(maxGroup, c.size() - g0);
                bytes[o] = 0x90;
                wr16(bytes, o + 1, uint16_t(n));
                o += 3;
                for (size_t k = 0; k < n; ++k)
                    for (size_t q = 0; q < attrIds.size(); ++q, o += 2) wr16(bytes, o, c[g0 + k]);  // POS, NRM / NBT, TEX0 share the index
            }
            wr32(bytes, part + 8, uint32_t(game.materials[size_t(mat)].srcOffset));
            wr16(bytes, part + 0x0C, uint16_t(groups));
            wr16(bytes, part + 0x0E, 0);
            wr32(bytes, part + 0x10, attrList);  // one vertex layout for the whole node
            wr32(bytes, part + 0x14, dl);
            wr32(bytes, part + 0x18, uint32_t(dlLen));
            wr32(bytes, part + 0x1C, 0);
            if (prev) wr32(bytes, prev + 0x1C, part); else first = part;
            prev = part;
        }
        // mesh header
        wr16(bytes, mh + 2, uint16_t(nv));
        wr32(bytes, mh + 8, vb);
        wr32(bytes, mh + 0x0C, wt);
        wr32(bytes, mh + 0x14, uvl);
        wr32(bytes, mh + 0x18, first);
        if (uint32_t bb = rd32(bytes, mh + 0x1C); bb && bb + 0x18 <= bytes.size()) {
            wrf(bytes, bb, mn.x); wrf(bytes, bb + 4, mn.y); wrf(bytes, bb + 8, mn.z);
            wrf(bytes, bb + 12, mx.x); wrf(bytes, bb + 16, mx.y); wrf(bytes, bb + 20, mx.z);
        }
        rep.vertices += nv;
        rep.meshes += int(corners.size());
    }
    bool anyColor = false;
    for (auto& m : meshes) anyColor |= m.hasColor;
    if (anyColor) rep.notes.push_back("vertex colours are not written: Battle Revolution meshes have none");
}

// ===================================================================== HSD
constexpr uint32_t JOBJ_SKELETON_ROOT = 1u << 1, JOBJ_ENVELOPE = 1u << 2;
constexpr uint32_t GX_PNMTXIDX = 0, GX_POS = 9, GX_NRM = 10, GX_CLR0 = 11, GX_TEX0 = 13, GX_NULL = 0xFF;

void replaceHsd(Bytes& dat, size_t dataBase, const Model& game, const Model& imp, ReplaceReport& rep) {
    DatFile D = DatFile::parse(dat, 0);
    auto rel = [&](size_t abs) { return uint32_t(abs - dataBase); };

    // owner: the joint of the largest envelope mesh
    std::map<int, size_t> envVerts;
    std::set<int> owners;
    for (const Mesh& me : game.meshes) {
        owners.insert(me.ownerBone);
        uint16_t fl = D.u16(rel(me.srcOffset) + 0x0C);
        if (((fl >> 12) & 3) == 2) envVerts[me.ownerBone] += me.verts.size();
    }
    if (envVerts.empty()) throw FormatError("this model has no envelope (skinned) mesh to replace");
    int owner = envVerts.begin()->first;
    for (auto& [b, n] : envVerts) if (n > envVerts[owner]) owner = b;
    uint32_t ownerJ = rel(game.bones[size_t(owner)].srcOffset);
    uint32_t ownerFlags = D.u32(ownerJ + 4);
    bool skelRoot = ownerFlags & JOBJ_SKELETON_ROOT;

    std::vector<int> boneMap = mapBones(game, imp, rep.notes);
    std::vector<OMesh> meshes = convertMeshes(game, imp, boneMap, owner, [](int b) { return b; }, rep.notes);

    // vertex positions as the envelope POBJ stores them: inverse of the matrix the loader
    // (and sysdolphin) applies at the bind pose
    Pose T;
    tPose(game, T);
    Mesh dummy;
    dummy.preBone = owner;
    Mat4 pre = skelRoot ? Mat4() : meshPreMatrix(game, dummy, T);
    int singular = 0;
    for (OMesh& om : meshes)
        for (OVert& v : om.v) {
            Mat4 M;
            if (v.w.size() == 1 && skelRoot) M = T.world[size_t(v.w[0].first)];
            else {
                M = Mat4::zero();
                for (auto& [b, w] : v.w) M = M + T.skin[size_t(b)] * w;
            }
            M = M * pre;
            if (std::fabs(det3(M)) < 1e-12f) { ++singular; continue; }
            Mat4 inv = M.inverse();
            v.p = inv.point(v.p);
            v.n = normalize(inv.dir(v.n));
        }
    if (singular) rep.notes.push_back(std::to_string(singular) + " vertices are bound to bones with zero scale; written unchanged");

    // materials and their original DOBJ / POBJ flags
    std::map<int, uint16_t> cullOf;
    for (const Mesh& me : game.meshes)
        if (me.material >= 0 && !cullOf.count(me.material)) cullOf[me.material] = D.u16(rel(me.srcOffset) + 0x0C) & 0xC000;
    int fb = -1;
    for (const Mesh& me : game.meshes) if (me.ownerBone == owner && me.material >= 0) { fb = me.material; break; }
    for (OMesh& om : meshes) {
        om.slot = owner;
        om.material = pickMaterial(game, imp, om, fb);
        if (om.material < 0) throw FormatError("the game model has no material to use");
    }

    // detach every original DOBJ chain; collect the render-pass bits for the owner
    uint32_t passBits = 0;
    for (int b : owners) {
        if (b < 0) continue;
        uint32_t j = rel(game.bones[size_t(b)].srcOffset);
        passBits |= D.u32(j + 4) & 0x1D0180u;
        if (D.isPtr(j + 0x10)) D.clearPtr(j + 0x10);
    }
    D.w32(ownerJ + 4, D.u32(ownerJ + 4) | passBits | JOBJ_ENVELOPE);

    // group the meshes per material: one DOBJ each
    std::map<int, std::vector<size_t>> byMat;
    for (size_t i = 0; i < meshes.size(); ++i) byMat[meshes[i].material].push_back(i);
    uint32_t prevDobj = DatFile::NIL;
    for (auto& [mat, list] : byMat) {
        // shared vertex arrays for this DOBJ
        std::vector<const OVert*> verts;
        std::vector<uint32_t> base;
        bool colour = false;
        for (size_t mi : list) {
            base.push_back(uint32_t(verts.size()));
            for (const OVert& v : meshes[mi].v) verts.push_back(&v);
            colour |= meshes[mi].hasColor;
        }
        if (verts.size() > 65535) throw FormatError(game.materials[size_t(mat)].name + ": more than 65535 vertices with one material");
        uint32_t nv = uint32_t(verts.size());
        uint32_t posA = D.alloc(nv * 12, 32), nrmA = D.alloc(nv * 12, 32), uvA = D.alloc(nv * 8, 32);
        uint32_t clrA = colour ? D.alloc(nv * 4, 32) : 0;
        for (uint32_t k = 0; k < nv; ++k) {
            const OVert& v = *verts[k];
            D.wf(posA + k * 12, v.p.x); D.wf(posA + k * 12 + 4, v.p.y); D.wf(posA + k * 12 + 8, v.p.z);
            D.wf(nrmA + k * 12, v.n.x); D.wf(nrmA + k * 12 + 4, v.n.y); D.wf(nrmA + k * 12 + 8, v.n.z);
            D.wf(uvA + k * 8, v.uv.x); D.wf(uvA + k * 8 + 4, v.uv.y);
            if (colour)
                for (int q = 0; q < 4; ++q) D.w8(clrA + k * 4 + uint32_t(q), uint8_t(std::lround(std::clamp((&v.col.x)[q], 0.f, 1.f) * 255)));
        }
        // attribute list: PNMTXIDX (direct), POS / NRM / [CLR0] / TEX0 (16-bit indices)
        struct A { uint32_t name, type, cnt, ct, stride, data; };
        std::vector<A> attrs = {{GX_PNMTXIDX, 1, 0, 0, 0, 0}, {GX_POS, 3, 1, 4, 12, posA}, {GX_NRM, 3, 0, 4, 12, nrmA}};
        if (colour) attrs.push_back({GX_CLR0, 3, 1, 5, 4, clrA});
        attrs.push_back({GX_TEX0, 3, 1, 4, 8, uvA});
        uint32_t al = D.alloc((attrs.size() + 1) * 0x18, 4);
        for (size_t k = 0; k <= attrs.size(); ++k) {
            uint32_t o = al + uint32_t(k) * 0x18;
            if (k == attrs.size()) { D.w32(o, GX_NULL); continue; }
            D.w32(o, attrs[k].name);
            D.w32(o + 4, attrs[k].type);
            D.w32(o + 8, attrs[k].cnt);
            D.w32(o + 0x0C, attrs[k].ct);
            D.w16(o + 0x12, uint16_t(attrs[k].stride));
            if (attrs[k].data) D.setPtr(o + 0x14, attrs[k].data);
        }
        // triangles -> POBJs of at most 10 envelopes
        struct Tri { uint32_t c[3]; };
        std::vector<Tri> tris;
        for (size_t li = 0; li < list.size(); ++li) {
            const OMesh& om = meshes[list[li]];
            for (size_t t = 0; t + 2 < om.tri.size(); t += 3)
                tris.push_back({{base[li] + om.tri[t], base[li] + om.tri[t + 1], base[li] + om.tri[t + 2]}});
        }
        rep.triangles += tris.size();
        auto envKey = [&](uint32_t v) {
            std::vector<std::pair<int, float>> k = verts[v]->w;
            std::sort(k.begin(), k.end());
            return k;
        };
        uint32_t firstPobj = DatFile::NIL, prevPobj = DatFile::NIL;
        size_t ti = 0;
        while (ti < tris.size()) {
            std::map<std::vector<std::pair<int, float>>, int> envs;
            std::vector<std::vector<std::pair<int, float>>> envList;
            std::vector<Tri> batch;
            for (; ti < tris.size(); ++ti) {
                std::vector<std::vector<std::pair<int, float>>> add;
                for (uint32_t c : tris[ti].c) {
                    auto k = envKey(c);
                    if (!envs.count(k) && std::find(add.begin(), add.end(), k) == add.end()) add.push_back(k);
                }
                if (envs.size() + add.size() > 10 || batch.size() >= 21000) break;
                for (auto& k : add) { envs[k] = int(envList.size()); envList.push_back(k); }
                batch.push_back(tris[ti]);
            }
            if (batch.empty()) throw FormatError("a triangle needs more than 10 envelopes");
            // envelope list
            uint32_t el = D.alloc((envList.size() + 1) * 4, 4);
            for (size_t e = 0; e < envList.size(); ++e) {
                uint32_t ea = D.alloc((envList[e].size() + 1) * 8, 4);
                for (size_t k = 0; k < envList[e].size(); ++k) {
                    D.setPtr(ea + uint32_t(k) * 8, rel(game.bones[size_t(envList[e][k].first)].srcOffset));
                    D.wf(ea + uint32_t(k) * 8 + 4, envList[e][k].second);
                }
                D.setPtr(el + uint32_t(e) * 4, ea);
            }
            // display list: triangles, per corner PNMTXIDX, POS, NRM, [CLR0], TEX0
            size_t per = 1 + 2 * (attrs.size() - 1);
            size_t corners = batch.size() * 3;
            size_t dlLen = alignUp(3 + corners * per, 32);
            uint32_t dl = D.alloc(dlLen, 32);
            uint32_t o = dl;
            D.w8(o, 0x90);
            D.w16(o + 1, uint16_t(corners));
            o += 3;
            for (const Tri& t : batch)
                for (uint32_t c : t.c) {
                    D.w8(o++, uint8_t(envs[envKey(c)] * 3));
                    for (size_t k = 1; k < attrs.size(); ++k) { D.w16(o, uint16_t(c)); o += 2; }
                }
            uint32_t pobj = D.alloc(0x18, 4);
            D.setPtr(pobj + 8, al);
            D.w16(pobj + 0x0C, uint16_t((2u << 12) | (cullOf.count(mat) ? cullOf[mat] : 0)));
            D.w16(pobj + 0x0E, uint16_t(dlLen / 32));
            D.setPtr(pobj + 0x10, dl);
            D.setPtr(pobj + 0x14, el);
            if (prevPobj != DatFile::NIL) D.setPtr(prevPobj + 4, pobj); else firstPobj = pobj;
            prevPobj = pobj;
        }
        uint32_t dobj = D.alloc(0x10, 4);
        D.setPtr(dobj + 8, rel(game.materials[size_t(mat)].srcOffset));
        D.setPtr(dobj + 0x0C, firstPobj);
        if (prevDobj != DatFile::NIL) D.setPtr(prevDobj + 4, dobj); else D.setPtr(ownerJ + 0x10, dobj);
        prevDobj = dobj;
        rep.vertices += nv;
        ++rep.meshes;
    }
    dat = D.serialize();
}

Bytes pkxWithDat(const Bytes& pkx, const PkxInfo& p, const Bytes& dat) {
    size_t oldEnd = alignUp(p.datOffset + p.datSize, 0x20);
    Bytes out(pkx.begin(), pkx.begin() + long(p.datOffset));
    out.insert(out.end(), dat.begin(), dat.end());
    out.resize(alignUp(out.size(), 0x20), 0);
    if (oldEnd < pkx.size()) out.insert(out.end(), pkx.begin() + long(oldEnd), pkx.end());
    wr32(out, 0, uint32_t(dat.size()));
    return out;
}

// largest distance from each point of `a` to the nearest of `b` (grid search)
float maxNearest(const std::vector<Vec3>& a, const std::vector<Vec3>& b) {
    if (a.empty() || b.empty()) return a.empty() ? 0.f : 1e30f;
    Vec3 mn = b[0], mx = b[0];
    for (auto& p : b) { mn = {std::min(mn.x, p.x), std::min(mn.y, p.y), std::min(mn.z, p.z)}; mx = {std::max(mx.x, p.x), std::max(mx.y, p.y), std::max(mx.z, p.z)}; }
    float cell = std::max({mx.x - mn.x, mx.y - mn.y, mx.z - mn.z, 1e-3f}) / 64.f;
    auto key = [&](int x, int y, int z) { return (int64_t(x) * 73856093) ^ (int64_t(y) * 19349663) ^ (int64_t(z) * 83492791); };
    std::unordered_multimap<int64_t, size_t> grid;
    auto cellOf = [&](const Vec3& p, int& x, int& y, int& z) {
        x = int(std::floor((p.x - mn.x) / cell)); y = int(std::floor((p.y - mn.y) / cell)); z = int(std::floor((p.z - mn.z) / cell));
    };
    for (size_t i = 0; i < b.size(); ++i) { int x, y, z; cellOf(b[i], x, y, z); grid.emplace(key(x, y, z), i); }
    float worst = 0;
    for (const Vec3& p : a) {
        int x, y, z;
        cellOf(p, x, y, z);
        float best = 1e30f;
        for (int r = 1; r <= 64 && best > float(r - 1) * cell; r = r * 2)
            for (int dx = -r; dx <= r; ++dx) for (int dy = -r; dy <= r; ++dy) for (int dz = -r; dz <= r; ++dz) {
                auto range = grid.equal_range(key(x + dx, y + dy, z + dz));
                for (auto it = range.first; it != range.second; ++it) best = std::min(best, length(b[it->second] - p));
            }
        if (best >= 1e29f) for (const Vec3& q : b) best = std::min(best, length(q - p));
        worst = std::max(worst, best);
    }
    return worst;
}

std::vector<Vec3> tposePoints(const Model& m) {
    Pose T;
    tPose(m, T);
    std::vector<Vec3> all, pos, nrm;
    for (const Mesh& me : m.meshes) {
        skinMesh(m, me, T, pos, nrm);
        all.insert(all.end(), pos.begin(), pos.end());
    }
    return all;
}

}  // namespace

ReplaceReport replaceModel(Document& doc, int entry, const Model& imp, const ReplaceOptions& opt) {
    if (doc.imported) throw FormatError("open the game's .fsys (or PKX / DAT / SDR) first, then replace its model");
    if (entry < 0 || size_t(entry) >= doc.models.size() || !doc.models[size_t(entry)].model) throw FormatError("no model selected");
    if (imp.meshes.empty()) throw FormatError("the imported file has no meshes");
    std::vector<int> targets{entry};
    if (opt.alsoMatching) for (int i : doc.matchingSkeletons(entry)) targets.push_back(i);

    ReplaceReport rep;
    std::vector<Bytes> newBytes;
    std::vector<Vec3> wantPoints;
    for (int e : targets) {
        const EntryModel& em = doc.models[size_t(e)];
        const Model& game = *em.model;
        Bytes bytes = doc.fsys.entries[size_t(e)].data;
        ReplaceReport r;
        targetPoints.clear();
        switch (em.kind) {
            case EntryKind::Sdr: replaceSdr(bytes, game, imp, r); break;
            case EntryKind::Dat: {
                Bytes dat(bytes.begin(), bytes.begin() + long(std::min<size_t>(bytes.size(), rd32(bytes, 0))));
                replaceHsd(dat, 0x20, game, imp, r);
                bytes.swap(dat);
                break;
            }
            case EntryKind::Pkx: {
                PkxInfo p = probePkx(bytes, doc.game);
                if (!p.valid) throw FormatError("not a PKX container");
                Bytes dat(bytes.begin() + long(p.datOffset), bytes.begin() + long(p.datOffset + p.datSize));
                replaceHsd(dat, p.datOffset + 0x20, game, imp, r);
                bytes = pkxWithDat(bytes, p, dat);
                break;
            }
            default: throw FormatError("this entry is not a game model");
        }
        if (e == entry) { rep = r; wantPoints = targetPoints; }
        newBytes.push_back(std::move(bytes));
    }
    // base textures that differ from the game's (decided on the original model)
    std::vector<std::pair<size_t, int>> textureJobs;
    if (opt.textures) {
        const Model& game = *doc.models[size_t(entry)].model;
        std::set<int> done;
        for (size_t mi = 0; mi < imp.materials.size(); ++mi) {
            const Material& im = imp.materials[mi];
            int iimg = -1;
            for (const TexLayer& l : im.layers) if (l.image >= 0) { iimg = l.image; break; }
            if (iimg < 0) continue;
            std::string n = baseName(im.name);
            for (size_t gi = 0; gi < game.materials.size(); ++gi) {
                if (game.materials[gi].name != n) continue;
                int gimg = -1;
                for (const TexLayer& l : game.materials[gi].layers)
                    if (l.image >= 0 && l.coordType == COORD_UV && l.colorOp != COP_NONE) { gimg = l.image; break; }
                if (gimg < 0 || done.count(gimg)) continue;
                done.insert(gimg);
                const Image& src = imp.images[size_t(iimg)];
                const Image& dst = game.images[size_t(gimg)];
                bool same = src.width == dst.width && src.height == dst.height && src.rgba.size() == dst.rgba.size();
                for (size_t k = 0; same && k < src.rgba.size(); ++k) same = std::abs(int(src.rgba[k]) - int(dst.rgba[k])) <= 2;
                if (!same) textureJobs.push_back({dst.dataOffset, iimg});
            }
        }
    }
    // commit, then re-read and compare the T-poses
    std::vector<Bytes> before;
    for (int e : targets) before.push_back(doc.fsys.entries[size_t(e)].data);
    try {
        for (size_t k = 0; k < targets.size(); ++k) {
            doc.replaceEntry(targets[k], newBytes[k]);
            doc.reparse(targets[k]);
            if (!doc.models[size_t(targets[k])].model) throw FormatError("the rewritten entry could not be read back");
        }
        const std::vector<Vec3>& want = wantPoints;
        for (int e : targets) {
            std::vector<Vec3> got = tposePoints(*doc.models[size_t(e)].model);
            rep.maxError = std::max({rep.maxError, maxNearest(want, got), maxNearest(got, want)});
        }
    } catch (...) {
        for (size_t k = 0; k < targets.size(); ++k) { doc.replaceEntry(targets[k], before[k]); doc.reparse(targets[k]); }
        throw;
    }

    // textures of matched materials (matched on the original model: re-reading renames generated
    // material names; images keep their data offsets)
    if (opt.textures) {
        const Model& game = *doc.models[size_t(entry)].model;
        for (auto& [dataOffset, iimg] : textureJobs) {
            int gimg = -1;
            for (size_t k = 0; k < game.images.size(); ++k) if (game.images[k].dataOffset == dataOffset) gimg = int(k);
            if (gimg < 0) continue;
            const Image& src = imp.images[size_t(iimg)];
            doc.replaceImage(entry, gimg, src.rgba, src.width, src.height);
            ++rep.texturesReplaced;
        }
    }
    rep.entries = targets;
    return rep;
}

}  // namespace fv
