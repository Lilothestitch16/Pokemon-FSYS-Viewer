// Bone editing for HSD .dat models (Pokemon Colosseum / XD).
//
// Joint tree:   JOBJ (0x40): +0 name (class name), +4 flags, +8 child, +0x0C next,
//               +0x10 DOBJ list, +0x14 rot, +0x20 scale, +0x2C trans, +0x38 inverse bind, +0x3C RObj
// Animations:   per scene description, arrays of AnimJoint / MatAnimJoint / ShapeAnimJoint
//               trees that mirror the JOBJ tree node for node (child +0, next +4).
// References:   envelopes and rigid POBJs point at JOBJs.
//
// Structural edits rebuild the child / next links of the JOBJ tree and of
// every animation tree from an in-memory copy, so the trees stay parallel.
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <set>

#include "bone_edit.h"
#include "formats/datfile.h"

namespace fv {

namespace {

constexpr uint32_t NIL = DatFile::NIL;
constexpr float kPi = 3.14159265358979f;
enum : uint32_t {
    J_SKEL = 1u << 0, J_SKELROOT = 1u << 1, J_ENVELOPE = 1u << 2, J_HIDDEN = 1u << 4, J_PTCL = 1u << 5,
    J_SPLINE = 1u << 14, J_QUAT = 1u << 17,
};
// JOBJ flag bits that describe how the joint's own DOBJs are drawn
constexpr uint32_t kDobjFlags = J_ENVELOPE | (1u << 7) | (1u << 8) | (1u << 16) | (7u << 18) | (7u << 28);
enum GXAttr { GX_PNMTXIDX = 0, GX_POS = 9, GX_NRM = 10, GX_CLR0 = 11, GX_CLR1 = 12, GX_TEX0 = 13, GX_NBT = 25, GX_NULL = 0xFF };

struct Attr {
    uint32_t desc;  // offset of the 0x18-byte descriptor
    uint32_t name, type, compCnt, compType;
    int frac, stride;
    uint32_t data;
};

int compSize(uint32_t ct) { return ct == 0 || ct == 1 ? 1 : ct == 2 || ct == 3 ? 2 : 4; }
int colorSize(uint32_t ct) {
    switch (ct) { case 0: return 2; case 1: return 3; case 2: return 4; case 3: return 2; case 4: return 3; default: return 4; }
}
int numComps(const Attr& a) {
    switch (a.name) {
        case GX_POS: return a.compCnt == 0 ? 2 : 3;
        case GX_NRM: return a.compCnt == 0 ? 3 : 9;
        case GX_NBT: return 9;
        default: return a.name >= GX_TEX0 && a.name <= GX_TEX0 + 7 ? (a.compCnt == 0 ? 1 : 2) : 0;
    }
}

// one decoded triangle: byte offsets of its three vertex records
struct Tri { uint32_t v[3]; };
struct Prim { uint8_t op; std::vector<Tri> tris; uint32_t start, end; bool triangles; };

Bytes packed(uint32_t v) {
    Bytes o;
    do {
        uint8_t b = v & 0x7F;
        v >>= 7;
        if (v) b |= 0x80;
        o.push_back(b);
    } while (v);
    return o;
}

class HsdEditor {
public:
    HsdEditor(Bytes& file, size_t dataBase, const Model& m) : file_(file), D(DatFile::parse(file, 0)), m(m), base(dataBase) {
        build();
    }

    BoneEditResult run(const BoneEdit& e) {
        switch (e.op) {
            case BoneEdit::Op::Rename: rename(e.bone, e.name); break;
            case BoneEdit::Op::Add: add(e); break;
            case BoneEdit::Op::Duplicate: duplicate(e); break;
            case BoneEdit::Op::Remove: remove(e.bone, e.mode); break;
            case BoneEdit::Op::InsertParent: insertParent(e); break;
            case BoneEdit::Op::Move: move(e.bone, e.newParent); break;
            case BoneEdit::Op::Reorder: reorder(e.bone, e.delta); break;
        }
        file_ = D.serialize();
        return res;
    }

private:
    Bytes& file_;
    DatFile D;
    const Model& m;
    size_t base;
    BoneEditResult res;
    std::map<std::string, std::vector<int>> shearAnims;  // child -> animations with non-uniform parent scale

    struct JNode { uint32_t off; int parent = -1; std::vector<int> kids; int group = 0; std::string name; };
    std::vector<JNode> nodes;
    struct Group { uint32_t desc = NIL; int sym = -1; std::vector<int> tops; };
    std::vector<Group> groups;
    struct ATree { int group, kind, index; uint32_t entryAt; std::vector<uint32_t> nodeOf; };
    std::vector<ATree> trees;
    std::map<uint32_t, int> boneAt;  // JOBJ offset -> model bone (original tree)

    uint32_t P(uint32_t at) const { return D.ptr(at); }
    std::vector<int>& siblings(int n) { return nodes[n].parent >= 0 ? nodes[nodes[n].parent].kids : groups[nodes[n].group].tops; }

    // ------------------------------------------------------------- tree
    void build() {
        std::set<uint32_t> seen;
        std::function<void(uint32_t, int, int, std::vector<int>&)> walk = [&](uint32_t j, int parent, int g, std::vector<int>& list) {
            for (int guard = 0; j != NIL && guard < 4096; ++guard) {
                if (seen.count(j)) return;
                seen.insert(j);
                int idx = int(nodes.size());
                nodes.push_back({j, parent, {}, g, {}});
                list.push_back(idx);
                std::vector<int> kids;
                walk(P(j + 8), idx, g, kids);
                nodes[idx].kids = kids;
                j = P(j + 0x0C);
            }
        };
        uint32_t scene = NIL;
        std::vector<int> jointSyms;
        for (size_t i = 0; i < D.roots.size(); ++i) {
            const auto& r = D.roots[i];
            if (r.name == "scene_data") scene = r.off;
            else if (r.name.size() > 6 && r.name.compare(r.name.size() - 6, 6, "_joint") == 0) jointSyms.push_back(int(i));
        }
        if (scene != NIL) {
            uint32_t arr = P(scene);
            for (uint32_t i = 0; arr != NIL && i < 16; ++i) {
                uint32_t d = P(arr + i * 4);
                if (d == NIL) break;
                Group g;
                g.desc = d;
                groups.push_back(g);
                std::vector<int> tops;
                walk(P(d), -1, int(groups.size()) - 1, tops);
                groups.back().tops = tops;
            }
        }
        for (int s : jointSyms) {
            Group g;
            g.sym = s;
            groups.push_back(g);
            std::vector<int> tops;
            walk(D.roots[s].off, -1, int(groups.size()) - 1, tops);
            groups.back().tops = tops;
        }
        if (nodes.size() != m.bones.size()) throw FormatError("joint tree does not match the parsed model");
        for (size_t i = 0; i < nodes.size(); ++i) {
            if (m.bones[i].srcOffset != base + nodes[i].off) throw FormatError("joint tree does not match the parsed model");
            nodes[i].name = m.bones[i].name;
            boneAt[nodes[i].off] = int(i);
        }
        // animation trees
        for (size_t gi = 0; gi < groups.size(); ++gi) {
            uint32_t d = groups[gi].desc;
            if (d == NIL) continue;
            for (int k = 0; k < 3; ++k) {
                uint32_t arr = P(d + 4 + uint32_t(k) * 4);
                for (int i = 0; arr != NIL && i < 256; ++i) {
                    uint32_t at = arr + uint32_t(i) * 4;
                    uint32_t root = P(at);
                    if (root == NIL) break;
                    ATree t{int(gi), k, i, at, std::vector<uint32_t>(nodes.size(), NIL)};
                    std::function<void(uint32_t, const std::vector<int>&)> par = [&](uint32_t a, const std::vector<int>& list) {
                        for (int idx : list) {
                            if (a == NIL) break;
                            t.nodeOf[idx] = a;
                            par(P(a), nodes[idx].kids);
                            a = P(a + 4);
                        }
                    };
                    par(root, groups[gi].tops);
                    trees.push_back(std::move(t));
                }
            }
        }
    }

