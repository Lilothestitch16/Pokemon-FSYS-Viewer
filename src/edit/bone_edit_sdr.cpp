// Bone editing for Battle Revolution SDR models.
//
// SDR files use absolute offsets and no relocation table, so new structs are
// simply appended to the end of the file.
//   skeleton:  +0 name, +4 node count, +8 action count (u16), +0x0C actions, +0x10 root node
//   node:      +0 type (0 null, 2 joint, 3 mesh, 6 ...), +4 name, +8 id (u16), +0x0A flags,
//              +0x0C trans*, +0x10 rot*, +0x14 scale*, +0x18 pivots*, +0x20 animation list,
//              +0x24 first child, +0x28 next sibling; joints: +0x30 flags, +0x34 joint orient,
//              +0x44 inverse bind (3x4). Null nodes are 0x30 bytes, joints 0x74.
//   animation: per node a list of {u16 action, u16 count, records*, f32, next*};
//              record 0x10 {0, component (0 T, 1 R, 2 S), axis, 0, 0, 0, value type, exponent, keyframes*, 0}
//              keyframes 0x1C {values*, tangents*, u16 n, 0, f32 last time, keys*, u16 nkeys, u16 rate, f32}
//   skin:      mesh nodes hold weight tables that name bones by id.
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>

#include "bone_edit.h"

namespace fv {

namespace {

constexpr float kPi = 3.14159265358979f;

class SdrEditor {
public:
    SdrEditor(Bytes& b, const Model& m) : b(b), m(m) {
        if (rd16(b, 0x18) != 1) throw FormatError("bone editing supports SDR files with one skeleton");
        skel = rd32(b, rd32(b, 8));
        nodeSize = {{0, 0x30}, {2, 0x74}};
    }

    BoneEditResult run(const BoneEdit& e) {
        switch (e.op) {
            case BoneEdit::Op::Rename: rename(e.bone, e.name); break;
            case BoneEdit::Op::Add: add(e); break;
            case BoneEdit::Op::Duplicate: duplicate(e); break;
            case BoneEdit::Op::Remove: remove(e.bone, e.mode); break;
            case BoneEdit::Op::InsertParent: insertParent(e); break;
            case BoneEdit::Op::Move: move(e.bone, e.newParent); break;
            case BoneEdit::Op::Reorder: {
                int p = m.bones[size_t(e.bone)].parent;
                auto kids = childNodes(p);
                long i = long(std::find(kids.begin(), kids.end(), node(e.bone)) - kids.begin()), j = i + e.delta;
                std::swap(kids[size_t(i)], kids[size_t(j)]);
                linkChildren(p, kids);
                std::string other;
                for (size_t k = 0; k < m.bones.size(); ++k) if (node(int(k)) == kids[size_t(i)]) other = m.bones[k].name;
                res.message = "moved " + m.bones[size_t(e.bone)].name + (e.delta < 0 ? " up, above " : " down, below ") + other;
                res.newBoneName = m.bones[size_t(e.bone)].name;
                break;
            }
        }
        return res;
    }

private:
    Bytes& b;
    const Model& m;
    uint32_t skel = 0;
    std::map<uint32_t, uint32_t> nodeSize;
    BoneEditResult res;

    uint32_t alloc(size_t n, size_t align = 4) {
        size_t p = alignUp(b.size(), align);
        b.resize(p + alignUp(n, 4), 0);
        return uint32_t(p);
    }
    uint32_t allocCopy(uint32_t src, size_t n) {
        uint32_t d = alloc(n);
        std::memmove(&b[d], &b[src], n);
        return d;
    }
    uint32_t allocString(const std::string& s) {
        uint32_t p = alloc(s.size() + 1);
        std::memcpy(&b[p], s.data(), s.size());
        return p;
    }
    uint32_t allocVec(const Vec3& v) {
        uint32_t p = alloc(12);
        for (int i = 0; i < 3; ++i) wrf(b, p + uint32_t(i) * 4, v[i]);
        return p;
    }
    uint32_t node(int bone) const { return uint32_t(m.bones[size_t(bone)].srcOffset); }
    uint32_t type(int bone) const { return rd32(b, node(bone)); }
    uint32_t newId() {
        uint32_t n = rd32(b, skel + 4);
        if (n >= 0xFFFF) throw FormatError("too many bones");
        wr32(b, skel + 4, n + 1);
        return n;
    }

