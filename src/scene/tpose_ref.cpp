#include "scene/tpose_ref.h"

#include <filesystem>

#include "scene/scene.h"
#include "util/binary.h"
#include "util/xml.h"

namespace fv {

const Mat4* TPoseRef::find(const std::string& joint) const {
    for (auto& j : joints) if (j.first == joint) return &j.second;
    return nullptr;
}

namespace {

std::shared_ptr<TPoseRef> g_user;
bool g_builtin = true;

Mat4 nodeTransform(const xml::Node& n) {
    Mat4 M;
    for (auto& c : n.children) {
        std::vector<float> v = xml::floats(c->text);
        Mat4 T;
        if (c->name == "matrix" && v.size() >= 16) {
            for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) T.at(r, k) = v[size_t(r * 4 + k)];
        } else if (c->name == "translate" && v.size() >= 3) {
            T = Mat4::translate({v[0], v[1], v[2]});
        } else if (c->name == "scale" && v.size() >= 3) {
            T = Mat4::scale({v[0], v[1], v[2]});
        } else if (c->name == "rotate" && v.size() >= 4) {
            Vec3 a = normalize(Vec3(v[0], v[1], v[2]));
            float ang = v[3] * 3.14159265358979f / 180.f, s = std::sin(ang), co = std::cos(ang), t = 1 - co;
            T.at(0, 0) = t * a.x * a.x + co;       T.at(0, 1) = t * a.x * a.y - s * a.z; T.at(0, 2) = t * a.x * a.z + s * a.y;
            T.at(1, 0) = t * a.x * a.y + s * a.z;  T.at(1, 1) = t * a.y * a.y + co;      T.at(1, 2) = t * a.y * a.z - s * a.x;
            T.at(2, 0) = t * a.x * a.z - s * a.y;  T.at(2, 1) = t * a.y * a.z + s * a.x; T.at(2, 2) = t * a.z * a.z + co;
        } else {
            continue;
        }
        M = M * T;
    }
    return M;
}

void walk(const xml::Node& n, const Mat4& parent, TPoseRef& out) {
    Mat4 W = parent * nodeTransform(n);
    if (n.get("type") == "JOINT") {
        std::string name = n.get("name");
        if (name.empty()) name = n.get("sid");
        if (name.empty()) name = n.get("id");
        out.joints.emplace_back(name, W);
    }
    for (const xml::Node* c : n.all("node")) walk(*c, W, out);
}

}  // namespace

TPoseRef loadTPoseRefDae(const std::string& path) {
    auto doc = xml::parseFile(path);
    TPoseRef r;
    r.name = std::filesystem::path(path).stem().string();
    r.source = path;
    std::vector<const xml::Node*> scenes;
    doc->findAll("visual_scene", scenes);
    for (const xml::Node* vs : scenes)
        for (const xml::Node* n : vs->all("node")) walk(*n, Mat4(), r);
    if (r.joints.empty()) throw FormatError(path + ": no joints (<node type=\"JOINT\">) found");
    return r;
}

float tPoseRefMatch(const Model& m, const TPoseRef& r) {
    if (m.bones.empty()) return 0;
    size_t hit = 0;
    for (const Bone& b : m.bones) if (r.find(b.name)) ++hit;
    return float(hit) / float(m.bones.size());
}

const TPoseRef* tPoseRefFor(const Model& m) {
    if (g_user && tPoseRefMatch(m, *g_user) >= 0.5f) return g_user.get();
    if (!g_builtin) return nullptr;
    const TPoseRef* best = nullptr;
    float bestScore = 0.9f;
    for (const TPoseRef& r : builtinTPoseRefs()) {
        float s = tPoseRefMatch(m, r);
        // the root joint carries the model's name: prefer that reference
        if (!m.bones.empty() && m.bones[0].name == r.name) s += 0.05f;
        if (s >= bestScore) { bestScore = s; best = &r; }
    }
    return best;
}

void setTPoseReference(std::shared_ptr<TPoseRef> ref) { g_user = std::move(ref); }
const TPoseRef* userTPoseReference() { return g_user.get(); }
void setBuiltinTPoseRefs(bool on) { g_builtin = on; }
bool builtinTPoseRefsEnabled() { return g_builtin; }

}  // namespace fv