    int newNode(uint32_t off, int parent, int group, const std::string& name) {
        nodes.push_back({off, parent, {}, group, name});
        for (auto& t : trees) t.nodeOf.push_back(NIL);
        return int(nodes.size()) - 1;
    }

    static size_t animNodeSize(int kind) { return kind == 0 ? 0x14 : 0x0C; }

    void relink() {
        std::function<void(const std::vector<int>&)> linkJ = [&](const std::vector<int>& list) {
            for (size_t i = 0; i < list.size(); ++i) {
                const JNode& n = nodes[list[i]];
                D.setPtr(n.off + 8, n.kids.empty() ? NIL : nodes[n.kids[0]].off);
                D.setPtr(n.off + 0x0C, i + 1 < list.size() ? nodes[list[i + 1]].off : NIL);
                linkJ(n.kids);
            }
        };
        for (auto& g : groups) {
            linkJ(g.tops);
            if (g.tops.empty()) continue;
            if (g.desc != NIL) D.setPtr(g.desc, nodes[g.tops[0]].off);
            else if (g.sym >= 0) D.roots[size_t(g.sym)].off = nodes[g.tops[0]].off;
        }
        for (auto& t : trees) {
            std::vector<char> need(nodes.size(), 0);
            std::function<bool(const std::vector<int>&)> needs = [&](const std::vector<int>& list) {
                bool later = false;
                for (size_t i = list.size(); i-- > 0;) {
                    bool sub = needs(nodes[list[i]].kids);
                    bool n = t.nodeOf[list[i]] != NIL || sub || later;
                    need[list[i]] = n;
                    later = n;
                }
                return later;
            };
            const auto& tops = groups[t.group].tops;
            if (!needs(tops)) continue;
            for (size_t i = 0; i < nodes.size(); ++i)
                if (need[i] && t.nodeOf[i] == NIL) t.nodeOf[i] = D.alloc(animNodeSize(t.kind));
            std::function<void(const std::vector<int>&)> link = [&](const std::vector<int>& list) {
                for (size_t i = 0; i < list.size(); ++i) {
                    int x = list[i];
                    if (!need[x]) continue;
                    uint32_t a = t.nodeOf[x];
                    const auto& kids = nodes[x].kids;
                    D.setPtr(a, !kids.empty() && need[kids[0]] ? t.nodeOf[kids[0]] : NIL);
                    D.setPtr(a + 4, i + 1 < list.size() && need[list[i + 1]] ? t.nodeOf[list[i + 1]] : NIL);
                    link(kids);
                }
            };
            link(tops);
            D.setPtr(t.entryAt, t.nodeOf[tops[0]]);
        }
    }

    // Unnamed joints are listed as JOBJ_<index>; that index changes when the
    // tree changes, so structural edits store the current names in the file.
    void freezeNames() {
        int frozen = 0;
        for (auto& n : nodes)
            if (P(n.off) == NIL && !n.name.empty()) { D.setPtr(n.off, D.allocString(n.name)); ++frozen; }
        if (frozen) res.warnings.push_back(std::to_string(frozen) + " unnamed joints got their listed names (JOBJ_n) stored, so the names stay the same after the edit");
    }

    void writeSRT(uint32_t j, const Vec3& s, const Vec3& r, const Vec3& t) {
        for (int i = 0; i < 3; ++i) {
            D.wf(j + 0x14 + uint32_t(i) * 4, r[i]);
            D.wf(j + 0x20 + uint32_t(i) * 4, s[i]);
            D.wf(j + 0x2C + uint32_t(i) * 4, t[i]);
        }
    }

    // ------------------------------------------------------------ rename
    void rename(int b, const std::string& name) {
        D.setPtr(nodes[b].off, D.allocString(name));
        res.message = "renamed " + m.bones[b].name + " to " + name;
        res.newBoneName = name;
    }

    // --------------------------------------------------------------- add
    void add(const BoneEdit& e) {
        int parent = e.bone;
        uint32_t j = D.alloc(0x40);
        writeSRT(j, e.scale, e.rot, e.trans);
        D.setPtr(j, D.allocString(e.name));
        int n = newNode(j, parent, nodes[parent].group, e.name);
        nodes[parent].kids.push_back(n);
        freezeNames();
        relink();
        res.message = "added " + e.name + " under " + m.bones[parent].name;
        res.newBoneName = e.name;
    }

    // ----------------------------------------------------------- reorder
    // Sibling order only: transforms, skinning and animation do not change. The
    // animation trees follow because they are re-linked from the joint tree.
    void reorder(int b, int delta) {
        auto& sib = siblings(b);
        long i = long(std::find(sib.begin(), sib.end(), b) - sib.begin()), j = i + delta;
        std::swap(sib[size_t(i)], sib[size_t(j)]);
        int other = sib[size_t(i)];
        freezeNames();
        relink();
        res.message = "moved " + m.bones[size_t(b)].name + (delta < 0 ? " up, above " : " down, below ") + m.bones[size_t(other)].name;
        res.newBoneName = m.bones[size_t(b)].name;
    }

