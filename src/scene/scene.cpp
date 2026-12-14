#include "scene.h"

#include <cfloat>
#include <cmath>

namespace fv {

const char* channelName(int ch) {
    static const char* n[] = {"rotX", "rotY", "rotZ", "transX", "transY", "transZ", "scaleX", "scaleY", "scaleZ",
                              "quatX", "quatY", "quatZ", "quatW"};
    return ch >= 0 && ch < CH_COUNT ? n[ch] : "?";
}

// ------------------------------------------------------------- curve eval
static float hsdHermite(float fterm, float time, float p0, float p1, float d0, float d1) {
    float f1 = time * time;
    float f2 = fterm * fterm * time * f1;
    float f3 = 3.f * f1 * fterm * fterm;
    float f4 = f2 - f1 * fterm;
    f2 = 2.f * f2 * fterm;
    return d1 * f4 + d0 * (time + (f4 - f1 * fterm)) + p0 * (1.f + (f2 - f3)) + p1 * (-f2 + f3);
}

static float evalHsd(const std::vector<Key>& keys, float frame) {
    enum { CON = 1, LIN, SPL0, SPL, SLP, KEY };
    if (keys.empty()) return 0;
    if (keys.size() > 1 && frame >= keys.back().frame) return keys.back().value;
    float p0 = 0, p1 = 0, d0 = 0, d1 = 0, t0 = 0, t1 = 0;
    int opIntrp = CON, op = CON;
    for (size_t i = 0; i < keys.size(); ++i) {
        opIntrp = op;
        op = keys[i].op;
        switch (op) {
            case CON:
            case LIN:
                p0 = p1; p1 = keys[i].value;
                if (opIntrp != SLP) { d0 = d1; d1 = 0; }
                t0 = t1; t1 = keys[i].frame;
                break;
            case SPL0:
                p0 = p1; d0 = d1; p1 = keys[i].value; d1 = 0; t0 = t1; t1 = keys[i].frame;
                break;
            case SPL:
                p0 = p1; p1 = keys[i].value; d0 = d1; d1 = keys[i].tanIn; t0 = t1; t1 = keys[i].frame;
                break;
            case SLP:
                d0 = d1; d1 = keys[i].tanIn;
                break;
            case KEY:
                p1 = keys[i].value; p0 = keys[i].value;
                break;
        }
        if (t1 > frame && keys[i].op != SLP) break;
        opIntrp = keys[i].op;
    }
    if (frame <= t0) return p0;
    if (frame >= t1) return p1;
    if (t0 == t1 || opIntrp == CON || opIntrp == KEY) return p0;
    float time = frame - t0, len = t1 - t0;
    if (opIntrp == LIN) return p0 + (p1 - p0) * (time / len);
    if (opIntrp == SPL || opIntrp == SPL0 || opIntrp == SLP) return hsdHermite(1.f / len, time, p0, p1, d0, d1);
    return p0;
}

static float evalSdr(const std::vector<Key>& keys, float frame) {
    if (keys.empty()) return 0;
    if (frame <= keys.front().frame) return keys.front().value;
    if (frame >= keys.back().frame) return keys.back().value;
    size_t i = 0;
    while (i + 1 < keys.size() && keys[i + 1].frame <= frame) ++i;
    const Key& a = keys[i];
    const Key& b = keys[i + 1];
    float len = b.frame - a.frame;
    if (len <= 0 || a.op == 0) return a.value;
    float t = (frame - a.frame) / len;
    if (a.op == 1) return a.value + (b.value - a.value) * t;
    float t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * a.value + (t3 - 2 * t2 + t) * a.tanOut + (-2 * t3 + 3 * t2) * b.value +
           (t3 - t2) * b.tanIn;
}

float Curve::evaluate(float frame) const {
    return kind == CurveKind::HsdFobj ? evalHsd(keys, frame - startFrame) : evalSdr(keys, frame);
}

// ------------------------------------------------------------ texture matrix
Mat4 TexLayer::uvMatrix() const {
    float sx = std::fabs(scale.x) < FLT_EPSILON ? 0.f : float(repeatS) / scale.x;
    float sy = std::fabs(scale.y) < FLT_EPSILON ? 0.f : float(repeatT) / scale.y;
    float ty = trans.y + (wrapT == 2 && sy != 0 ? 1.f / sy : 0.f);
    return Mat4::translate({-trans.x, -ty, trans.z}) * Mat4::rotateXYZ({rot.x, rot.y, -rot.z}) *
           Mat4::scale({sx, sy, scale.z});
}

// ------------------------------------------------------------------- bones
Mat4 boneLocal(const Bone& b, const Vec3& r, const Vec3& s, const Vec3& t, const Vec4* quat) {
    Mat4 R = quat ? Mat4::fromQuat(quat->x, quat->y, quat->z, quat->w) : Mat4::rotateXYZ(r);
    Mat4 S = Mat4::scale(s);
    Mat4 T = Mat4::translate(t);
    if (b.hasJointOrient) return T * Mat4::rotateXYZ(b.jointOrient) * R * S;
    if (b.hasPivots) {
        Vec3 t1, t2, t3;
        if (b.precomputedPivots) {
            t1 = b.scalePivot; t2 = b.scalePivotT; t3 = b.rotPivot;
        } else {
            t1 = b.scalePivot * -1.f;
            t2 = b.scalePivot + b.scalePivotT - b.rotPivot;
            t3 = b.rotPivot + b.rotPivotT;
        }
        return T * Mat4::translate(t3) * R * Mat4::translate(t2) * S * Mat4::translate(t1);
    }
    return T * R * S;
}

static void finishPose(const Model& m, Pose& p) {
    size_t n = m.bones.size();
    p.world.resize(n);
    p.skin.resize(n);
    for (size_t i = 0; i < n; ++i) {  // bones are stored parents-first
        const Bone& b = m.bones[i];
        p.world[i] = b.parent >= 0 ? p.world[b.parent] * p.local[i] : p.local[i];
        p.skin[i] = b.hasInvBind ? p.world[i] * b.invBind : p.world[i];
    }
}

static void baseMaterials(const Model& m, Pose& p) {
    p.mats.resize(m.materials.size());
    for (size_t i = 0; i < m.materials.size(); ++i) {
        const Material& mt = m.materials[i];
        MaterialState& s = p.mats[i];
        s.ambient = mt.ambient; s.diffuse = mt.diffuse; s.specular = mt.specular; s.alpha = mt.alpha;
        s.layers.resize(mt.layers.size());
        for (size_t l = 0; l < mt.layers.size(); ++l) {
            s.layers[l] = LayerState();
            s.layers[l].image = mt.layers[l].image;
            s.layers[l].uvTrans = mt.layers[l].trans;
            s.layers[l].uvScale = mt.layers[l].scale;
            s.layers[l].uvRot = mt.layers[l].rot;
        }
    }
    p.morph.assign(m.meshes.size(), 0.f);
}

void restPose(const Model& m, Pose& p) {
    p.local.resize(m.bones.size());
    for (size_t i = 0; i < m.bones.size(); ++i) {
        const Bone& b = m.bones[i];
        p.local[i] = boneLocal(b, b.rot, b.scale, b.trans, b.useQuat ? &b.quat : nullptr);
    }
    finishPose(m, p);
    baseMaterials(m, p);
}

bool hasTPose(const Model& m) {
    for (const Bone& b : m.bones) if (b.hasInvBind) return true;
    return false;
}

// T-pose: the pose the meshes were skinned in. Bones with an inverse bind
// matrix sit exactly at its inverse; every other bone (effect points,
// controllers, helpers) keeps its rest offset from its parent.
void tPose(const Model& m, Pose& p) {
    restPose(m, p);
    size_t n = m.bones.size();
    // HSD (Colosseum / XD) envelope matrices are relative to the skeleton's
    // frame (e.g. Lugia's hip joint with its 1.5x scale), not to the world: that
    // frame is the rest-pose skin matrix of the first bound joint, and every bound
    // joint is placed through it. PBR inverse binds are world-space.
    Mat4 frame;
    for (size_t i = 0; i < n; ++i)
        if (m.bones[i].hasInvBind && m.bones[i].kind == BoneKind::HsdJoint) { frame = p.world[i] * m.bones[i].invBind; break; }
    for (size_t i = 0; i < n; ++i) {
        const Bone& b = m.bones[i];
        Mat4 w;
        bool bound = b.hasInvBind;
        if (bound) {
            w = b.invBind.inverse();
            if (b.kind == BoneKind::HsdJoint) w = frame * w;
            bound = std::isfinite(w.m[0]) && std::isfinite(w.m[12]) && std::isfinite(w.m[15]);
        }
        if (!bound) w = b.parent >= 0 ? p.world[b.parent] * p.local[i] : p.local[i];
        for (int r = 0; r < 3; ++r) w.at(3, r) = 0;  // exact affine bottom row
        w.at(3, 3) = 1;
        p.world[i] = w;
    }
    for (size_t i = 0; i < n; ++i) {
        const Bone& b = m.bones[i];
        if (b.parent >= 0) p.local[i] = p.world[b.parent].inverse() * p.world[i];
        p.skin[i] = b.hasInvBind ? p.world[i] * b.invBind : p.world[i];
    }
}

void evaluatePose(const Model& m, const Animation* anim, float frame, Pose& p) {
    if (!anim) { restPose(m, p); return; }
    size_t n = m.bones.size();
    std::vector<float> ch(n * CH_COUNT);
    std::vector<uint8_t> quatUsed(n, 0);
    for (size_t i = 0; i < n; ++i) {
        const Bone& b = m.bones[i];
        float* c = &ch[i * CH_COUNT];
        c[CH_ROTX] = b.rot.x; c[CH_ROTY] = b.rot.y; c[CH_ROTZ] = b.rot.z;
        c[CH_TRAX] = b.trans.x; c[CH_TRAY] = b.trans.y; c[CH_TRAZ] = b.trans.z;
        c[CH_SCAX] = b.scale.x; c[CH_SCAY] = b.scale.y; c[CH_SCAZ] = b.scale.z;
        c[CH_QUATX] = b.quat.x; c[CH_QUATY] = b.quat.y; c[CH_QUATZ] = b.quat.z; c[CH_QUATW] = b.quat.w;
        quatUsed[i] = b.useQuat;
    }
    for (const BoneTrack& t : anim->bones) {
        if (t.bone < 0 || size_t(t.bone) >= n) continue;
        for (const Curve& c : t.curves) {
            if (c.keys.empty()) continue;
            ch[t.bone * CH_COUNT + c.channel] = c.evaluate(frame);
            if (c.channel >= CH_QUATX) quatUsed[t.bone] = 1;
        }
    }
    p.local.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const float* c = &ch[i * CH_COUNT];
        Vec4 q{c[CH_QUATX], c[CH_QUATY], c[CH_QUATZ], c[CH_QUATW]};
        p.local[i] = boneLocal(m.bones[i], {c[0], c[1], c[2]}, {c[6], c[7], c[8]}, {c[3], c[4], c[5]},
                               quatUsed[i] ? &q : nullptr);
    }
    finishPose(m, p);
    baseMaterials(m, p);

