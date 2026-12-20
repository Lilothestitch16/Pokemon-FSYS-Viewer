// Valve SMD reader: reference SMDs (nodes, skeleton time 0, triangles) and
// animation SMDs (nodes, one skeleton block per frame). SMD is Z-up by
// convention; the scene is turned to Y-up.
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include "import/import.h"
#include "util/binary.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

Mat4 smdLocal(const float* v) {  // px py pz rx ry rz, R = Rz Ry Rx
    return Mat4::translate({v[0], v[1], v[2]}) * Mat4::rotateXYZ({v[3], v[4], v[5]});
}

struct SmdFile {
    std::vector<std::pair<std::string, int>> nodes;          // name, parent
    std::map<int, std::map<int, std::array<float, 6>>> frames;  // time -> bone -> values
    std::vector<std::string> triangles;                      // raw lines
};

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

SmdFile parse(const std::string& path) {
    std::ifstream f(fs::u8path(path));
    if (!f) throw FormatError("cannot open " + path);
    SmdFile out;
    std::string line, section;
    int time = 0, ln = 0;
    bool sawVersion = false;
    while (std::getline(f, line)) {
        ++ln;
        std::string t = trim(line);
        if (t.empty() || t.rfind("//", 0) == 0) continue;
        if (section.empty()) {
            if (t.rfind("version", 0) == 0) { sawVersion = true; continue; }
            if (t == "nodes" || t == "skeleton" || t == "triangles" || t == "vertexanimation") { section = t; continue; }
            throw FormatError(path + ":" + std::to_string(ln) + ": unexpected '" + t + "'");
        }
        if (t == "end") { section.clear(); continue; }
        if (section == "nodes") {
            size_t q1 = t.find('"'), q2 = t.find('"', q1 + 1);
            if (q1 == std::string::npos || q2 == std::string::npos) throw FormatError(path + ":" + std::to_string(ln) + ": bad node line");
            int id = std::stoi(t.substr(0, q1));
            if (id != int(out.nodes.size())) throw FormatError(path + ": node ids must count up from 0");
            out.nodes.emplace_back(t.substr(q1 + 1, q2 - q1 - 1), std::stoi(t.substr(q2 + 1)));
        } else if (section == "skeleton") {
            if (t.rfind("time", 0) == 0) { time = std::stoi(t.substr(4)); continue; }
            std::istringstream ss(t);
            int id;
            std::array<float, 6> v{};
            ss >> id;
            for (float& x : v) ss >> x;
            if (!ss) throw FormatError(path + ":" + std::to_string(ln) + ": bad skeleton line");
            out.frames[time][id] = v;
        } else if (section == "triangles") {
            out.triangles.push_back(t);
        }
    }
    if (!sawVersion || out.nodes.empty()) throw FormatError(path + " is not an SMD file (no version / nodes)");
    return out;
}

}  // namespace