    // -------------------------------------------------------------- move
    void move(int c, int q) {
        int p = nodes[c].parent;
        if (nodes[q].group != nodes[c].group) throw FormatError("the new parent belongs to another skeleton in this file");
        if (D.u32(nodes[c].off + 4) & J_SKELROOT)
            res.warnings.push_back(nodes[c].name + " is a skeleton root; meshes skinned below it keep their own frame");
        Pose rest;
        restPose(m, rest);
        // the skeleton after the move (bones only), for the envelope pre-matrices
        Model after;
        after.bones = m.bones;
        auto& ok = after.bones[size_t(p)].children;
        ok.erase(std::find(ok.begin(), ok.end(), c));
        after.bones[size_t(q)].children.push_back(c);
        Bone& cb = after.bones[size_t(c)];
        cb.parent = q;
        Mat4 L = rest.world[size_t(q)].inverse() * rest.world[size_t(p)] * rest.local[size_t(c)];
        decomposeEuler(L, cb.scale, cb.rot, cb.trans);
        cb.useQuat = false;
        // finishPose needs parents before children: the moved subtree may now sit above its parent's index
        Pose restAfter;
        {
            restAfter.local.assign(after.bones.size(), Mat4());
            restAfter.world.assign(after.bones.size(), Mat4());
            for (size_t i = 0; i < after.bones.size(); ++i) {
                const Bone& bn = after.bones[i];
                restAfter.local[i] = boneLocal(bn, bn.rot, bn.scale, bn.trans, nullptr);
            }
            std::function<void(int, const Mat4&)> w = [&](int x, const Mat4& pw) {
                restAfter.world[size_t(x)] = pw * restAfter.local[size_t(x)];
                for (int k : after.bones[size_t(x)].children) w(k, restAfter.world[size_t(x)]);
            };
            for (size_t i = 0; i < after.bones.size(); ++i) if (after.bones[i].parent < 0) w(int(i), Mat4());
        }
        std::vector<char> inSub(nodes.size(), 0);
        std::function<void(int)> mark = [&](int x) { inSub[size_t(x)] = 1; for (int k : nodes[size_t(x)].kids) mark(k); };
        mark(c);
        // Envelope meshes below the bone are drawn relative to their skeleton frame (the nearest
        // SKELETON / SKELETON_ROOT ancestor). If that frame would change, the bone becomes a
        // skeleton root itself so the meshes keep a frame that moves with them.
        bool envBelow = false;
        for (auto& qq : allPobjs()) envBelow |= qq.ptype == 2 && inSub[size_t(qq.owner)] && triCount(qq.pobj) > 0;
        bool newRoot = envBelow && !(m.bones[size_t(c)].flags & (J_SKEL | J_SKELROOT));
        if (newRoot) {
            after.bones[size_t(c)].flags |= J_SKELROOT;
            int x = p;
            while (x >= 0 && !(m.bones[size_t(x)].flags & (J_SKEL | J_SKELROOT))) x = m.bones[size_t(x)].parent;
            bool varies = false;
            Pose ps;
            for (auto& A : m.anims) {
                for (int f = 0; f <= int(A.frameCount) && !varies; f += std::max(1, int(A.frameCount) / 8)) {
                    evaluatePose(m, &A, float(f), ps);
                    Mat4 rel = (x >= 0 ? ps.world[size_t(x)].inverse() : Mat4()) * ps.world[size_t(c)];
                    Mat4 rel0 = (x >= 0 ? rest.world[size_t(x)].inverse() : Mat4()) * rest.world[size_t(c)];
                    varies = matDiff(rel, rel0) > 1e-4f;
                }
            }
            res.warnings.push_back(nodes[c].name + " is now a skeleton root, so the skinned meshes below it keep their frame" +
                                   std::string(varies ? "; it moves relative to its old skeleton frame in some animations, so those meshes are approximated there" : ""));
        }
        for (auto& qq : allPobjs())
            if (qq.ptype == 2 && inSub[size_t(qq.owner)] && triCount(qq.pobj))
                applyEnvCorrections(qq.pobj, envCorrections(qq.pobj, qq.owner, qq.owner, -2, -2, after, rest, restAfter));
        // the bone keeps its world transform: new local = inverse(new parent) * old parent * local, baked
        leftFn = [p, q](const Pose& ps) { return ps.world[size_t(q)].inverse() * ps.world[size_t(p)]; };
        reparentChild(-1, c, rest);
        leftFn = nullptr;
        for (auto& [child, list] : shearAnims) {
            std::string l;
            for (int a : list) l += (l.empty() ? "" : ", ") + std::to_string(a);
            res.warnings.push_back(child + ": non-uniform scale between the old and new parent in animation(s) " + l + " is approximated");
        }
        if (newRoot) D.w32(nodes[c].off + 4, D.u32(nodes[c].off + 4) | J_SKELROOT);
        auto& sib = siblings(c);
        sib.erase(std::find(sib.begin(), sib.end(), c));
        nodes[size_t(q)].kids.push_back(c);
        nodes[size_t(c)].parent = q;
        freezeNames();
        relink();
        res.message = "moved " + m.bones[size_t(c)].name + " from " + m.bones[size_t(p)].name + " to " + m.bones[size_t(q)].name;
        res.newBoneName = m.bones[size_t(c)].name;
    }

    // ----------------------------------------------------- insert parent
    void insertParent(const BoneEdit& e) {
        int c = e.bone;
        int parent = nodes[c].parent, group = nodes[c].group;
        uint32_t j = D.alloc(0x40);
        writeSRT(j, e.scale, e.rot, e.trans);
        D.setPtr(j, D.allocString(e.name));
        int n = newNode(j, parent, group, e.name);
        auto& sib = siblings(c);
        *std::find(sib.begin(), sib.end(), c) = n;
        nodes[n].kids = {c};
        nodes[c].parent = n;
        Mat4 N = Mat4::translate(e.trans) * Mat4::rotateXYZ(e.rot) * Mat4::scale(e.scale);
        if (!isIdentity(N)) {  // the bone keeps its world transform: new local = N^-1 * local, animation baked
            fixedLeft = N.inverse();
            Pose rest;
            restPose(m, rest);
            reparentChild(-1, c, rest);
            for (auto& [child, list] : shearAnims) res.warnings.push_back(child + ": the new parent's non-uniform scale cannot be compensated exactly");
        }
        freezeNames();
        relink();
        res.message = "inserted " + e.name + " as the parent of " + m.bones[size_t(c)].name +
                      (parent >= 0 ? " (under " + m.bones[size_t(parent)].name + ")" : " (new root)");
        res.newBoneName = e.name;
    }

    // --------------------------------------------------------- duplicate
    int copyJoint(int src, int parent, const std::string& name, bool withChildren) {
        uint32_t j = D.allocCopy(nodes[src].off, 0x40);
        uint32_t fl = D.u32(j + 4);
        D.clearPtr(j + 0x10);  // no meshes / particles / spline
        D.clearPtr(j + 0x3C);  // no constraints
        D.w32(j + 4, fl & ~(J_PTCL | J_SPLINE | kDobjFlags));
        D.setPtr(j, D.allocString(name));
        int n = newNode(j, parent, nodes[src].group, name);
        for (auto& t : trees) {
            if (t.kind != 0 || t.nodeOf[src] == NIL) continue;
            uint32_t a = D.allocCopy(t.nodeOf[src], 0x14);
            D.clearPtr(a);
            D.clearPtr(a + 4);
            D.clearPtr(a + 0x0C);  // constraint animation
            t.nodeOf[n] = a;
        }
        if (withChildren) {
            std::vector<int> kids;
            for (int k : std::vector<int>(nodes[src].kids)) kids.push_back(copyJoint(k, n, nodes[k].name + "_copy", true));
            nodes[n].kids = kids;
        }
        return n;
    }

    void duplicate(const BoneEdit& e) {
        int b = e.bone;
        std::string name = e.name.empty() ? nodes[b].name + "_copy" : e.name;
        int n = copyJoint(b, nodes[b].parent, name, e.withChildren);
        auto& sib = siblings(b);
        sib.insert(std::find(sib.begin(), sib.end(), b) + 1, n);
        if (D.ptr(nodes[b].off + 0x10) != NIL && !(D.u32(nodes[b].off + 4) & (J_PTCL | J_SPLINE)))
            res.warnings.push_back("the copy has no meshes of its own (only the joint is duplicated)");
        freezeNames();
        relink();
        res.message = "duplicated " + m.bones[b].name + (e.withChildren ? " with its children" : "") + " as " + name;
        res.newBoneName = name;
    }

    // ------------------------------------------------------------ geometry
    std::vector<Attr> attrs(uint32_t descArr) const {
        std::vector<Attr> v;
        for (uint32_t a = descArr; a != NIL && v.size() < 32; a += 0x18) {
            Attr at;
            at.desc = a;
            at.name = D.u32(a);
            if (at.name == GX_NULL) break;
            at.type = D.u32(a + 4);
            at.compCnt = D.u32(a + 8);
            at.compType = D.u32(a + 0x0C);
            at.frac = D.u8(a + 0x10);
            at.stride = D.u16(a + 0x12);
            at.data = P(a + 0x14);
            v.push_back(at);
        }
        return v;
    }
    static int indexCount(const Attr& a) { return (a.name == GX_NRM || a.name == GX_NBT) && a.compCnt == 2 && a.type != 1 ? 3 : 1; }
    static int attrBytes(const Attr& a) {
        if (a.type == 1) {
            if (a.name <= 8) return 1;
            if (a.name == GX_CLR0 || a.name == GX_CLR1) return colorSize(a.compType);
            return numComps(a) * compSize(a.compType);
        }
        return (a.type == 2 ? 1 : a.type == 3 ? 2 : 0) * indexCount(a);
    }
    uint32_t readIndex(const Attr& a, uint32_t at, int r = 0) const {
        return a.type == 2 ? D.u8(at + uint32_t(r)) : a.type == 3 ? D.u16(at + uint32_t(r) * 2) : 0;
    }