    // first-child word of the parent (or the skeleton's root word)
    uint32_t childWord(int parent) const { return parent >= 0 ? node(parent) + 0x24 : skel + 0x10; }
    void linkChildren(int parent, const std::vector<uint32_t>& list) {
        wr32(b, childWord(parent), list.empty() ? 0 : list[0]);
        for (size_t i = 0; i < list.size(); ++i) wr32(b, list[i] + 0x28, i + 1 < list.size() ? list[i + 1] : 0);
    }
    std::vector<uint32_t> childNodes(int parent) const {
        std::vector<uint32_t> v;
        if (parent >= 0) for (int c : m.bones[size_t(parent)].children) v.push_back(node(c));
        else for (size_t i = 0; i < m.bones.size(); ++i) if (m.bones[i].parent < 0) v.push_back(node(int(i)));
        return v;
    }

    // rest SRT so that boneLocal() of node `bone` reproduces M
    void solveLocal(int bone, const Mat4& M, Vec3& s, Vec3& r, Vec3& t) const {
        decomposeEuler(M, s, r, t);
        const Bone& bn = m.bones[size_t(bone)];
        if (bn.hasJointOrient) {
            Vec3 ds, dt;
            decomposeEuler(Mat4::rotateXYZ(bn.jointOrient).inverse() * Mat4::rotateXYZ(r), ds, r, dt);
        }
    }
    Mat4 boneLocalNoPivot(int bone, const Vec3& s, const Vec3& r, const Vec3& t) const {
        Bone bn = m.bones[size_t(bone)];
        bn.hasPivots = false;
        return boneLocal(bn, r, s, t, nullptr);
    }
    void writeVec(uint32_t nodeOff, uint32_t field, const Vec3& v) {
        uint32_t p = rd32(b, nodeOff + field);
        if (!p || p >= b.size()) { wr32(b, nodeOff + field, allocVec(v)); return; }
        for (int i = 0; i < 3; ++i) wrf(b, p + uint32_t(i) * 4, v[i]);
    }

    // ------------------------------------------------------------ rename
    void rename(int bone, const std::string& name) {
        wr32(b, node(bone) + 4, allocString(name));
        res.message = "renamed " + m.bones[size_t(bone)].name + " to " + name;
        res.newBoneName = name;
    }

    // --------------------------------------------------------------- add
    // new joint node (type 2) with the layout of the model's first joint
    uint32_t makeJoint(const std::string& name, const Vec3& t, const Vec3& r, const Vec3& s, const Mat4& parentWorld) {
        int tmpl = -1;
        for (size_t i = 0; i < m.bones.size() && tmpl < 0; ++i) if (m.bones[i].kind == BoneKind::SdrJoint) tmpl = int(i);
        if (tmpl < 0) throw FormatError("the model has no joint to copy the layout from");
        uint32_t n = allocCopy(node(tmpl), 0x74);
        wr32(b, n, 2);
        wr32(b, n + 4, allocString(name));
        wr16(b, n + 8, uint16_t(newId()));
        wr32(b, n + 0x0C, allocVec(t));
        wr32(b, n + 0x10, allocVec(r));
        wr32(b, n + 0x14, allocVec(s));
        for (uint32_t f : {0x18u, 0x1Cu, 0x20u, 0x24u, 0x28u, 0x2Cu}) wr32(b, n + f, 0);
        for (int i = 0; i < 3; ++i) wrf(b, n + 0x34 + uint32_t(i) * 4, 0);
        Mat4 inv = (parentWorld * Mat4::translate(t) * Mat4::rotateXYZ(r) * Mat4::scale(s)).inverse();
        for (int rr = 0; rr < 3; ++rr)
            for (int cc = 0; cc < 4; ++cc) wrf(b, n + 0x44 + uint32_t(rr * 4 + cc) * 4, inv.at(rr, cc));
        return n;
    }

