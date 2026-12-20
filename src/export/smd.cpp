// Valve SMD writer (version 1).
//
//   nodes        id "name" parent      (parents before children)
//   skeleton     time N, then per bone: id  px py pz  rx ry rz
//                (local position and XYZ Euler radians, R = Rz Ry Rx)
//   triangles    material line, then three vertices:
//                parent  px py pz  nx ny nz  u v  links (bone weight)...
// The reference SMD holds the bind pose (T-pose by default, or the rest pose)
// and the triangles skinned to it, in world space; each animation SMD holds the same nodes and one skeleton
// block per frame. Triangles are counter-clockwise, UVs have V flipped to the
// bottom-left origin, the root bones get the Y-up -> Z-up rotation.
// SMD bones carry no scale. Each frame's locals come from the bones' world
// matrices with the scale taken out (bind scale first, then any animated scale),
// so every bone's world position and rotation is exact; only scaling of the
// geometry around a bone whose scale is animated is lost (reported in `notes`).
#include "export/smd.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include "util/binary.h"
#include "util/image_io.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

std::string safe(const std::string& s, const char* fallback) {
    std::string r;
    for (char c : s) r += (c == '"' || c == '\n' || c == '\r' || c == '\t' || std::iscntrl(uint8_t(c))) ? '_' : c;
    return r.empty() ? fallback : r;
}
std::string fileSafe(const std::string& s) {
    std::string r;
    for (char c : s) r += (std::isalnum(uint8_t(c)) || c == '_' || c == '-' || c == '.') ? c : '_';
    return r.empty() ? "unnamed" : r;
}

Mat4 unscaled(const Mat4& W) {
    Vec3 t, sc;
    Vec4 q;
    decompose(W, t, q, sc);
    return Mat4::translate(t) * Mat4::fromQuat(q.x, q.y, q.z, q.w);
}

void f6(std::string& o, float v) {
    if (!std::isfinite(v) || std::fabs(v) < 5e-7f) v = 0;
    char b[32];
    std::snprintf(b, sizeof b, "%.6f", double(v));
    o += b;
}

}  // namespace