    struct DL { uint32_t start, size; std::vector<Attr> at; std::vector<int> off; int rec = 0; std::vector<Prim> prims; };
    DL parseDL(uint32_t pobj) const {
        DL dl;
        dl.at = attrs(P(pobj + 8));
        for (auto& a : dl.at) { dl.off.push_back(dl.rec); dl.rec += attrBytes(a); }
        dl.start = P(pobj + 0x10);
        dl.size = uint32_t(D.u16(pobj + 0x0E)) * 32;
        if (dl.start == NIL) { dl.size = 0; return dl; }
        uint32_t o = dl.start, end = std::min<uint32_t>(dl.start + dl.size, uint32_t(D.data.size()));
        while (o + 3 <= end) {
            uint8_t op = D.u8(o);
            if (op == 0) break;
            uint16_t count = D.u16(o + 1);
            Prim p;
            p.op = op;
            p.start = o;
            o += 3;
            std::vector<uint32_t> c;
            for (int v = 0; v < count; ++v, o += uint32_t(dl.rec)) c.push_back(o);
            p.end = o;
            uint8_t prim = op & 0xF8;
            p.triangles = prim == 0x80 || prim == 0x90 || prim == 0x98 || prim == 0xA0;
            switch (prim) {
                case 0x80: for (size_t i = 0; i + 3 < c.size(); i += 4) { p.tris.push_back({{c[i], c[i + 1], c[i + 2]}}); p.tris.push_back({{c[i], c[i + 2], c[i + 3]}}); } break;
                case 0x90: for (size_t i = 0; i + 2 < c.size(); i += 3) p.tris.push_back({{c[i], c[i + 1], c[i + 2]}}); break;
                case 0x98: for (size_t i = 0; i + 2 < c.size(); ++i) p.tris.push_back(i & 1 ? Tri{{c[i + 1], c[i], c[i + 2]}} : Tri{{c[i], c[i + 1], c[i + 2]}}); break;
                case 0xA0: for (size_t i = 1; i + 1 < c.size(); ++i) p.tris.push_back({{c[0], c[i], c[i + 1]}}); break;
                default: break;
            }
            dl.prims.push_back(std::move(p));
        }
        return dl;
    }

    // Rewrites the display list keeping only triangles for which keep() is true.
    // Returns {kept, removed}.
    std::pair<size_t, size_t> filterDL(uint32_t pobj, const std::function<bool(const DL&, const Tri&)>& keep) {
        DL dl = parseDL(pobj);
        size_t kept = 0, removed = 0;
        for (auto& p : dl.prims)
            for (auto& t : p.tris) (keep(dl, t) ? kept : removed)++;
        if (!removed) return {kept, 0};
        Bytes out;
        for (auto& p : dl.prims) {
            if (!p.triangles) {  // lines / points: copied as they are
                out.insert(out.end(), D.data.begin() + p.start, D.data.begin() + p.end);
                continue;
            }
            std::vector<const Tri*> ks;
            for (auto& t : p.tris) if (keep(dl, t)) ks.push_back(&t);
            for (size_t i = 0; i < ks.size(); i += 21845) {
                size_t n = std::min<size_t>(21845, ks.size() - i);
                out.push_back(uint8_t(0x90 | (p.op & 7)));
                out.push_back(uint8_t((n * 3) >> 8));
                out.push_back(uint8_t(n * 3));
                for (size_t k = 0; k < n; ++k)
                    for (int c = 0; c < 3; ++c)
                        out.insert(out.end(), D.data.begin() + ks[i + k]->v[c], D.data.begin() + ks[i + k]->v[c] + dl.rec);
            }
        }
        size_t sz = std::max<size_t>(32, alignUp(out.size(), 32));
        out.resize(sz, 0);
        uint32_t at = D.alloc(sz, 32);
        std::memcpy(&D.data[at], out.data(), out.size());
        D.setPtr(pobj + 0x10, at);
        D.w16(pobj + 0x0E, uint16_t(sz / 32));
        return {kept, removed};
    }

    // Envelope index (PNMTXIDX / 3) of a vertex record.
    static int envIndex(const DL& dl, uint32_t rec, const DatFile& D) {
        for (size_t i = 0; i < dl.at.size(); ++i)
            if (dl.at[i].name == GX_PNMTXIDX && dl.at[i].type == 1) return D.u8(rec + uint32_t(dl.off[i])) / 3;
        return 0;
    }

    // Per envelope of an envelope POBJ: true if every non-zero weight is on `joint`.
    std::vector<char> envOnly(uint32_t pobj, uint32_t joint) const {
        std::vector<char> v;
        uint32_t list = P(pobj + 0x14);
        for (uint32_t e = 0; list != NIL && e < 64; ++e) {
            uint32_t ep = P(list + e * 4);
            if (ep == NIL) break;
            bool only = true, any = false;
            for (uint32_t k = 0; k < 16; ++k) {
                uint32_t j = P(ep + k * 8);
                if (j == NIL) break;
                float w = D.f32(ep + k * 8 + 4);
                if (std::fabs(w) < 1e-6f) continue;
                any = true;
                if (j != joint) only = false;
            }
            v.push_back(char(only && any));
        }
        return v;
    }

    float readComp(const Attr& a, uint32_t o) const {
        float sc = 1.f / float(1 << a.frac);
        switch (a.compType) {
            case 0: return D.u8(o) * sc;
            case 1: return int8_t(D.u8(o)) * sc;
            case 2: return D.u16(o) * sc;
            case 3: return int16_t(D.u16(o)) * sc;
            default: return D.f32(o);
        }
    }

    // New float copy of an indexed vector array, every vector transformed by fn.
    // nvec: vectors per element (3 for NBT). Returns the new data offset.
    uint32_t transformArray(const Attr& a, uint32_t count, int ncomp, int nvec, const std::function<Vec3(const Vec3&, int)>& fn) {
        int per = ncomp / nvec;
        uint32_t out = D.alloc(size_t(count) * nvec * 12, 32);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t src = a.data + i * uint32_t(a.stride);
            for (int v = 0; v < nvec; ++v) {
                Vec3 x;
                for (int c = 0; c < per; ++c) x[c] = readComp(a, src + uint32_t((v * per + c) * compSize(a.compType)));
                Vec3 y = fn(x, v);
                for (int c = 0; c < 3; ++c) D.wf(out + (i * uint32_t(nvec) + uint32_t(v)) * 12 + uint32_t(c) * 4, y[c]);
            }
        }
        return out;
    }

    // Copies a descriptor array (up to and including the terminator).
    uint32_t copyDescs(uint32_t descArr) {
        uint32_t n = 0;
        while (D.u32(descArr + n * 0x18) != GX_NULL && n < 32) ++n;
        return D.allocCopy(descArr, (n + 1) * 0x18);
    }

    void patchDesc(uint32_t d, uint32_t compCnt, uint32_t stride, uint32_t data) {
        D.w32(d + 8, compCnt);
        D.w32(d + 0x0C, 4);  // F32
        D.w8(d + 0x10, 0);
        D.w16(d + 0x12, uint16_t(stride));
        D.setPtr(d + 0x14, data);
    }

    static bool isIdentity(const Mat4& c) {
        Mat4 i;
        for (int k = 0; k < 16; ++k) if (std::fabs(c.m[k] - i.m[k]) > 1e-6f) return false;
        return true;
    }