    void move(int c, int q) {
        if (!nodeSize.count(type(c))) throw FormatError("mesh nodes cannot be moved");
        if (!nodeSize.count(type(q))) throw FormatError("bones cannot be moved under a mesh node");
        int p = m.bones[size_t(c)].parent;
        Pose rest;
        restPose(m, rest);
        leftFn = [p, q](const Pose& ps) { return ps.world[size_t(q)].inverse() * ps.world[size_t(p)]; };
        reparentChild(-1, c, rest);
        leftFn = nullptr;
        auto oldKids = childNodes(p);
        oldKids.erase(std::find(oldKids.begin(), oldKids.end(), node(c)));
        linkChildren(p, oldKids);
        auto newKids = childNodes(q);
        newKids.push_back(node(c));
        linkChildren(q, newKids);
        res.message = "moved " + m.bones[size_t(c)].name + " from " + m.bones[size_t(p)].name + " to " + m.bones[size_t(q)].name;
        res.newBoneName = m.bones[size_t(c)].name;
    }

    void insertParent(const BoneEdit& e) {
        int c = e.bone, parent = m.bones[size_t(c)].parent;
        {
            Mat4 N0 = Mat4::translate(e.trans) * Mat4::rotateXYZ(e.rot) * Mat4::scale(e.scale);
            bool id0 = true;
            for (int k = 0; k < 16; ++k) if (std::fabs(N0.m[k] - Mat4().m[k]) > 1e-6f) id0 = false;
            if (!id0 && !nodeSize.count(type(c)))
                throw FormatError("a mesh node keeps no transform of its own, so its new parent must sit at the old parent's origin (no position, rotation or scale)");
        }
        Pose rest;
        restPose(m, rest);
        uint32_t n = makeJoint(e.name, e.trans, e.rot, e.scale, parent >= 0 ? rest.world[size_t(parent)] : Mat4());
        auto kids = childNodes(parent);
        *std::find(kids.begin(), kids.end(), node(c)) = n;
        wr32(b, node(c) + 0x28, 0);
        wr32(b, n + 0x24, node(c));
        linkChildren(parent, kids);
        Mat4 N = Mat4::translate(e.trans) * Mat4::rotateXYZ(e.rot) * Mat4::scale(e.scale);
        bool ident = true;
        for (int k = 0; k < 16; ++k) if (std::fabs(N.m[k] - Mat4().m[k]) > 1e-6f) ident = false;
        if (!ident && !nodeSize.count(type(c)))
            throw FormatError("a mesh node keeps no transform of its own, so its new parent must sit at the old parent's origin (no position, rotation or scale)");
        if (!ident) {
            fixedLeft = N.inverse();
            reparentChild(-1, c, rest);
        }
        res.message = "inserted " + e.name + " as the parent of " + m.bones[size_t(c)].name +
                      (parent >= 0 ? " (under " + m.bones[size_t(parent)].name + ")" : " (new root)");
        res.newBoneName = e.name;
    }

    void add(const BoneEdit& e) {
        int tmpl = -1;
        for (size_t i = 0; i < m.bones.size() && tmpl < 0; ++i) if (m.bones[i].kind == BoneKind::SdrJoint) tmpl = int(i);
        if (tmpl < 0) throw FormatError("the model has no joint to copy the layout from");
        uint32_t n = allocCopy(node(tmpl), 0x74);
        wr32(b, n, 2);
        wr32(b, n + 4, allocString(e.name));
        wr16(b, n + 8, uint16_t(newId()));
        wr32(b, n + 0x0C, allocVec(e.trans));
        wr32(b, n + 0x10, allocVec(e.rot));
        wr32(b, n + 0x14, allocVec(e.scale));
        for (uint32_t f : {0x18u, 0x1Cu, 0x20u, 0x24u, 0x28u, 0x2Cu}) wr32(b, n + f, 0);
        for (int i = 0; i < 3; ++i) wrf(b, n + 0x34 + uint32_t(i) * 4, 0);
        Pose rest;
        restPose(m, rest);
        Mat4 world = rest.world[size_t(e.bone)] * Mat4::translate(e.trans) * Mat4::rotateXYZ(e.rot) * Mat4::scale(e.scale);
        Mat4 inv = world.inverse();
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) wrf(b, n + 0x44 + uint32_t(r * 4 + c) * 4, inv.at(r, c));
        auto kids = childNodes(e.bone);
        kids.push_back(n);
        linkChildren(e.bone, kids);
        res.message = "added " + e.name + " under " + m.bones[size_t(e.bone)].name;
        res.newBoneName = e.name;
    }