std::vector<std::string> exportSmd(const Model& m, const std::string& path, const SmdOptions& opt, std::vector<std::string>* notes) {
    fs::path p(path);
    fs::path dir = p.parent_path().empty() ? fs::path(".") : p.parent_path();
    fs::create_directories(dir);
    std::string stem = p.stem().string();
    std::vector<std::string> written;
    const float S = opt.scale;
    const int maxW = std::clamp(opt.maxWeights, 1, 8);

    // the reference SMD's skeleton is the bind pose of its triangles, so both use the same pose
    Pose bind;
    if (opt.tpose) tPose(m, bind);
    else restPose(m, bind);
    const Pose& nodesPose = bind;

    size_t nb = m.bones.size();
    std::vector<Mat4> K(nb), Kinv(nb);
    for (size_t b = 0; b < nb; ++b) {
        K[b] = unscaled(bind.world[b]).inverse() * bind.world[b];
        Kinv[b] = K[b].inverse();
    }
    // game Y-up -> Source Z-up: (x, y, z) -> (x, -z, y)
    Mat4 C;
    if (opt.zUp) {
        C.at(1, 1) = 0; C.at(1, 2) = -1;
        C.at(2, 1) = 1; C.at(2, 2) = 0;
    }
    auto save = [&](const fs::path& fp, const std::string& s) {
        std::ofstream f(fp, std::ios::binary);
        if (!f) throw FormatError("cannot write " + fp.string());
        f.write(s.data(), std::streamsize(s.size()));
        written.push_back(fp.string());
    };

    // nodes (an SMD needs at least one)
    std::string nodes = "nodes\n";
    {
        std::set<std::string> used;
        for (size_t b = 0; b < nb; ++b) {
            std::string n = safe(m.bones[b].name, ("bone_" + std::to_string(b)).c_str()), base = n;
            for (int k = 2; used.count(n); ++k) n = base + "_" + std::to_string(k);
            used.insert(n);
            nodes += std::to_string(b) + " \"" + n + "\" " + std::to_string(m.bones[b].parent) + "\n";
        }
        if (!nb) nodes += "0 \"root\" -1\n";
    }
    nodes += "end\n";

    float scaleDropped = 0;
    auto skeletonFrame = [&](std::string& o, int time, const Pose& pose) {
        o += "time " + std::to_string(time) + "\n";
        if (!nb) { o += "0 0.000000 0.000000 0.000000 0.000000 0.000000 0.000000\n"; return; }
        // world matrices without the bind scale, then without any scale left (animated scale):
        // locals from those keep every bone's world position and rotation exact
        std::vector<Mat4> U(nb);
        for (size_t b = 0; b < nb; ++b) {
            Mat4 wex = pose.world[b] * Kinv[b];
            Vec3 t0, sc;
            Vec4 q;
            decompose(wex, t0, q, sc);
            scaleDropped = std::max({scaleDropped, std::fabs(std::fabs(sc.x) - 1), std::fabs(std::fabs(sc.y) - 1), std::fabs(std::fabs(sc.z) - 1)});
            U[b] = Mat4::translate(t0) * Mat4::fromQuat(q.x, q.y, q.z, q.w);
        }
        for (size_t b = 0; b < nb; ++b) {
            int par = m.bones[b].parent;
            Mat4 l = par >= 0 ? U[size_t(par)].inverse() * U[b] : C * U[b];
            Vec3 sc, r, t;
            decomposeEuler(l, sc, r, t);
            o += std::to_string(b) + "  ";
            f6(o, t.x * S); o += ' '; f6(o, t.y * S); o += ' '; f6(o, t.z * S); o += "  ";
            f6(o, r.x); o += ' '; f6(o, r.y); o += ' '; f6(o, r.z); o += '\n';
        }
    };

    // material line of a mesh (the game's material name, no spaces)
    auto smdMaterial = [&](int material) {
        std::string mat = material >= 0 ? m.materials[size_t(material)].name : "";
        mat = safe(mat, ("material_" + std::to_string(material)).c_str());
        for (char& c : mat) if (c == ' ' || c == '/' || c == '\\') c = '_';
        return mat;
    };

    // ---- textures: each material's base texture as <stem>_textures/<material>.png, the way SMD
    // tools find a material's texture; images no material uses as its base under their own name
    fs::path texDir = dir / (fileSafe(stem) + "_textures");
    fs::create_directories(texDir);
    {
        std::set<std::string> used;
        std::vector<bool> asBase(m.images.size(), false);
        for (size_t i = 0; i < m.materials.size(); ++i) {
            int img = -1;
            for (const TexLayer& l : m.materials[i].layers)
                if (l.image >= 0 && l.coordType == COORD_UV && l.colorOp != COP_NONE) { img = l.image; break; }
            if (img < 0 || m.images[size_t(img)].rgba.empty()) continue;
            std::string n = smdMaterial(int(i));
            if (!used.insert(n).second) continue;
            const Image& im = m.images[size_t(img)];
            fs::path tp = texDir / (n + ".png");
            if (writePng(tp.string(), im.rgba, im.width, im.height)) written.push_back(tp.string());
            asBase[size_t(img)] = true;
        }
        for (size_t i = 0; i < m.images.size(); ++i) {
            const Image& im = m.images[i];
            if (asBase[i] || im.rgba.empty()) continue;
            std::string n = fileSafe(im.name), base = n;
            for (int k = 2; used.count(n); ++k) n = base + "_" + std::to_string(k);
            used.insert(n);
            fs::path tp = texDir / (n + ".png");
            if (writePng(tp.string(), im.rgba, im.width, im.height)) written.push_back(tp.string());
        }
    }

    // ---- reference SMD
    std::string ref = "version 1\n" + nodes + "skeleton\n";
    skeletonFrame(ref, 0, nodesPose);
    float bindScaleDropped = scaleDropped;
    ref += "end\ntriangles\n";
    size_t tris = 0, clipped = 0;
    std::vector<Vec3> pos, nrm;
    for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
        const Mesh& me = m.meshes[mi];
        bool hidden = !me.visible || (me.ownerBone >= 0 && m.bones[size_t(me.ownerBone)].hidden);
        if ((hidden && !opt.hiddenMeshes) || me.indices.size() < 3) continue;
        skinMesh(m, me, bind, pos, nrm);
        std::string mat = smdMaterial(me.material);
        // per-vertex lines
        std::vector<std::string> lines(me.verts.size());
        for (size_t i = 0; i < me.verts.size(); ++i) {
            const Vertex& v = me.verts[i];
            std::vector<std::pair<float, int>> inf;
            for (int k = 0; k < v.nInf; ++k) {
                if (v.weight[k] <= 0) continue;
                bool merged = false;
                for (auto& e : inf) if (e.second == v.bone[k]) { e.first += v.weight[k]; merged = true; }
                if (!merged) inf.emplace_back(v.weight[k], v.bone[k]);
            }
            if (inf.empty()) inf.emplace_back(1.f, std::max(0, me.ownerBone));
            std::sort(inf.begin(), inf.end(), [](auto& a, auto& b) { return a.first > b.first; });
            if (int(inf.size()) > maxW) { inf.resize(size_t(maxW)); ++clipped; }
            float sum = 0;
            for (auto& e : inf) sum += e.first;
            Vec3 q = C.point(pos[i]) * S, n = normalize(C.dir(nrm[i]));
            if (!std::isfinite(n.x)) n = {0, 0, 1};
            std::string& l = lines[i];
            l = std::to_string(nb ? inf[0].second : 0) + "  ";
            f6(l, q.x); l += ' '; f6(l, q.y); l += ' '; f6(l, q.z); l += "  ";
            f6(l, n.x); l += ' '; f6(l, n.y); l += ' '; f6(l, n.z); l += "  ";
            f6(l, v.uv[0].x); l += ' '; f6(l, 1.f - v.uv[0].y);
            if (nb) {
                l += "  " + std::to_string(inf.size());
                for (auto& e : inf) { l += ' ' + std::to_string(e.second) + ' '; f6(l, e.first / sum); }
            }
            l += '\n';
        }
        for (size_t t = 0; t + 2 < me.indices.size(); t += 3) {
            // GX front faces are clockwise; SMD's are counter-clockwise
            ref += mat + "\n" + lines[me.indices[t]] + lines[me.indices[t + 2]] + lines[me.indices[t + 1]];
            ++tris;
        }
    }
    ref += "end\n";
    save(p, ref);

    // ---- animation SMDs
    std::vector<const Animation*> anims;
    if (opt.anim == -1) for (const Animation& a : m.anims) anims.push_back(&a);
    else if (opt.anim >= 0 && size_t(opt.anim) < m.anims.size()) anims.push_back(&m.anims[size_t(opt.anim)]);
    std::set<std::string> animNames;
    for (const Animation* a : anims) {
        int frames = std::max(1, int(std::ceil(a->frameCount - 1e-3f))) + 1;
        std::string o = "version 1\n" + nodes + "skeleton\n";
        Pose pz;
        for (int f = 0; f < frames; ++f) {
            evaluatePose(m, a, float(f), pz);
            skeletonFrame(o, f, pz);
        }
        o += "end\n";
        std::string n = fileSafe(a->name), base = n;
        for (int k = 2; animNames.count(n); ++k) n = base + "_" + std::to_string(k);
        animNames.insert(n);
        save(dir / (stem + "_" + n + ".smd"), o);
    }

    if (notes) {
        char b[256];
        std::snprintf(b, sizeof b, "%zu triangles, %zu bones, %zu animation files", tris, nb, anims.size());
        notes->push_back(b);
        if (clipped) {
            std::snprintf(b, sizeof b, "%zu vertices had more than %d influences: kept the %d largest, renormalised", clipped, maxW, maxW);
            notes->push_back(b);
        }
        if (bindScaleDropped > 1e-3f)
            notes->push_back("note: bones bound with scale are written without it (the triangles keep their bound shape)");
        if (scaleDropped > 1e-3f) {
            std::snprintf(b, sizeof b, "note: SMD has no bone scale: animated scale (up to %.0f%%) is left out; bone positions stay exact",
                          double(scaleDropped * 100));
            notes->push_back(b);
        }
    }
    return written;
}

}  // namespace fv