void readSmd(const std::string& path, ImportScene& s) {
    SmdFile f = parse(path);
    s.container = "Valve SMD";
    if (f.frames.empty()) throw FormatError(path + ": no skeleton");
    const auto& ref = f.frames.begin()->second;
    for (auto& [name, parent] : f.nodes) {
        IBone b;
        b.name = name;
        b.parent = parent;
        s.bones.push_back(b);
    }
    for (size_t i = 0; i < s.bones.size(); ++i) {
        auto it = ref.find(int(i));
        if (it != ref.end()) s.bones[i].local = smdLocal(it->second.data());
    }
    std::vector<Mat4> rw = restWorld(s);
    for (size_t i = 0; i < s.bones.size(); ++i) { s.bones[i].hasBind = true; s.bones[i].bindWorld = rw[i]; }

    // triangles: a material line and three vertex lines; one mesh per material
    std::map<std::string, int> meshOf;
    std::vector<std::map<std::string, uint32_t>> dedupe;
    fs::path dir = fs::u8path(path).parent_path();
    std::string stem = fs::u8path(path).stem().string();
    if (f.triangles.size() % 4) s.notes.push_back("the triangle list ends with an incomplete triangle; it was skipped");
    for (size_t k = 0; k + 3 < f.triangles.size(); k += 4) {
        const std::string& mat = f.triangles[k];
        auto it = meshOf.find(mat);
        if (it == meshOf.end()) {
            IMesh me;
            me.name = mat;
            me.material = int(s.mats.size());
            IMat im;
            im.name = mat;
            // texture: the material name as a file, or <stem>_textures/<material>.png
            IImage img;
            std::string base = fs::path(mat).stem().string();
            for (fs::path cand : {dir / mat, dir / (mat + ".png"), dir / (base + ".png"), dir / (stem + "_textures") / (mat + ".png"),
                                  dir / (stem + "_textures") / (base + ".png"),
                                  dir / (stem + "_textures") / mat, dir / (base + ".tga"), dir / (base + ".bmp")}) {
                if (loadImageFile(cand.string(), img)) {
                    img.name = base;
                    im.image = int(s.images.size());
                    s.images.push_back(std::move(img));
                    break;
                }
            }
            s.mats.push_back(im);
            it = meshOf.emplace(mat, int(s.meshes.size())).first;
            s.meshes.push_back(std::move(me));
            dedupe.emplace_back();
        }
        IMesh& me = s.meshes[size_t(it->second)];
        uint32_t idx[3];
        for (int c = 0; c < 3; ++c) {
            const std::string& l = f.triangles[k + 1 + size_t(c)];
            auto d = dedupe[size_t(it->second)].find(l);
            if (d != dedupe[size_t(it->second)].end()) { idx[c] = d->second; continue; }
            std::istringstream ss(l);
            int parent;
            IVert v;
            ss >> parent >> v.p.x >> v.p.y >> v.p.z >> v.n.x >> v.n.y >> v.n.z >> v.uv[0].x >> v.uv[0].y;
            if (!ss) throw FormatError(path + ": bad vertex line: " + l);
            v.uv[0].y = 1.f - v.uv[0].y;
            int links = 0;
            if (ss >> links) {
                for (int j = 0; j < links; ++j) {
                    int b;
                    float w;
                    if (!(ss >> b >> w)) break;
                    v.w.emplace_back(b, w);
                }
            }
            if (v.w.empty()) v.w.emplace_back(parent, 1.f);
            idx[c] = uint32_t(me.v.size());
            dedupe[size_t(it->second)][l] = idx[c];
            me.v.push_back(v);
        }
        me.tri.insert(me.tri.end(), {idx[0], idx[1], idx[2]});
    }
    if (s.meshes.empty()) s.notes.push_back("no triangles: this looks like an animation SMD; open the reference SMD instead");

    // Source SMDs are Z-up: (x, y, z) -> (x, z, -y)
    Mat4 A;
    A.at(1, 1) = 0; A.at(1, 2) = 1;
    A.at(2, 1) = -1; A.at(2, 2) = 0;
    transformScene(s, A);
    s.notes.push_back("SMD read as Z-up (Source convention) and turned to Y-up");
}

void readSmdAnimation(const std::string& path, ImportScene& s, const std::string& name) {
    SmdFile f = parse(path);
    if (f.frames.empty()) throw FormatError(path + ": no skeleton frames");
    // map the file's nodes onto the scene's bones by name
    std::vector<int> map(f.nodes.size(), -1);
    for (size_t i = 0; i < f.nodes.size(); ++i)
        for (size_t b = 0; b < s.bones.size(); ++b) if (s.bones[b].name == f.nodes[i].first) map[i] = int(b);
    Mat4 A;
    A.at(1, 1) = 0; A.at(1, 2) = 1;
    A.at(2, 1) = -1; A.at(2, 2) = 0;
    IAnim a;
    a.name = name;
    a.fps = 30;
    int first = f.frames.begin()->first, last = f.frames.rbegin()->first;
    a.frames = last - first + 1;
    a.local.assign(s.bones.size(), {});
    std::vector<std::array<float, 6>> cur(f.nodes.size());
    std::vector<bool> have(f.nodes.size(), false);
    for (int t = first; t <= last; ++t) {
        auto fit = f.frames.find(t);
        if (fit != f.frames.end())
            for (auto& [id, v] : fit->second) if (id >= 0 && size_t(id) < cur.size()) { cur[size_t(id)] = v; have[size_t(id)] = true; }
        for (size_t i = 0; i < f.nodes.size(); ++i) {
            if (map[i] < 0 || !have[i]) continue;
            Mat4 l = smdLocal(cur[i].data());
            if (s.bones[size_t(map[i])].parent < 0) l = A * l;
            auto& track = a.local[size_t(map[i])];
            if (track.empty() && t > first) track.assign(size_t(t - first), l);  // bone first keyed late
            track.push_back(l);
        }
    }
    s.anims.push_back(std::move(a));
}

}  // namespace fv