    // --------------------------------------------------------- duplicate
    uint32_t copyNode(int bone, const std::string& name, bool withChildren) {
        uint32_t src = node(bone), t = rd32(b, src);
        uint32_t n = allocCopy(src, nodeSize.at(t));
        wr32(b, n + 4, allocString(name));
        wr16(b, n + 8, uint16_t(newId()));
        for (uint32_t f : {0x0Cu, 0x10u, 0x14u}) {
            uint32_t p = rd32(b, src + f);
            if (p && p < b.size()) wr32(b, n + f, allocCopy(p, 12));
        }
        wr32(b, n + 0x24, 0);
        wr32(b, n + 0x28, 0);
        if (withChildren) {
            std::vector<uint32_t> kids;
            for (int c : m.bones[size_t(bone)].children) {
                if (!nodeSize.count(type(c))) { res.warnings.push_back("mesh node " + m.bones[size_t(c)].name + " was not copied"); continue; }
                kids.push_back(copyNode(c, m.bones[size_t(c)].name + "_copy", true));
            }
            wr32(b, n + 0x24, kids.empty() ? 0 : kids[0]);
            for (size_t i = 0; i < kids.size(); ++i) wr32(b, kids[i] + 0x28, i + 1 < kids.size() ? kids[i + 1] : 0);
        }
        return n;
    }

    void duplicate(const BoneEdit& e) {
        if (!nodeSize.count(type(e.bone))) throw FormatError("only joints and null nodes can be duplicated (this is a mesh node)");
        std::string name = e.name.empty() ? m.bones[size_t(e.bone)].name + "_copy" : e.name;
        uint32_t n = copyNode(e.bone, name, e.withChildren);
        int parent = m.bones[size_t(e.bone)].parent;
        auto kids = childNodes(parent);
        kids.insert(std::find(kids.begin(), kids.end(), node(e.bone)) + 1, n);
        linkChildren(parent, kids);
        res.message = "duplicated " + m.bones[size_t(e.bone)].name + (e.withChildren ? " with its children" : "") + " as " + name;
        res.newBoneName = name;
    }

    // ------------------------------------------------------------ remove
    struct Entry { uint32_t at; int action; };
    std::vector<Entry> entries(uint32_t nodeOff) const {
        std::vector<Entry> v;
        for (uint32_t e = rd32(b, nodeOff + 0x20), g = 0; e && e < b.size() && g < 512; e = rd32(b, e + 0x0C), ++g) v.push_back({e, rd16(b, e)});
        return v;
    }

    // sampled track: one s16 sample per frame (value at frame k), 60 samples / s
    uint32_t sampledTrack(const std::vector<float>& v, int& exponent) {
        float mx = 0;
        for (float x : v) mx = std::max(mx, std::fabs(x));
        exponent = 15;
        while (exponent > 0 && mx * float(1 << exponent) > 32767.f) --exponent;
        uint32_t vals = alloc(v.size() * 2, 32);
        for (size_t i = 0; i < v.size(); ++i)
            wr16(b, vals + uint32_t(i) * 2, uint16_t(int16_t(std::clamp(std::lround(v[i] * float(1 << exponent)), -32768L, 32767L))));
        uint32_t kf = alloc(0x1C);
        wr32(b, kf, vals);
        wr16(b, kf + 8, uint16_t(v.size()));
        wrf(b, kf + 0x0C, float(v.size() - 1) / 60.f);
        wr16(b, kf + 0x16, 60);
        wr32(b, kf + 0x18, 0xC996B438u);
        return kf;
    }