    // Moves the POBJ's positions / normals by C (new = C * old).
    void transformPobj(uint32_t pobj, const Mat4& C) {
        if (isIdentity(C)) return;
        DL dl = parseDL(pobj);
        Mat4 N = C.inverse().transposed();
        auto pt = [&](const Vec3& v, int) { return C.point(v); };
        auto nv = [&](const Vec3& v, int k) { return normalize(k == 0 ? N.dir(v) : C.dir(v)); };
        uint32_t newDescs = NIL;
        for (size_t i = 0; i < dl.at.size(); ++i) {
            const Attr& a = dl.at[i];
            if (a.name != GX_POS && a.name != GX_NRM && a.name != GX_NBT) continue;
            if (a.type == 1) throw FormatError("a mesh with direct (non-indexed) positions or normals cannot be moved to another joint");
            if (a.data == NIL) continue;
            uint32_t maxIdx = 0;
            bool any = false;
            for (auto& p : dl.prims) {
                for (uint32_t v = p.start + 3; v + uint32_t(dl.rec) <= p.end; v += uint32_t(dl.rec))
                    for (int r = 0; r < indexCount(a); ++r) { maxIdx = std::max(maxIdx, readIndex(a, v + uint32_t(dl.off[i]), r)); any = true; }
            }
            if (!any) continue;
            if (newDescs == NIL) newDescs = copyDescs(P(pobj + 8));
            uint32_t d = newDescs + uint32_t(i) * 0x18;
            if (a.name == GX_POS) {
                uint32_t data = transformArray(a, maxIdx + 1, numComps(a), 1, pt);
                patchDesc(d, 1, 12, data);
            } else if (indexCount(a) == 3 || (a.name == GX_NRM && a.compCnt == 0)) {
                uint32_t data = transformArray(a, maxIdx + 1, 3, 1, nv);
                patchDesc(d, a.compCnt, 12, data);
            } else {  // NBT: normal, binormal, tangent
                uint32_t data = transformArray(a, maxIdx + 1, 9, 3, nv);
                patchDesc(d, a.compCnt, 36, data);
            }
        }
        if (newDescs != NIL) D.setPtr(pobj + 8, newDescs);
        // morph targets (shape set) live in the same space
        uint16_t pflags = D.u16(pobj + 0x0C);
        uint32_t ss = ((pflags >> 12) & 3) == 1 ? P(pobj + 0x14) : NIL;
        if (ss == NIL) return;
        int shapes = D.u16(ss + 2);
        for (int part = 0; part < 2; ++part) {
            uint32_t descAt = ss + (part == 0 ? 8 : 0x14), listAt = ss + (part == 0 ? 0x0C : 0x18);
            uint32_t nIdx = D.u32(ss + (part == 0 ? 4 : 0x10));
            uint32_t descArr = P(descAt), list = P(listAt);
            if (descArr == NIL || list == NIL) continue;
            auto sa = attrs(descArr);
            if (sa.empty() || sa[0].data == NIL) continue;
            uint32_t maxIdx = 0;
            for (int s = 0; s < shapes; ++s) {
                uint32_t ia = P(list + uint32_t(s) * 4);
                for (uint32_t k = 0; ia != NIL && k < nIdx; ++k) maxIdx = std::max<uint32_t>(maxIdx, D.u16(ia + k * 2));
            }
            uint32_t nd = copyDescs(descArr);
            if (part == 0) patchDesc(nd, 1, 12, transformArray(sa[0], maxIdx + 1, numComps(sa[0]), 1, pt));
            else patchDesc(nd, 0, 12, transformArray(sa[0], maxIdx + 1, 3, 1, nv));
            D.setPtr(descAt, nd);
        }
    }

    // Envelopes of an envelope POBJ as (model bone, weight) lists.
    std::vector<std::vector<std::pair<int, float>>> envelopes(uint32_t pobj) const {
        std::vector<std::vector<std::pair<int, float>>> v;
        uint32_t list = P(pobj + 0x14);
        for (uint32_t e = 0; list != NIL && e < 64; ++e) {
            uint32_t ep = P(list + e * 4);
            if (ep == NIL) break;
            std::vector<std::pair<int, float>> w;
            for (uint32_t k = 0; k < 16; ++k) {
                uint32_t j = P(ep + k * 8);
                if (j == NIL) break;
                auto it = boneAt.find(j);
                w.push_back({it != boneAt.end() ? it->second : -1, D.f32(ep + k * 8 + 4)});
            }
            v.push_back(w);
        }
        return v;
    }

    // Per envelope of an envelope POBJ: the matrix C with new vertex = C * old
    // that keeps it in place at the rest pose after the edit. `after` is the
    // skeleton as it will be (bones only), `ownerNew` the POBJ's new owner and
    // `gone` -> `repl` the joint replacement in the envelopes. Skin matrices of
    // weighted envelopes are left to the bind pose (the replacement joint takes
    // over exactly there); what is corrected is the part sysdolphin applies
    // around them: the owner's pre-matrix, and single-joint envelopes of
    // skeleton-root owners, which use the joint matrix alone.
    std::vector<Mat4> envCorrections(uint32_t pobj, int ownerOld, int ownerNew, int gone, int repl, const Model& after,
                                     const Pose& rest, const Pose& restAfter) const {
        const Mesh* me = meshOf(pobj);
        if (!me) throw FormatError("envelope mesh not found in the parsed model");
        bool oldRight = !(m.bones[size_t(ownerOld)].flags & J_SKELROOT), newRight = !(after.bones[size_t(ownerNew)].flags & J_SKELROOT);
        Mesh a = *me, bm = *me;
        a.preBone = ownerOld;
        bm.preBone = ownerNew;
        Mat4 preOld = oldRight ? meshPreMatrix(m, a, rest) : Mat4(), preNew = newRight ? meshPreMatrix(after, bm, restAfter) : Mat4();
        auto inv = [&](int j) { return j >= 0 && m.bones[size_t(j)].hasInvBind ? m.bones[size_t(j)].invBind : Mat4(); };
        auto world = [&](int j) { return j >= 0 ? rest.world[size_t(j)] : Mat4(); };
        std::vector<Mat4> out;
        for (auto& w : envelopes(pobj)) {
            if (w.empty()) { out.push_back(Mat4()); continue; }
            bool single = w[0].second >= 1.f - 1e-6f;
            Mat4 Q = Mat4::zero();
            if (single) Q = world(w[0].first) * inv(w[0].first);
            else for (auto& [j, wt] : w) Q = Q + world(j) * inv(j) * wt;
            int j0n = w[0].first == gone ? repl : w[0].first;
            Mat4 Wold = oldRight ? Q * preOld : single ? world(w[0].first) : Q;
            Mat4 Wnew = newRight ? Q * preNew : single ? (j0n >= 0 ? restAfter.world[size_t(j0n)] : Mat4()) : Q;
            out.push_back(Wnew.inverse() * Wold);
        }
        if (out.empty()) out.push_back(Mat4());
        return out;
    }

