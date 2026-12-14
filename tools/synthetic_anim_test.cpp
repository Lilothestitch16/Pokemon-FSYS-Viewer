// Build: g++ -std=c++17 -Isrc tools/synthetic_anim_test.cpp -Lbuild -lfsyscore -o synthetic_anim_test
// Run:   synthetic_anim_test pkx_groudon.fsys out.brres refprefix [tpose]  (needs a joint that draws a rigid mesh)
// Synthetic VIS0 / SHP0 / PAT0 test: adds morph targets, a morph track, a bone
// that collapses to zero scale and an image-swap track to a real model, then
// writes the BRRES and OBJ references of the same frames.
#include <cstdio>
#include <set>
#include "export/brres.h"
#include "export/exporters.h"
#include "scene/document.h"
using namespace fv;
int main(int argc, char** argv) {
    auto d = Document::open(argv[1]);
    int e = 0; while (!d->models[e].model) ++e;
    Model& m = *d->models[e].model;
    Animation& A = m.anims[1];
    // 1) morph targets on the largest mesh, driven 0 -> 2 -> 0
    size_t big = 0;
    for (size_t i = 0; i < m.meshes.size(); ++i) if (m.meshes[i].verts.size() > m.meshes[big].verts.size()) big = i;
    Mesh& me = m.meshes[big];
    float size = length(m.bboxMax - m.bboxMin);
    for (int k = 0; k < 3; ++k) {
        MorphTarget t; t.name = "shape" + std::to_string(k);
        for (auto& v : me.verts) {
            Vec3 off = k == 0 ? Vec3() : k == 1 ? Vec3(0, 0.05f * size, 0) : Vec3(0.03f * size * v.pos.y / size, 0, 0.04f * size);
            t.pos.push_back(v.pos + off); t.nrm.push_back(v.nrm);
        }
        me.morphs.push_back(t);
    }
    MorphTrack mt; mt.mesh = int(big);
    mt.blend.kind = CurveKind::SdrHermite;
    for (auto [f, v] : {std::pair{0.f, 0.f}, {30.f, 2.f}, {60.f, 0.5f}, {90.f, 0.f}}) { Key k; k.frame = f; k.value = v; k.op = 1; mt.blend.keys.push_back(k); }
    A.morphs.push_back(mt);
    // 2) collapse the owner bone of another mesh between frames 20 and 40
    int victim = -1;
    // a joint that draws a rigid / single-bound mesh (not an envelope mesh owner,
    // whose motion NW4R cannot carry: see meshPreMatrix)
    std::set<int> owners;
    for (auto& ms : m.meshes) if (ms.preBone >= 0) owners.insert(ms.preBone);
    for (auto& ms : m.meshes) if (&ms != &me && ms.ownerBone > 0 && ms.preBone < 0 && !owners.count(ms.ownerBone) && !m.bones[ms.ownerBone].hidden) { victim = ms.ownerBone; break; }
    if (victim < 0) { std::printf("no joint draws a rigid mesh without owning an envelope mesh; use another model\n"); return 1; }
    BoneTrack bt; bt.bone = victim;
    for (int c = CH_SCAX; c <= CH_SCAZ; ++c) {
        Curve cv; cv.channel = c; cv.kind = CurveKind::SdrHermite;
        float s0 = c == CH_SCAX ? m.bones[victim].scale.x : c == CH_SCAY ? m.bones[victim].scale.y : m.bones[victim].scale.z;
        for (auto [f, v] : {std::pair{0.f, s0}, {19.f, s0}, {20.f, 0.f}, {40.f, 0.f}, {41.f, s0}}) { Key k; k.frame = f; k.value = v; k.op = 0; cv.keys.push_back(k); }
        bt.curves.push_back(cv);
    }
    // keep existing tracks for that bone but override scale
    for (auto& t : A.bones) if (t.bone == victim) { for (auto& c : bt.curves) t.curves.push_back(c); victim = -victim - 2; break; }
    if (victim >= 0) A.bones.push_back(bt);
    // 3) image swap on the first textured material
    for (size_t mi = 0; mi < m.materials.size(); ++mi) {
        int img = m.materials[mi].layers.empty() ? -1 : m.materials[mi].layers[0].image;
        if (img < 0) continue;
        TexTrack t; t.material = int(mi); t.layer = 0; t.images = {img, (img + 1) % int(m.images.size())};
        Curve c; c.channel = TC_TIMG;
        for (auto [f, v] : {std::pair{0.f, 0.f}, {10.f, 1.f}, {20.f, 0.f}}) { Key k; k.frame = f; k.value = v; k.op = 1; c.keys.push_back(k); }
        t.curves.push_back({TC_TIMG, c});
        A.texs.push_back(t);
        break;
    }
    BrresOptions o; o.tPose = argc > 4;
    BrresReport r = exportBrres(m, d->entryData(e), argv[2], o);
    std::printf("mesh %zu morphs, collapsed bone %s: CHR0 %d SRT0 %d PAT0 %d CLR0 %d VIS0 %d SHP0 %d\n", big,
                m.bones[victim >= 0 ? victim : -victim - 2].name.c_str(), r.chr0, r.srt0, r.pat0, r.clr0, r.vis0, r.shp0);
    for (int f : {0, 15, 25, 45, 70}) exportObj(m, std::string(argv[3]) + "_" + std::to_string(f) + ".obj", &A, float(f));
    return 0;
}