    Mat4 fixedLeft;  // bone < 0: insert parent (new local = fixedLeft * local)
    std::function<Mat4(const Pose&)> leftFn;  // move: per-pose left matrix (bake every action)
    Mat4 leftOf(const Pose& p, int bone) const { return leftFn ? leftFn(p) : bone >= 0 ? p.local[size_t(bone)] : fixedLeft; }

    void reparentChild(int bone, int c, const Pose& rest) {
        Vec3 s0, r0, t0;
        solveLocal(c, leftOf(rest, bone) * rest.local[size_t(c)], s0, r0, t0);
        {
            Mat4 M = leftOf(rest, bone) * rest.local[size_t(c)], back = boneLocalNoPivot(c, s0, r0, t0);
            float err = 0;
            for (int k = 0; k < 12; ++k) err = std::max(err, std::fabs(back.m[k] - M.m[k]));
            if (err > 1e-4f * (1.f + length(t0)))
                res.warnings.push_back(m.bones[size_t(c)].name + ": the combined transform has shear, its rest pose is approximated");
        }
        uint32_t cn = node(c);
        if (type(c) == 0 && rd32(b, cn + 0x18)) wr32(b, cn + 0x18, 0);  // pivots are folded into the new transform
        writeVec(cn, 0x0C, t0);
        writeVec(cn, 0x10, r0);
        writeVec(cn, 0x14, s0);

        auto eb = bone >= 0 ? entries(node(bone)) : std::vector<Entry>(), ec = entries(cn);
        std::map<int, uint32_t> byB, byC;
        for (auto& e : eb) byB[e.action] = e.at;
        for (auto& e : ec) byC[e.action] = e.at;
        std::vector<uint32_t> chain;
        std::map<int, uint32_t> actions;  // every clip that moves the bone or the child is baked
        for (auto& [a, at] : byB) actions[a] = at;
        for (auto& [a, at] : byC) if (!actions.count(a)) actions[a] = at;
        if (leftFn) for (size_t a = 0; a < m.anims.size(); ++a) if (!actions.count(int(a))) actions[int(a)] = 0;
        for (auto& [a, src] : actions) {
            if (size_t(a) >= m.anims.size()) continue;
            const Animation& A = m.anims[size_t(a)];
            int frames = std::max(1, int(std::ceil(A.frameCount - 1e-3f)));
            std::vector<std::vector<float>> ch(9);
            Pose p;
            Vec3 prev = r0;
            float shear = 0;
            for (int f = 0; f <= frames; ++f) {
                evaluatePose(m, &A, float(f), p);
                Vec3 s, r, t;
                Mat4 Mf = leftOf(p, bone) * p.local[size_t(c)];
                solveLocal(c, Mf, s, r, t);
                Mat4 back = boneLocalNoPivot(c, s, r, t);
                for (int k = 0; k < 12; ++k) shear = std::max(shear, std::fabs(back.m[k] - Mf.m[k]) / (1.f + length(t)));
                for (int k = 0; k < 3; ++k) {
                    while (r[k] - prev[k] > kPi) r[k] -= 2 * kPi;
                    while (r[k] - prev[k] < -kPi) r[k] += 2 * kPi;
                }
                prev = r;
                for (int k = 0; k < 3; ++k) { ch[k].push_back(t[k]); ch[3 + k].push_back(r[k]); ch[6 + k].push_back(s[k]); }
            }
            if (shear > 1e-4f) res.warnings.push_back(m.bones[size_t(c)].name + ": non-uniform scale in the parent change in animation " + std::to_string(a) + " cannot be stored in a joint; the bone's motion there is approximated");
            const float restv[9] = {t0.x, t0.y, t0.z, r0.x, r0.y, r0.z, s0.x, s0.y, s0.z};
            std::vector<std::array<uint8_t, 4>> recs;  // comp, axis, exponent + keyframe offset below
            std::vector<uint32_t> kfs;
            for (int k = 0; k < 9; ++k) {
                bool moves = false;
                for (float v : ch[k]) if (std::fabs(v - restv[k]) > 1e-5f * std::max(1.f, std::fabs(restv[k]))) moves = true;
                if (!moves) continue;
                int ex = 0;
                kfs.push_back(sampledTrack(ch[k], ex));
                recs.push_back({uint8_t(k / 3), uint8_t(k % 3 + 1), uint8_t(ex), 0});
            }
            // the child's other records (components the editor does not decode) stay
            std::vector<uint32_t> keepRecs;
            if (byC.count(a)) {
                uint32_t e = byC[a];
                for (int i = 0; i < rd16(b, e + 2); ++i) {
                    uint32_t f = rd32(b, e + 4) + uint32_t(i) * 0x10;
                    if (rd8(b, f + 1) > 2) keepRecs.push_back(f);
                }
            }
            size_t n = recs.size() + keepRecs.size();
            if (!n) continue;
            uint32_t list = alloc(n * 0x10);
            for (size_t i = 0; i < recs.size(); ++i) {
                uint32_t f = list + uint32_t(i) * 0x10;
                wr8(b, f + 1, recs[i][0]);
                wr8(b, f + 2, recs[i][1]);
                wr8(b, f + 6, 8);  // s16
                wr8(b, f + 7, recs[i][2]);
                wr32(b, f + 8, kfs[i]);
            }
            for (size_t i = 0; i < keepRecs.size(); ++i) std::memmove(&b[list + uint32_t(recs.size() + i) * 0x10], &b[keepRecs[i]], 0x10);
            uint32_t ent = src ? allocCopy(src, 0x10) : alloc(0x10);
            if (!src) wrf(b, ent + 8, A.frameCount / 60.f);
            wr16(b, ent, uint16_t(a));
            wr16(b, ent + 2, uint16_t(n));
            wr32(b, ent + 4, list);
            chain.push_back(ent);
        }
        wr32(b, cn + 0x20, chain.empty() ? 0 : chain[0]);
        for (size_t i = 0; i < chain.size(); ++i) wr32(b, chain[i] + 0x0C, i + 1 < chain.size() ? chain[i + 1] : 0);
    }