    // Applies per-envelope corrections: uniform ones rewrite the arrays in place,
    // differing ones give every (index, envelope) pair its own vertex.
    void applyEnvCorrections(uint32_t pobj, const std::vector<Mat4>& Ce) {
        bool uniform = true;
        for (auto& c : Ce) if (matDiff(c, Ce[0]) > 1e-6f) uniform = false;
        if (uniform) { transformPobj(pobj, Ce[0]); return; }
        DL dl = parseDL(pobj);
        if (dl.prims.empty()) return;
        std::vector<int> geo;
        for (size_t i = 0; i < dl.at.size(); ++i) {
            const Attr& a = dl.at[i];
            if (a.name == GX_POS || a.name == GX_NRM || a.name == GX_NBT) {
                if (a.type == 1) throw FormatError("a mesh with direct (non-indexed) positions or normals cannot be moved to another joint");
                if (a.data != NIL) geo.push_back(int(i));
            }
        }
        // new index per (attribute, old index, envelope)
        std::vector<std::map<std::pair<uint32_t, int>, uint32_t>> remap(dl.at.size());
        std::vector<std::vector<std::pair<uint32_t, int>>> order(dl.at.size());
        for (auto& pr : dl.prims)
            for (uint32_t v = pr.start + 3; v + uint32_t(dl.rec) <= pr.end; v += uint32_t(dl.rec)) {
                int e = std::min<int>(envIndex(dl, v, D), int(Ce.size()) - 1);
                for (int gi : geo)
                    for (int r = 0; r < indexCount(dl.at[size_t(gi)]); ++r) {
                        auto key = std::make_pair(readIndex(dl.at[size_t(gi)], v + uint32_t(dl.off[size_t(gi)]), r), e);
                        if (remap[size_t(gi)].emplace(key, uint32_t(order[size_t(gi)].size())).second) order[size_t(gi)].push_back(key);
                    }
            }
        uint32_t descs = copyDescs(P(pobj + 8));
        for (int gi : geo) {
            const Attr& a = dl.at[size_t(gi)];
            auto& ord = order[size_t(gi)];
            if (ord.size() > 0xFFFF) throw FormatError("too many vertices to re-index");
            bool nbt = a.name == GX_NBT || (a.name == GX_NRM && a.compCnt == 1);
            int nvec = nbt && indexCount(a) == 1 ? 3 : 1;
            int ncomp = a.name == GX_POS ? numComps(a) : 3 * nvec;
            int per = ncomp / nvec;
            uint32_t out = D.alloc(ord.size() * size_t(nvec) * 12, 32);
            for (size_t k = 0; k < ord.size(); ++k) {
                const Mat4& C = Ce[size_t(ord[k].second)];
                Mat4 N = C.inverse().transposed();
                uint32_t src = a.data + ord[k].first * uint32_t(a.stride);
                for (int vv = 0; vv < nvec; ++vv) {
                    Vec3 x;
                    for (int c = 0; c < per; ++c) x[c] = readComp(a, src + uint32_t((vv * per + c) * compSize(a.compType)));
                    Vec3 y = a.name == GX_POS ? C.point(x) : normalize(vv == 0 ? N.dir(x) : C.dir(x));
                    for (int c = 0; c < 3; ++c) D.wf(out + uint32_t((k * size_t(nvec) + size_t(vv)) * 12 + size_t(c) * 4), y[c]);
                }
            }
            uint32_t d = descs + uint32_t(gi) * 0x18;
            D.w32(d + 4, 3);  // 16-bit index
            patchDesc(d, a.name == GX_POS ? 1 : a.compCnt, uint32_t(nvec) * 12, out);
        }
        // re-encode the display list with the new indices
        Bytes outDL;
        for (auto& pr : dl.prims) {
            outDL.insert(outDL.end(), D.data.begin() + pr.start, D.data.begin() + pr.start + 3);
            for (uint32_t v = pr.start + 3; v + uint32_t(dl.rec) <= pr.end; v += uint32_t(dl.rec)) {
                int e = std::min<int>(envIndex(dl, v, D), int(Ce.size()) - 1);
                for (size_t i = 0; i < dl.at.size(); ++i) {
                    uint32_t at = v + uint32_t(dl.off[i]);
                    if (std::find(geo.begin(), geo.end(), int(i)) == geo.end()) {
                        outDL.insert(outDL.end(), D.data.begin() + at, D.data.begin() + at + uint32_t(attrBytes(dl.at[i])));
                        continue;
                    }
                    for (int r = 0; r < indexCount(dl.at[i]); ++r) {
                        uint32_t ni = remap[i][{readIndex(dl.at[i], at, r), e}];
                        outDL.push_back(uint8_t(ni >> 8));
                        outDL.push_back(uint8_t(ni));
                    }
                }
            }
        }
        size_t sz = std::max<size_t>(32, alignUp(outDL.size(), 32));
        if (sz / 32 > 0xFFFF) throw FormatError("display list too large after re-indexing");
        outDL.resize(sz, 0);
        uint32_t at = D.alloc(sz, 32);
        std::memcpy(&D.data[at], outDL.data(), outDL.size());
        D.setPtr(pobj + 0x10, at);
        D.w16(pobj + 0x0E, uint16_t(sz / 32));
        D.setPtr(pobj + 8, descs);
    }

    static float matDiff(const Mat4& a, const Mat4& b) {
        float d = 0;
        for (int i = 0; i < 16; ++i) d = std::max(d, std::fabs(a.m[i] - b.m[i]));
        return d;
    }

    const Mesh* meshOf(uint32_t pobj) const {
        for (auto& me : m.meshes) if (me.srcOffset == base + pobj) return &me;
        return nullptr;
    }

    // ------------------------------------------------------------ animation
    // HSD FOBJ with float values and linear keys (collinear keys dropped).
    uint32_t encodeFobj(int type, const std::vector<float>& v) {
        std::vector<size_t> keep{0};
        size_t a = 0;
        for (size_t i = 1; i + 1 < v.size(); ++i) {
            bool line = true;
            for (size_t j = a + 1; j <= i && line; ++j) {
                float t = float(j - a) / float(i + 1 - a);
                if (std::fabs(v[a] + (v[i + 1] - v[a]) * t - v[j]) > 1e-5f * std::max(1.f, std::fabs(v[j]))) line = false;
            }
            if (!line) { keep.push_back(i); a = i; }
        }
        if (v.size() > 1) keep.push_back(v.size() - 1);
        Bytes data = packed(uint32_t((keep.size() - 1) << 4 | 2));  // LIN keys
        for (size_t k = 0; k < keep.size(); ++k) {
            uint32_t bits;
            std::memcpy(&bits, &v[keep[k]], 4);
            for (int s = 0; s < 4; ++s) data.push_back(uint8_t(bits >> (8 * s)));
            Bytes t = packed(k + 1 < keep.size() ? uint32_t(keep[k + 1] - keep[k]) : 1);
            data.insert(data.end(), t.begin(), t.end());
        }
        uint32_t buf = D.alloc(data.size(), 4);
        std::memcpy(&D.data[buf], data.data(), data.size());
        uint32_t f = D.alloc(0x14);
        D.w32(f + 4, uint32_t(data.size()));
        D.wf(f + 8, 0);
        D.w8(f + 0x0C, uint8_t(type));
        D.w8(f + 0x0D, 0);  // float values
        D.w8(f + 0x0E, 0);
        D.setPtr(f + 0x10, buf);
        return f;
    }

    static bool isSrtTrack(int t) { return (t >= 1 && t <= 3) || (t >= 5 && t <= 10); }

    // New rest pose and baked animation of `c` once its parent `b` is gone:
    // local(c) = local(b) * local(c), sampled on every frame.
    // b < 0: the child is moved under a new joint whose local matrix is the
    // inverse of `fixedLeft` (insert parent), i.e. new local = fixedLeft * local
    Mat4 fixedLeft;
    std::function<Mat4(const Pose&)> leftFn;  // move: per-pose left matrix (bake every animation)
    Mat4 leftOf(const Pose& p, int b) const { return leftFn ? leftFn(p) : b >= 0 ? p.local[size_t(b)] : fixedLeft; }

