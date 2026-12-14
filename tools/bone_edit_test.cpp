// Regression test for skeleton editing (rename / add / duplicate / remove).
// Every edit is applied through Document::editBones, saved as .fsys, read
// back from disk and compared with the original model:
//   * bones are matched by name; world matrices are compared at rest and on
//     sampled frames of every animation,
//   * skinned triangles are compared as sets (meshes may be reordered).
//
// usage: bone_edit_test <file.fsys> <workdir> [--entry N] OP BONE [ARG]
//   OP: rename | add | dup | duptree | remove | removedel
// build: g++ -std=c++17 -O1 -Isrc tools/bone_edit_test.cpp -Lbuild-cli -lfsyscore -o /tmp/bone_edit_test
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>

#include "scene/document.h"

using namespace fv;

struct Tri { float v[9]; };

static std::vector<Tri> triangles(const Model& m, const Animation* a, float f, std::vector<std::string>* owner = nullptr) {
    Pose p;
    evaluatePose(m, a, f, p);
    p.morph.assign(m.meshes.size(), 0.f);
    std::vector<Tri> out;
    std::vector<Vec3> pos, nrm;
    for (const Mesh& me : m.meshes) {
        skinMesh(m, me, p, pos, nrm);
        for (size_t i = 0; i + 2 < me.indices.size(); i += 3) {
            Tri t;
            for (int c = 0; c < 3; ++c)
                for (int k = 0; k < 3; ++k) t.v[c * 3 + k] = pos[me.indices[i + size_t(c)]][k];
            out.push_back(t);
            if (owner) {
                std::string inf;
                for (int c = 0; c < 3; ++c) {
                    const Vertex& v = me.verts[me.indices[i + size_t(c)]];
                    for (int k = 0; k < v.nInf; ++k) if (v.weight[k] > 1e-5f) inf += m.bones[size_t(v.bone[k])].name + ",";
                }
                inf += "|owner=" + (me.ownerBone >= 0 ? m.bones[size_t(me.ownerBone)].name : std::string("-"));
                owner->push_back(inf);
            }
        }
    }
    return out;
}

static float triDist(const Tri& a, const Tri& b) {
    float best = 1e30f;
    for (int r = 0; r < 3; ++r) {  // same triangle, any starting corner
        float d = 0;
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k) d = std::max(d, std::fabs(a.v[c * 3 + k] - b.v[((c + r) % 3) * 3 + k]));
        best = std::min(best, d);
    }
    return best;
}

// how many of `a` have a partner in `b` within tol (each partner used once)
static size_t matched(const std::vector<Tri>& a, const std::vector<Tri>& b, float tol, float& worst) {
    const float cell = 0.5f;
    auto key = [&](const Tri& t, int dx, int dy, int dz) {
        long x = std::lround(std::floor((t.v[0] + t.v[3] + t.v[6]) / 3 / cell)) + dx;
        long y = std::lround(std::floor((t.v[1] + t.v[4] + t.v[7]) / 3 / cell)) + dy;
        long z = std::lround(std::floor((t.v[2] + t.v[5] + t.v[8]) / 3 / cell)) + dz;
        return (x * 73856093) ^ (y * 19349663) ^ (z * 83492791);
    };
    std::unordered_multimap<long, size_t> grid;
    for (size_t i = 0; i < b.size(); ++i) grid.insert({key(b[i], 0, 0, 0), i});
    std::vector<char> used(b.size(), 0);
    size_t n = 0;
    worst = 0;
    for (const Tri& t : a) {
        float bd = 1e30f;
        size_t bi = SIZE_MAX;
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dz = -1; dz <= 1; ++dz) {
                    auto r = grid.equal_range(key(t, dx, dy, dz));
                    for (auto it = r.first; it != r.second; ++it) {
                        if (used[it->second]) continue;
                        float d = triDist(t, b[it->second]);
                        if (d < bd) { bd = d; bi = it->second; }
                    }
                }
        if (bi != SIZE_MAX && bd <= tol) { used[bi] = 1; ++n; worst = std::max(worst, bd); }
    }
    return n;
}