    // per vertex influences of a mesh node (bone ids, as the loader reads them)
    std::vector<std::vector<std::pair<int, float>>> influences(uint32_t mh) const {
        int nv = rd16(b, mh + 2);
        std::vector<std::vector<std::pair<int, float>>> inf(size_t(std::max(nv, 0)));
        uint32_t w = rd32(b, mh + 0x0C);
        if (!w) return inf;
        size_t vi = 0;
        uint32_t a1 = rd32(b, w + 4);
        for (int i = 0; i < rd16(b, w) && a1; ++i)
            for (int k = 0; k < rd16(b, a1 + uint32_t(i) * 4) && vi < inf.size(); ++k) inf[vi++] = {{rd16(b, a1 + uint32_t(i) * 4 + 2), 1.f}};
        uint32_t b1 = rd32(b, w + 0x0C), b2 = rd32(b, w + 0x10);
        size_t count = 0;
        for (int i = 0; i < rd16(b, w + 8) && b1 && b2; ++i) {
            int cnt = rd16(b, b1 + uint32_t(i) * 6), x = rd16(b, b1 + uint32_t(i) * 6 + 2), y = rd16(b, b1 + uint32_t(i) * 6 + 4);
            for (int k = 0; k < cnt && vi < inf.size(); ++k) {
                float wt = rd16(b, b2 + uint32_t(count + size_t(k)) * 2) / 65535.f;
                inf[vi++] = {{x, wt}, {y, 1.f - wt}};
            }
            count += size_t(cnt);
        }
        uint32_t c1 = rd32(b, w + 0x18);
        for (int i = 0; i < rd16(b, w + 0x14) && c1; ++i) {
            uint32_t e = c1 + uint32_t(i) * 10;
            int v = rd16(b, e), x = rd16(b, e + 2), y = rd16(b, e + 4);
            float w1 = rd16(b, e + 6) / 65535.f, w2 = rd16(b, e + 8) / 65535.f;
            if (v >= nv) continue;
            for (auto& p : inf[size_t(v)]) p.second *= (1.f - w1 - w2);
            inf[size_t(v)].push_back({x, w1});
            if (y != 0xFFFF) inf[size_t(v)].push_back({y, w2});
        }
        return inf;
    }