    void reparentChild(int b, int c, const Pose& rest) {
        Mat4 M = leftOf(rest, b) * rest.local[c];
        Vec3 s0, r0, t0;
        decomposeEuler(M, s0, r0, t0);
        uint32_t cj = nodes[c].off;
        writeSRT(cj, s0, r0, t0);
        if (D.u32(cj + 4) & J_QUAT) D.w32(cj + 4, D.u32(cj + 4) & ~J_QUAT);
        {
            Mat4 back = Mat4::translate(t0) * Mat4::rotateXYZ(r0) * Mat4::scale(s0);
            float err = 0;
            for (int k = 0; k < 12; ++k) err = std::max(err, std::fabs(back.m[k] - M.m[k]));
            if (err > 1e-4f * (1.f + length(t0)))
                res.warnings.push_back(nodes[c].name + ": the combined transform has shear, its rest pose is approximated");
        }
        for (auto& t : trees) {
            if (t.kind != 0) continue;
            uint32_t nb = b >= 0 ? t.nodeOf[b] : NIL, nc = t.nodeOf[c];
            uint32_t aB = nb != NIL ? P(nb + 8) : NIL, aC = nc != NIL ? P(nc + 8) : NIL;
            if (aB == NIL && aC == NIL && !leftFn) continue;
            if (size_t(t.index) >= m.anims.size()) continue;
            const Animation& A = m.anims[size_t(t.index)];
            int frames = std::max(1, int(std::ceil(A.frameCount - 1e-3f)));
            std::vector<std::vector<float>> ch(9);
            Pose p;
            Vec3 prev = r0;
            float shear = 0;
            for (int f = 0; f <= frames; ++f) {
                evaluatePose(m, &A, float(f), p);
                Vec3 s, r, tr;
                Mat4 Mf = leftOf(p, b) * p.local[c];
                decomposeEuler(Mf, s, r, tr);
                Mat4 back = Mat4::translate(tr) * Mat4::rotateXYZ(r) * Mat4::scale(s);
                for (int k = 0; k < 12; ++k) shear = std::max(shear, std::fabs(back.m[k] - Mf.m[k]) / (1.f + length(tr)));
                for (int k = 0; k < 3; ++k) {
                    while (r[k] - prev[k] > kPi) r[k] -= 2 * kPi;
                    while (r[k] - prev[k] < -kPi) r[k] += 2 * kPi;
                }
                prev = r;
                for (int k = 0; k < 3; ++k) { ch[k].push_back(r[k]); ch[3 + k].push_back(tr[k]); ch[6 + k].push_back(s[k]); }
            }
            if (shear > 1e-4f) shearAnims[nodes[c].name].push_back(t.index);
            static const int types[9] = {1, 2, 3, 5, 6, 7, 8, 9, 10};
            const float restv[9] = {r0.x, r0.y, r0.z, t0.x, t0.y, t0.z, s0.x, s0.y, s0.z};
            std::vector<uint32_t> fobjs;
            for (int k = 0; k < 9; ++k) {
                bool moves = false;
                for (float v : ch[k]) if (std::fabs(v - restv[k]) > 1e-5f * std::max(1.f, std::fabs(restv[k]))) moves = true;
                if (moves) fobjs.push_back(encodeFobj(types[k], ch[k]));
            }
            if (aC != NIL)  // keep the child's own non-transform tracks (visibility ...)
                for (uint32_t f = P(aC + 8), g = 0; f != NIL && g < 64; f = P(f), ++g)
                    if (!isSrtTrack(D.u8(f + 0x0C))) fobjs.push_back(D.allocCopy(f, 0x14));
            if (aB != NIL)
                for (uint32_t f = P(aB + 8), g = 0; f != NIL && g < 64; f = P(f), ++g)
                    if (!isSrtTrack(D.u8(f + 0x0C)))
                        res.warnings.push_back("a non-transform track (type " + std::to_string(D.u8(f + 0x0C)) + ") of the removed bone in animation " + std::to_string(t.index) + " was dropped");
            if (fobjs.empty() && nc == NIL) continue;
            uint32_t node = nc != NIL ? nc : (t.nodeOf[c] = D.alloc(0x14));
            if (fobjs.empty()) { D.clearPtr(node + 8); continue; }
            uint32_t na;
            if (aC != NIL || aB != NIL) na = D.allocCopy(aC != NIL ? aC : aB, 0x10);
            else {  // the bone had no animation here: copy the flags of another joint's AOBJ in the same animation
                na = D.alloc(0x10);
                for (size_t k = 0; k < nodes.size(); ++k)
                    if (t.nodeOf[k] != NIL && P(t.nodeOf[k] + 8) != NIL) { D.w32(na, D.u32(P(t.nodeOf[k] + 8))); break; }
                D.wf(na + 4, A.frameCount);
            }
            float end = std::max(aB != NIL ? D.f32(aB + 4) : 0.f, aC != NIL ? D.f32(aC + 4) : 0.f);
            D.wf(na + 4, end);
            D.setPtr(na + 8, fobjs[0]);
            for (size_t i = 0; i < fobjs.size(); ++i) D.setPtr(fobjs[i], i + 1 < fobjs.size() ? fobjs[i + 1] : NIL);
            D.setPtr(node + 8, na);
        }
    }

    // Appends the per-DOBJ list of `from` behind the one of `to` in every
    // material / shape animation tree (padded to `to`'s DOBJ count).
    void moveDobjAnims(int from, int to, int toDobjs) {
        for (auto& t : trees) {
            if (t.kind == 0) continue;
            uint32_t nf = t.nodeOf[from];
            uint32_t lf = nf != NIL ? P(nf + 8) : NIL;
            if (lf == NIL) continue;
            size_t esz = t.kind == 1 ? 0x10 : 0x08;
            if (t.nodeOf[to] == NIL) t.nodeOf[to] = D.alloc(0x0C);
            uint32_t nt = t.nodeOf[to];
            uint32_t at = nt + 8;  // pointer word to patch
            int count = 0;
            for (uint32_t e = P(at); e != NIL && count < 256; e = P(e), ++count) at = e;
            for (; count < toDobjs; ++count) {
                uint32_t pad = D.alloc(esz);
                D.setPtr(at, pad);
                at = pad;
            }
            D.setPtr(at, lf);
        }
    }

    // --------------------------------------------------------------- remove
    struct PobjRef { int owner; uint32_t pobj; int ptype; uint32_t ref; };
    std::vector<PobjRef> allPobjs() const {
        std::vector<PobjRef> v;
        for (size_t i = 0; i < m.bones.size(); ++i) {
            uint32_t j = nodes[i].off;
            if (D.u32(j + 4) & (J_PTCL | J_SPLINE)) continue;
            for (uint32_t d = P(j + 0x10), g = 0; d != NIL && g < 256; d = P(d + 4), ++g)
                for (uint32_t po = P(d + 0x0C), h = 0; po != NIL && h < 256; po = P(po + 4), ++h)
                    v.push_back({int(i), po, (D.u16(po + 0x0C) >> 12) & 3, P(po + 0x14)});
        }
        return v;
    }
    size_t triCount(uint32_t pobj) const {
        size_t n = 0;
        for (auto& pr : parseDL(pobj).prims) n += pr.tris.size();
        return n;
    }