    for (const MorphTrack& mt : anim->morphs)
        if (mt.mesh >= 0 && size_t(mt.mesh) < p.morph.size()) p.morph[mt.mesh] = mt.blend.evaluate(frame);

    for (const MatTrack& mt : anim->mats) {
        if (mt.material < 0 || size_t(mt.material) >= p.mats.size()) continue;
        MaterialState& s = p.mats[mt.material];
        for (auto& [chn, c] : mt.curves) {
            float v = c.evaluate(frame);
            switch (chn) {
                case MC_AMB_R: s.ambient.x = v; break; case MC_AMB_G: s.ambient.y = v; break; case MC_AMB_B: s.ambient.z = v; break;
                case MC_DIF_R: s.diffuse.x = v; break; case MC_DIF_G: s.diffuse.y = v; break; case MC_DIF_B: s.diffuse.z = v; break;
                case MC_SPC_R: s.specular.x = v; break; case MC_SPC_G: s.specular.y = v; break; case MC_SPC_B: s.specular.z = v; break;
                case MC_ALPHA: s.alpha = v; break;
            }
        }
    }
    for (const TexTrack& tt : anim->texs) {
        if (tt.material < 0 || size_t(tt.material) >= p.mats.size()) continue;
        MaterialState& s = p.mats[tt.material];
        if (tt.layer < 0 || size_t(tt.layer) >= s.layers.size()) continue;
        LayerState& l = s.layers[tt.layer];
        l.animated = true;
        for (auto& [chn, c] : tt.curves) {
            float v = c.evaluate(frame);
            switch (chn) {
                case TC_TIMG: {
                    int idx = int(std::floor(v + 0.001f));
                    if (idx >= 0 && size_t(idx) < tt.images.size()) l.image = tt.images[idx];
                    break;
                }
                case TC_TRAU: l.uvTrans.x = v; break; case TC_TRAV: l.uvTrans.y = v; break;
                case TC_SCAU: l.uvScale.x = v; break; case TC_SCAV: l.uvScale.y = v; break;
                case TC_ROTX: l.uvRot.x = v; break; case TC_ROTY: l.uvRot.y = v; break; case TC_ROTZ: l.uvRot.z = v; break;
                case TC_COLR: l.color.x = v; break; case TC_COLG: l.color.y = v; break;
                case TC_COLB: l.color.z = v; break; case TC_COLA: l.color.w = v; break;
            }
        }
    }
}