    // rewrites the weight tables: bone id `from` becomes `to`; returns the number of entries
    int retarget(uint32_t mh, int from, int to) {
        uint32_t w = rd32(b, mh + 0x0C);
        if (!w) return 0;
        int n = 0;
        auto fix = [&](uint32_t at) { if (rd16(b, at) == from) { wr16(b, at, uint16_t(to)); ++n; } };
        uint32_t a1 = rd32(b, w + 4);
        for (int i = 0; i < rd16(b, w) && a1; ++i) fix(a1 + uint32_t(i) * 4 + 2);
        uint32_t b1 = rd32(b, w + 0x0C);
        for (int i = 0; i < rd16(b, w + 8) && b1; ++i) { fix(b1 + uint32_t(i) * 6 + 2); fix(b1 + uint32_t(i) * 6 + 4); }
        uint32_t c1 = rd32(b, w + 0x18);
        for (int i = 0; i < rd16(b, w + 0x14) && c1; ++i) { fix(c1 + uint32_t(i) * 10 + 2); fix(c1 + uint32_t(i) * 10 + 4); }
        return n;
    }

    // deletes faces whose three vertices are skinned only to bone id `id`
    size_t deleteFaces(uint32_t mh, int id) {
        auto inf = influences(mh);
        std::vector<char> only(inf.size(), 0);
        for (size_t v = 0; v < inf.size(); ++v) {
            bool o = !inf[v].empty();
            for (auto& [bn, w] : inf[v]) if (w > 1e-5f && bn != id) o = false;
            only[v] = o;
        }
        size_t removed = 0;
        for (uint32_t p = rd32(b, mh + 0x18), g = 0; p && p < b.size() && g < 256; p = rd32(b, p + 0x1C), ++g) {
            uint32_t va = rd32(b, p + 0x10), faces = rd32(b, p + 0x14);
            if (!va || !faces) continue;
            std::vector<int> attrs;
            for (int i = 0; i < 16; ++i) { uint8_t a = rd8(b, va + uint32_t(i) * 8); if (a == 0xFF) break; attrs.push_back(a); }
            int posAt = -1;
            for (size_t i = 0; i < attrs.size(); ++i) if (attrs[i] == 9) posAt = int(i);
            if (posAt < 0) continue;
            uint32_t rec = uint32_t(attrs.size()) * 2;
            std::vector<uint32_t> keep;
            size_t drop = 0;
            uint32_t o = faces;
            for (int gi = 0; gi < rd16(b, p + 0x0C); ++gi) {
                uint8_t op = rd8(b, o);
                uint16_t count = rd16(b, o + 1);
                o += 3;
                std::vector<uint32_t> c;
                for (int v = 0; v < count; ++v, o += rec) c.push_back(o);
                std::vector<std::array<uint32_t, 3>> tris;
                switch (op & 0xF8) {
                    case 0x80: for (size_t i = 0; i + 3 < c.size(); i += 4) { tris.push_back({c[i], c[i + 1], c[i + 2]}); tris.push_back({c[i], c[i + 2], c[i + 3]}); } break;
                    case 0x90: for (size_t i = 0; i + 2 < c.size(); i += 3) tris.push_back({c[i], c[i + 1], c[i + 2]}); break;
                    case 0x98: for (size_t i = 0; i + 2 < c.size(); ++i) tris.push_back(i & 1 ? std::array<uint32_t, 3>{c[i + 1], c[i], c[i + 2]} : std::array<uint32_t, 3>{c[i], c[i + 1], c[i + 2]}); break;
                    case 0xA0: for (size_t i = 1; i + 1 < c.size(); ++i) tris.push_back({c[0], c[i], c[i + 1]}); break;
                    default: throw FormatError("unknown primitive in an SDR mesh");
                }
                for (auto& t : tris) {
                    bool all = true;
                    for (uint32_t v : t) {
                        uint16_t pi = rd16(b, v + uint32_t(posAt) * 2);
                        if (pi >= only.size() || !only[pi]) all = false;
                    }
                    if (all) ++drop;
                    else keep.insert(keep.end(), t.begin(), t.end());
                }
            }
            if (!drop) continue;
            removed += drop;
            Bytes out;
            int groups = 0;
            for (size_t i = 0; i < keep.size(); i += 65535) {
                size_t n = std::min<size_t>(65535, keep.size() - i);
                out.push_back(0x90);
                out.push_back(uint8_t(n >> 8));
                out.push_back(uint8_t(n));
                for (size_t k = 0; k < n; ++k) out.insert(out.end(), b.begin() + keep[i + k], b.begin() + keep[i + k] + rec);
                ++groups;
            }
            uint32_t at = alloc(std::max<size_t>(out.size(), 4), 32);
            if (!out.empty()) std::memcpy(&b[at], out.data(), out.size());
            wr32(b, p + 0x14, at);
            wr16(b, p + 0x0C, uint16_t(groups));
        }
        return removed;
    }