    void remove(int b, RemoveMode mode) {
        JNode& B = nodes[b];
        if (B.parent < 0) throw FormatError("the root joint cannot be removed");
        int p = B.parent;
        uint32_t jb = B.off, jp = nodes[p].off;
        uint32_t fb = D.u32(jb + 4), fp = D.u32(jp + 4);
        Pose rest;
        restPose(m, rest);
        const Mat4 LB = rest.local[b];
        bool del = mode == RemoveMode::DeleteParts;

        std::vector<uint32_t> dobjs;
        if (!(fb & (J_PTCL | J_SPLINE)))
            for (uint32_t d = P(jb + 0x10); d != NIL && dobjs.size() < 256; d = P(d + 4)) dobjs.push_back(d);
        else if (P(jb + 0x10) != NIL)
            res.warnings.push_back(std::string("the bone's ") + (fb & J_PTCL ? "particle" : "spline") + " data was dropped");
        if (!dobjs.empty() && (fp & (J_PTCL | J_SPLINE)))
            throw FormatError("the parent joint holds particle / spline data and cannot take over meshes");
        auto pobjs = allPobjs();

        // --- 1. delete the parts that belong to the joint alone
        size_t removedTris = 0;
        auto dropAll = [&](uint32_t po) { removedTris += filterDL(po, [](const DL&, const Tri&) { return false; }).second; };
        if (del)
            for (auto& q : pobjs) {
                bool rigidB = (q.ptype == 0 && (q.ref == jb || (q.ref == NIL && q.owner == b))) || (q.ptype == 1 && q.owner == b);
                if (rigidB) { dropAll(q.pobj); continue; }
                if (q.ptype != 2) continue;
                auto only = envOnly(q.pobj, jb);
                if (std::find(only.begin(), only.end(), 1) == only.end()) continue;
                removedTris += filterDL(q.pobj, [&](const DL& dl, const Tri& t) {
                    for (uint32_t v : t.v) { int e = envIndex(dl, v, D); if (e >= int(only.size()) || !only[size_t(e)]) return true; }
                    return false;
                }).second;
            }
        size_t keptOwn = 0;
        for (auto& q : pobjs) if (q.owner == b) keptOwn += triCount(q.pobj);
        if (keptOwn && (fb & J_HIDDEN) && !(fp & J_HIDDEN))
            throw FormatError(B.name + " is hidden and draws its own meshes; moving them to " + nodes[p].name +
                              " would make them visible. Remove it with \"delete its parts\" or unhide it first");

        // --- 2. the skeleton after the edit (bones only)
        std::set<uint32_t> linkWords;
        for (auto& n : nodes) { linkWords.insert(n.off + 8); linkWords.insert(n.off + 0x0C); }
        int refs = 0;
        for (uint32_t r : D.relocs) if (!linkWords.count(r) && D.u32(r) == jb) ++refs;
        Model after;
        after.bones = m.bones;
        uint32_t newPFlags = fp;
        if (!dobjs.empty()) newPFlags |= fb & kDobjFlags;
        after.bones[size_t(p)].flags = newPFlags;
        // a removed skeleton root hands the role to its children, so meshes below keep a skeleton frame
        std::vector<int> newRoots;
        if (fb & J_SKELROOT)
            for (int c : B.kids)
                if (!(m.bones[size_t(c)].flags & (J_SKEL | J_SKELROOT))) { newRoots.push_back(c); after.bones[size_t(c)].flags |= J_SKELROOT; }
        if (!newRoots.empty()) {
            bool animated = false;
            for (auto& a : m.anims)
                for (auto& t : a.bones)
                    if (std::find(newRoots.begin(), newRoots.end(), t.bone) != newRoots.end() && !t.curves.empty()) animated = true;
            if (animated) res.warnings.push_back("a joint that became a skeleton root is animated; skinned meshes below it may move slightly differently");
        }
        bool newInv = refs && m.bones[size_t(b)].hasInvBind && !m.bones[size_t(p)].hasInvBind;
        Mat4 pInv = LB * m.bones[size_t(b)].invBind;
        if (newInv) { after.bones[size_t(p)].hasInvBind = true; after.bones[size_t(p)].invBind = pInv; }
        auto& pk = after.bones[size_t(p)].children;
        auto pit = std::find(pk.begin(), pk.end(), b);
        pit = pk.erase(pit);
        pk.insert(pit, B.kids.begin(), B.kids.end());
        for (int c : B.kids) {
            Bone& cb = after.bones[size_t(c)];
            cb.parent = p;
            decomposeEuler(LB * rest.local[size_t(c)], cb.scale, cb.rot, cb.trans);
            cb.useQuat = false;
        }
        after.bones[size_t(b)].parent = -1;
        after.bones[size_t(b)].children.clear();
        Pose restAfter;
        restPose(after, restAfter);

        // --- 3. keep every mesh in place
        for (auto& q : pobjs) {
            if (!triCount(q.pobj)) continue;
            int ownerNew = q.owner == b ? p : q.owner;
            if (q.ptype == 2) {
                bool affected = q.owner == b || (after.bones[size_t(ownerNew)].flags & J_SKELROOT) != (m.bones[size_t(q.owner)].flags & J_SKELROOT);
                for (int x = q.owner; x >= 0 && !affected; x = m.bones[size_t(x)].parent) affected = x == b || x == p;
                if (!affected) {
                    for (auto& w : envelopes(q.pobj)) if (!w.empty() && w[0].first == b) affected = true;
                }
                if (affected) applyEnvCorrections(q.pobj, envCorrections(q.pobj, q.owner, ownerNew, b, p, after, rest, restAfter));
            } else if (q.owner == b && !(q.ptype == 0 && q.ref != NIL)) {
                transformPobj(q.pobj, LB);  // was drawn with the joint's matrix, now with the parent's
            } else if (q.ptype == 0 && q.ref == jb) {
                // rigid mesh bound to the joint itself: the parent takes over at the bind pose
            }
        }

        // --- 4. child joints: same world transform under the parent, animation baked
        for (int c : B.kids) reparentChild(b, c, rest);
        for (auto& [child, list] : shearAnims) {
            std::string l;
            for (int a : list) l += (l.empty() ? "" : ", ") + std::to_string(a);
            res.warnings.push_back(child + ": the removed bone scales non-uniformly in animation(s) " + l +
                                   "; that shear cannot be stored in a joint, so the child's motion there is approximated");
        }

        // --- 5. the parent takes over the joint's meshes and references
        if (!dobjs.empty()) {
            int pDobjs = 0;
            uint32_t at = jp + 0x10;
            for (uint32_t d = P(at); d != NIL && pDobjs < 256; d = P(d + 4), ++pDobjs) at = d + 4;
            D.setPtr(at, dobjs[0]);
            moveDobjAnims(b, p, pDobjs);
        }
        D.w32(jp + 4, newPFlags);
        for (int c : newRoots) {
            D.w32(nodes[c].off + 4, D.u32(nodes[c].off + 4) | J_SKELROOT);
            res.warnings.push_back(nodes[c].name + " is now a skeleton root");
        }
        int redirected = 0;
        for (uint32_t r : D.relocs)
            if (!linkWords.count(r) && D.u32(r) == jb) { D.w32(r, jp); ++redirected; }
        if (newInv) {
            uint32_t mt = D.alloc(0x30);
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c) D.wf(mt + uint32_t(r * 4 + c) * 4, pInv.at(r, c));
            D.setPtr(jp + 0x38, mt);
        }

        // --- 6. splice the joint out of the tree
        auto& sib = nodes[p].kids;
        auto it = std::find(sib.begin(), sib.end(), b);
        std::vector<int> kids = B.kids;
        for (int c : kids) nodes[c].parent = p;
        it = sib.erase(it);
        sib.insert(it, kids.begin(), kids.end());
        nodes[b].kids.clear();
        for (auto& t : trees) t.nodeOf[b] = NIL;

        freezeNames();
        relink();
        res.message = "removed " + m.bones[size_t(b)].name + ": " + std::to_string(kids.size()) + " child bone(s) and " +
                      (dobjs.empty() ? std::string("no meshes") : std::to_string(dobjs.size()) + " mesh group(s)") +
                      " moved to " + m.bones[size_t(p)].name;
        if (redirected) res.message += ", " + std::to_string(redirected) + " skin weight reference(s) moved to the parent";
        if (del) res.message += ", " + std::to_string(removedTris) + " triangle(s) deleted";
        res.newBoneName = nodes[p].name;  // select the parent afterwards
    }
};

}  // namespace

BoneEditResult hsdBoneEdit(Bytes& dat, size_t dataBase, const Model& model, const BoneEdit& edit) {
    HsdEditor ed(dat, dataBase, model);
    return ed.run(edit);
}

}  // namespace fv