void skinMesh(const Model& m, const Mesh& mesh, const Pose& p, std::vector<Vec3>& pos, std::vector<Vec3>& nrm) {
    size_t nv = mesh.verts.size();
    pos.resize(nv);
    nrm.resize(nv);
    const MorphTarget* ma = nullptr;
    const MorphTarget* mb = nullptr;
    float mf = 0;
    if (!mesh.morphs.empty()) {
        float v = 0;
        int mi = int(&mesh - m.meshes.data());
        if (mi >= 0 && size_t(mi) < p.morph.size()) v = p.morph[mi];
        v = std::clamp(v, 0.f, float(mesh.morphs.size() - 1));
        int i0 = int(std::floor(v));
        int i1 = std::min<int>(i0 + 1, int(mesh.morphs.size()) - 1);
        ma = &mesh.morphs[i0];
        mb = &mesh.morphs[i1];
        mf = v - i0;
    }
    bool havePre = mesh.preBone >= 0 && size_t(mesh.preBone) < p.world.size();
    Mat4 pre = havePre ? meshPreMatrix(m, mesh, p) : Mat4();
    size_t nb = p.world.size();
    for (size_t i = 0; i < nv; ++i) {
        const Vertex& v = mesh.verts[i];
        Vec3 sp = v.pos, sn = v.nrm;
        if (ma && i < ma->pos.size() && i < mb->pos.size()) {
            sp = ma->pos[i] * (1 - mf) + mb->pos[i] * mf;
            if (i < ma->nrm.size() && i < mb->nrm.size()) sn = ma->nrm[i] * (1 - mf) + mb->nrm[i] * mf;
        }
        Mat4 M;
        if (v.nInf == 0 || nb == 0) {
            M.identity();
        } else if (v.rigid) {
            M = size_t(v.bone[0]) < nb ? p.world[v.bone[0]] : Mat4();
        } else if (v.nInf == 1) {
            M = size_t(v.bone[0]) < nb ? p.skin[v.bone[0]] : Mat4();
        } else {
            M = Mat4::zero();
            for (int k = 0; k < v.nInf; ++k)
                if (size_t(v.bone[k]) < nb) M = M + p.skin[v.bone[k]] * v.weight[k];
        }
        if (havePre) M = M * pre;
        pos[i] = M.point(sp);
        nrm[i] = normalize(M.dir(sn));
    }
}