    void remove(int bone, RemoveMode mode) {
        const Bone& B = m.bones[size_t(bone)];
        if (B.parent < 0) throw FormatError("the root node cannot be removed");
        if (!nodeSize.count(type(bone))) throw FormatError("mesh nodes cannot be removed");
        for (int c : B.children)
            if (!nodeSize.count(type(c))) throw FormatError("the bone has a mesh node as a child; remove or move that first");
        int parent = B.parent;
        int skinTo = parent;
        while (skinTo >= 0 && m.bones[size_t(skinTo)].kind != BoneKind::SdrJoint) skinTo = m.bones[size_t(skinTo)].parent;
        int id = rd16(b, node(bone) + 8);
        Pose rest;
        restPose(m, rest);

        size_t removedTris = 0;
        int moved = 0;
        for (size_t i = 0; i < m.bones.size(); ++i) {
            uint32_t n = node(int(i));
            if (rd32(b, n) != 3) continue;
            uint32_t mh = rd32(b, n + 0x30);
            if (!mh || mh >= b.size()) continue;
            if (mode == RemoveMode::DeleteParts) removedTris += deleteFaces(mh, id);
            if (skinTo < 0) {
                auto inf = influences(mh);
                for (auto& v : inf) for (auto& [bn, w] : v) if (bn == id && w > 0) throw FormatError("no joint above the bone can take over its skin weights");
                continue;
            }
            moved += retarget(mh, id, rd16(b, node(skinTo) + 8));
        }

        for (int c : B.children) reparentChild(bone, c, rest);

        std::vector<uint32_t> kids;
        for (int c : m.bones[size_t(parent)].children) {
            if (c != bone) { kids.push_back(node(c)); continue; }
            for (int g : B.children) kids.push_back(node(g));
        }
        linkChildren(parent, kids);
        res.message = "removed " + B.name + ": " + std::to_string(B.children.size()) + " child bone(s) moved to " + m.bones[size_t(parent)].name;
        if (moved) res.message += ", " + std::to_string(moved) + " skin weight entr" + (moved == 1 ? "y" : "ies") + " moved to " + m.bones[size_t(skinTo)].name;
        if (mode == RemoveMode::DeleteParts) res.message += ", " + std::to_string(removedTris) + " triangle(s) deleted";
        res.newBoneName = m.bones[size_t(parent)].name;
        res.warnings.push_back("bone id " + std::to_string(id) + " is left unused (ids of the other bones do not change)");
    }
};

}  // namespace

BoneEditResult sdrBoneEdit(Bytes& sdr, const Model& model, const BoneEdit& edit) {
    SdrEditor ed(sdr, model);
    return ed.run(edit);
}

}  // namespace fv