static std::map<std::string, Mat4> worlds(const Model& m, const Animation* a, float f) {
    Pose p;
    evaluatePose(m, a, f, p);
    std::map<std::string, Mat4> w;
    for (size_t i = 0; i < m.bones.size(); ++i) w[m.bones[i].name] = p.world[i];
    return w;
}

static float matDiff(const Mat4& a, const Mat4& b) {
    float d = 0;
    for (int i = 0; i < 16; ++i) d = std::max(d, std::fabs(a.m[i] - b.m[i]));
    return d;
}

int main(int argc, char** argv) {
    if (argc < 5) { std::fprintf(stderr, "usage: %s file workdir OP BONE [ARG] [--entry N]\n", argv[0]); return 1; }
    std::string file = argv[1], work = argv[2];
    int entry = -1;
    std::vector<std::string> args;
    for (int i = 3; i < argc; ++i) {
        if (std::string(argv[i]) == "--entry" && i + 1 < argc) { entry = std::atoi(argv[++i]); continue; }
        args.push_back(argv[i]);
    }
    auto doc = Document::open(file);
    if (entry < 0) for (size_t i = 0; i < doc->models.size(); ++i) if (doc->models[i].model) { entry = int(i); break; }
    const Model orig = *doc->models[size_t(entry)].model;  // copy before editing
    std::string op = args[0];
    int bone = findBone(orig, args[1]);
    if (bone < 0) { std::fprintf(stderr, "no bone %s\n", args[1].c_str()); return 1; }
    BoneEdit be;
    be.bone = bone;
    std::string bname = orig.bones[size_t(bone)].name;
    if (op == "rename") { be.op = BoneEdit::Op::Rename; be.name = args.size() > 2 ? args[2] : "renamed_bone"; }
    else if (op == "add") { be.op = BoneEdit::Op::Add; be.name = args.size() > 2 ? args[2] : "added_bone"; be.trans = {1, 2, 3}; be.rot = {0.3f, -0.2f, 0.1f}; be.scale = {1, 1.5f, 1}; }
    else if (op == "dup" || op == "duptree") { be.op = BoneEdit::Op::Duplicate; be.withChildren = op == "duptree"; }
    else if (op == "insert" || op == "insertat" || op == "insertx") {
        be.op = BoneEdit::Op::InsertParent; be.name = "inserted_parent"; be.atBone = op == "insertat";
        if (op == "insertx") { be.trans = {0.5f, -1, 2}; be.rot = {0.4f, 0.2f, -0.3f}; be.scale = {1.2f, 1.2f, 1.2f}; }
    }
    else if (op == "up" || op == "down") { be.op = BoneEdit::Op::Reorder; be.delta = op == "up" ? -1 : 1; }
    else if (op == "move") {
        be.op = BoneEdit::Op::Move;
        if (args.size() > 2) be.newParent = findBone(orig, args[2]);
        else {  // farthest suitable bone: not below the bone, not its parent, a joint / null node
            std::vector<char> sub(orig.bones.size(), 0);
            std::function<void(int)> mk = [&](int x) { sub[size_t(x)] = 1; for (int c : orig.bones[size_t(x)].children) mk(c); };
            mk(bone);
            for (int i = int(orig.bones.size()) - 1; i >= 0 && be.newParent < 0; --i)
                if (!sub[size_t(i)] && i != orig.bones[size_t(bone)].parent && orig.bones[size_t(i)].kind != BoneKind::SdrMesh && orig.bones[size_t(i)].kind != BoneKind::SdrOther)
                    be.newParent = i;
        }
        if (be.newParent < 0) { std::fprintf(stderr, "no target\n"); return 1; }
    }
    else if (op == "remove" || op == "removedel") { be.op = BoneEdit::Op::Remove; be.mode = op == "remove" ? RemoveMode::MoveToParent : RemoveMode::DeleteParts; }
    else { std::fprintf(stderr, "unknown op\n"); return 1; }

    BoneEditResult r = doc->editBones(entry, be);
    std::printf("%s\n", r.message.c_str());
    for (auto& w : r.warnings) std::printf("  note: %s\n", w.c_str());
    std::string out = work + "/edited.fsys";
    doc->save(out);
    auto re = Document::open(out);
    if (!re->models[size_t(entry)].model) { std::printf("FAIL: edited entry does not load: %s\n", re->models[size_t(entry)].error.c_str()); return 2; }
    const Model& ed = *re->models[size_t(entry)].model;
    int fails = 0;
    auto check = [&](bool ok, const std::string& what) { std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what.c_str()); if (!ok) ++fails; };

    // ---- bone set
    std::set<std::string> on, en;
    for (auto& b : orig.bones) on.insert(b.name);
    for (auto& b : ed.bones) en.insert(b.name);
    size_t expect = orig.bones.size();
    std::function<int(int)> subtree = [&](int b) { int n = 1; for (int c : orig.bones[size_t(b)].children) n += subtree(c); return n; };
    if (op == "add" || op == "dup" || op.rfind("insert", 0) == 0) expect += 1;
    if (op == "duptree") expect += size_t(subtree(bone));
    if (op == "remove" || op == "removedel") expect -= 1;
    check(ed.bones.size() == expect, "bone count " + std::to_string(orig.bones.size()) + " -> " + std::to_string(ed.bones.size()) + " (expected " + std::to_string(expect) + ")");
    if (op == "rename") check(en.count(be.name) && !en.count(bname), "bone is now called " + be.name);
    if (op == "remove" || op == "removedel") check(!en.count(bname), bname + " is gone");
    check(ed.meshes.size() == orig.meshes.size(), "mesh count " + std::to_string(orig.meshes.size()) + " -> " + std::to_string(ed.meshes.size()));
    check(ed.anims.size() == orig.anims.size(), "animation count unchanged (" + std::to_string(ed.anims.size()) + ")");

    // ---- world matrices of the bones both models share
    std::string renamedFrom = op == "rename" ? bname : "";
    float worstW = 0;
    std::string worstWhere;
    int frames = 0;
    const float quant = orig.game == Game::PBR ? 2e-3f : 2e-4f;  // PBR baked tracks are stored as s16
    for (int ai = -1; ai < int(orig.anims.size()); ++ai) {
        const Animation* ao = ai >= 0 ? &orig.anims[size_t(ai)] : nullptr;
        const Animation* ae = ai >= 0 ? &ed.anims[size_t(ai)] : nullptr;
        int nf = ao ? std::max(1, int(ao->frameCount)) : 1;
        for (int s = 0; s <= 6; ++s) {
            float f = ao ? std::floor(float(nf) * float(s) / 6.f) : 0.f;
            auto wo = worlds(orig, ao, f), we = worlds(ed, ae, f);
            for (auto& [n, M] : wo) {
                std::string en2 = n == renamedFrom ? be.name : n;
                if (!we.count(en2)) continue;
                float scale = 1.f + std::fabs(M.at(0, 3)) + std::fabs(M.at(1, 3)) + std::fabs(M.at(2, 3));
                float d = matDiff(M, we[en2]) / scale;
                if (d > worstW) { worstW = d; worstWhere = n + " anim " + std::to_string(ai) + " frame " + std::to_string(int(f)); }
            }
            if (op == "dup" || op == "duptree") {  // copies follow their sources
                for (auto& [n, M] : wo) {
                    if (!we.count(n + "_copy")) continue;
                    float d = matDiff(M, we[n + "_copy"]);
                    if (d > worstW) { worstW = d; worstWhere = n + "_copy vs source, anim " + std::to_string(ai); }
                }
            }
            ++frames;
            if (!ao) break;
        }
    }
    bool sheared = false;
    for (auto& w : r.warnings) if (w.find("non-uniform") != std::string::npos || w.find("shear") != std::string::npos) sheared = true;
    if (sheared && worstW >= quant) std::printf("  info (warned: non-uniform scale) bone transforms approximated, worst %f at %s\n", worstW, worstWhere.c_str());
    else check(worstW < quant, "shared bones keep their world transforms on " + std::to_string(frames) + " sampled poses (worst " +
                               std::to_string(worstW) + (worstWhere.empty() ? "" : " at " + worstWhere) + ")");
    if (op == "add") {
        Pose p;
        restPose(ed, p);
        int nb = findBone(ed, be.name), pb = findBone(ed, bname);
        Mat4 want = p.world[size_t(pb)] * Mat4::translate(be.trans) * Mat4::rotateXYZ(be.rot) * Mat4::scale(be.scale);
        check(nb >= 0 && ed.bones[size_t(nb)].parent == pb && matDiff(p.world[size_t(nb)], want) < 1e-4f, "new bone sits under " + bname + " with the given transform");
    }
    if (op == "up" || op == "down") {
        int cb = findBone(ed, bname);
        int p = cb >= 0 ? ed.bones[size_t(cb)].parent : -1;
        const auto& os = orig.bones[size_t(bone)].parent >= 0 ? orig.bones[size_t(orig.bones[size_t(bone)].parent)].children : std::vector<int>();
        size_t oi = size_t(std::find(os.begin(), os.end(), bone) - os.begin());
        std::vector<int> es;
        if (p >= 0) es = ed.bones[size_t(p)].children;
        size_t ei = size_t(std::find(es.begin(), es.end(), cb) - es.begin());
        check(p < 0 || int(ei) == int(oi) + be.delta, bname + " moved " + op + " one place among its siblings");
    }
    if (op == "move") {
        int cb = findBone(ed, bname), nb = findBone(ed, orig.bones[size_t(be.newParent)].name);
        check(cb >= 0 && ed.bones[size_t(cb)].parent == nb, bname + " now sits under " + orig.bones[size_t(be.newParent)].name);
    }
    if (op.rfind("insert", 0) == 0) {
        int nb = findBone(ed, be.name), cb = findBone(ed, bname);
        int op0 = orig.bones[size_t(bone)].parent;
        int want = op0 >= 0 ? findBone(ed, orig.bones[size_t(op0)].name) : -1;
        check(nb >= 0 && cb >= 0 && ed.bones[size_t(cb)].parent == nb && ed.bones[size_t(nb)].parent == want, "new parent sits between " + bname + " and its old parent");
    }
    if (op == "dup" || op == "duptree") {
        int nb = findBone(ed, bname + "_copy");
        check(nb >= 0 && ed.bones[size_t(nb)].parent == findBone(ed, orig.bones[size_t(bone)].parent >= 0 ? orig.bones[size_t(orig.bones[size_t(bone)].parent)].name : ""),
              "copy is a sibling of " + bname);
    }

    // ---- geometry
    // rest pose: everything must stay, except that vertices weighted to a
    // removed bone now follow its parent: those are compared in the bind
    // (T) pose, where the parent takes over exactly.
    bool removing = op == "remove" || op == "removedel";
    float worst;
    auto tposeTris = [](const Model& mm) {
        Pose p;
        tPose(mm, p);
        p.morph.assign(mm.meshes.size(), 0.f);
        std::vector<Tri> out;
        std::vector<Vec3> pos, nrm;
        for (const Mesh& me : mm.meshes) {
            skinMesh(mm, me, p, pos, nrm);
            for (size_t i = 0; i + 2 < me.indices.size(); i += 3) {
                Tri t;
                for (int c = 0; c < 3; ++c) for (int k = 0; k < 3; ++k) t.v[c * 3 + k] = pos[me.indices[i + size_t(c)]][k];
                out.push_back(t);
            }
        }
        return out;
    };
    std::vector<std::string> ownerInfo;
    auto to = triangles(orig, nullptr, 0, &ownerInfo), te = triangles(ed, nullptr, 0);
    auto touches = [&](const std::string& info) {
        return info.find(bname + ",") != std::string::npos || info.find("|owner=" + bname) != std::string::npos;
    };
    std::vector<Tri> restKeep;
    for (size_t i = 0; i < to.size(); ++i) if (!removing || !touches(ownerInfo[i])) restKeep.push_back(to[i]);
    {
        size_t n = matched(restKeep, te, 1e-3f, worst);
        if (sheared && n != restKeep.size()) std::printf("  info (warned) rest pose: %zu/%zu triangles unchanged (worst %f)\n", n, restKeep.size(), worst);
        else check(n == restKeep.size(), "rest pose: " + std::to_string(n) + "/" + std::to_string(restKeep.size()) + " triangles " +
                                       (removing ? "not skinned to the removed bone " : "") + "unchanged (worst " + std::to_string(worst) + ")");
    }
    if (removing) {
        // triangles skinned to the removed bone (owned elsewhere): exact in the bind pose
        auto bo = tposeTris(orig), be2 = tposeTris(ed);
        std::set<std::string> below;
        std::function<void(int)> mark = [&](int x) { below.insert(orig.bones[size_t(x)].name); for (int c : orig.bones[size_t(x)].children) mark(c); };
        mark(bone);
        std::vector<Tri> skinned;
        size_t gone = 0;
        for (size_t i = 0; i < bo.size(); ++i) {
            const std::string& s = ownerInfo[i];
            std::string own = s.substr(s.find("|owner=") + 7);
            if (s.find(bname + ",") != std::string::npos && !below.count(own)) skinned.push_back(bo[i]);
        }
        // vertices of single-joint envelopes drawn without the pre-matrix are kept exact at rest instead
        std::vector<Tri> skinnedRest;
        {
            std::vector<Tri> rk;
            for (size_t i = 0; i < to.size(); ++i) {
                const std::string& s = ownerInfo[i];
                std::string own = s.substr(s.find("|owner=") + 7);
                if (s.find(bname + ",") != std::string::npos && !below.count(own)) rk.push_back(to[i]);
            }
            skinnedRest = rk;
        }
        size_t nb = matched(skinned, be2, 2e-3f, worst), nr = matched(skinnedRest, te, 2e-3f, worst);
        size_t n = std::max(nb, nr);
        if (op == "removedel") gone = skinned.size() - n;
        check(op == "removedel" || n == skinned.size(), "bind pose: " + std::to_string(n) + "/" + std::to_string(skinned.size()) +
              " triangles skinned to the removed bone unchanged" + (op == "removedel" ? " (the rest were deleted)" : "") + " (worst " + std::to_string(worst) + ")");
        (void)gone;
        n = matched(to, te, 1e-3f, worst);
        std::printf("  info rest pose, all triangles: %zu/%zu unchanged\n", n, to.size());
    }
    if (op == "removedel") {
        size_t expectGone = 0;
        for (auto& s : ownerInfo) {
            std::string infl = s.substr(0, s.find('|'));
            bool only = !infl.empty();
            size_t pos = 0;
            while (pos < infl.size()) {
                size_t c = infl.find(',', pos);
                if (infl.substr(pos, c - pos) != bname) only = false;
                pos = c + 1;
            }
            if (only) ++expectGone;
        }
        check(to.size() - te.size() == expectGone, "deleted " + std::to_string(to.size() - te.size()) + " triangles, expected " + std::to_string(expectGone) + " weighted only to " + bname);
    }
    // animated: triangles not touched by the removed bone must not move
    for (size_t ai = 0; ai < orig.anims.size() && ai < 3; ++ai) {
        float f = std::floor(orig.anims[ai].frameCount * 0.37f);
        std::vector<std::string> info;
        auto ao = triangles(orig, &orig.anims[ai], f, &info), ae = triangles(ed, &ed.anims[ai], f);
        std::vector<Tri> keep;
        for (size_t i = 0; i < ao.size(); ++i)
            if (!removing || info[i].find(bname + ",") == std::string::npos && info[i].find("|owner=" + bname) == std::string::npos) keep.push_back(ao[i]);
        size_t n = matched(keep, ae, orig.game == Game::PBR ? 2e-2f : 2e-3f, worst);
        if (sheared && n != keep.size()) { std::printf("  info (warned) anim %zu: %zu/%zu triangles unchanged\n", ai, n, keep.size()); continue; }
        check(n == keep.size(), "anim " + std::to_string(ai) + " frame " + std::to_string(int(f)) + ": " + std::to_string(n) + "/" + std::to_string(keep.size()) +
                                    " triangles " + (removing ? "not skinned to the removed bone " : "") + "unchanged (worst " + std::to_string(worst) + ")");
    }
    std::printf("%s\n", fails ? "FAILED" : "PASSED");
    return fails ? 2 : 0;
}