Mat4 meshPreMatrix(const Model& m, const Mesh& mesh, const Pose& p) {
    int o = mesh.preBone;
    if (o < 0 || size_t(o) >= m.bones.size() || size_t(o) >= p.world.size()) return Mat4();
    const uint32_t SKELETON = 1u << 0, SKELETON_ROOT = 1u << 1;
    int x = o;
    while (x >= 0 && !(m.bones[x].flags & (SKELETON | SKELETON_ROOT))) x = m.bones[x].parent;
    const Bone& ob = m.bones[o];
    if (x < 0 || x == o) return ob.hasInvBind ? ob.invBind.inverse() : p.world[o];
    // x is an ancestor of the owner, so inverse(world x) * world owner is the chain
    // of local transforms between them: exact even when x collapses to zero scale
    Mat4 rel;
    for (int j = o; j >= 0 && j != x; j = m.bones[j].parent) rel = p.local[j] * rel;
    if (m.bones[x].flags & SKELETON_ROOT) return rel;
    return m.bones[x].hasInvBind ? m.bones[x].invBind.inverse() * rel : rel;  // inverse(world x * env x) * world owner
}

void Model::computeBounds() {
    Pose p;
    restPose(*this, p);
    for (Mesh& me : meshes)
        if (me.preBone >= 0 && size_t(me.preBone) < bones.size()) me.preMatrix = meshPreMatrix(*this, me, p);
    bboxMin = {FLT_MAX, FLT_MAX, FLT_MAX};
    bboxMax = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    std::vector<Vec3> pos, nrm;
    bool any = false;
    for (const Mesh& me : meshes) {
        if (me.ownerBone >= 0 && size_t(me.ownerBone) < bones.size() && bones[me.ownerBone].hidden) continue;
        skinMesh(*this, me, p, pos, nrm);
        for (const Vec3& v : pos) {
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) continue;
            any = true;
            for (int k = 0; k < 3; ++k) {
                bboxMin[k] = std::min(bboxMin[k], v[k]);
                bboxMax[k] = std::max(bboxMax[k], v[k]);
            }
        }
    }
    if (!any) { bboxMin = {-1, -1, -1}; bboxMax = {1, 1, 1}; }
}

}  // namespace fv
