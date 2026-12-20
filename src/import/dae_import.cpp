// COLLADA 1.4 / 1.5 reader: node hierarchy (JOINT nodes become bones),
// <instance_controller> skins (bind shape, joints, inverse bind matrices,
// vertex weights), <instance_geometry> static meshes, triangles / polylist /
// polygons with VERTEX, NORMAL, TEXCOORD (any set) and COLOR inputs,
// profile_COMMON materials (diffuse texture or colour, transparency), and
// animations that target a node's <matrix> or its translate / rotate / scale
// elements. Z_UP and X_UP files are turned to Y-up.
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <set>

#include "import/import.h"
#include "util/binary.h"
#include "util/xml.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

using xml::Node;

struct Dae {
    std::unique_ptr<Node> doc;
    std::map<std::string, const Node*> ids;
    fs::path dir;
    void index(const Node& n) {
        auto* id = n.attr("id");
        if (id) ids[*id] = &n;
        for (auto& c : n.children) index(*c);
    }
    const Node* ref(const std::string& url) const {
        std::string k = !url.empty() && url[0] == '#' ? url.substr(1) : url;
        auto it = ids.find(k);
        return it == ids.end() ? nullptr : it->second;
    }
};

std::vector<float> floatsOf(const Node* source) {
    if (!source) return {};
    const Node* fa = source->child("float_array");
    return fa ? xml::floats(fa->text) : std::vector<float>{};
}
int strideOf(const Node* source) {
    if (!source) return 1;
    const Node* acc = source->find("accessor");
    int s = acc ? std::atoi(acc->get("stride").c_str()) : 1;
    return s > 0 ? s : 1;
}
std::vector<std::string> namesOf(const Node* source) {
    std::vector<std::string> r;
    if (!source) return r;
    const Node* na = source->child("Name_array");
    if (!na) na = source->child("IDREF_array");
    if (!na) return r;
    std::string cur;
    for (char c : na->text) {
        if (std::isspace(uint8_t(c))) { if (!cur.empty()) r.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if (!cur.empty()) r.push_back(cur);
    return r;
}
std::vector<int> ints(const std::string& t) {
    std::vector<int> r;
    const char* p = t.c_str();
    char* e = nullptr;
    for (;;) {
        while (*p && std::isspace(uint8_t(*p))) ++p;
        if (!*p) break;
        long v = std::strtol(p, &e, 10);
        if (e == p) { ++p; continue; }
        r.push_back(int(v));
        p = e;
    }
    return r;
}
Mat4 mat16(const std::vector<float>& v, size_t off = 0) {  // COLLADA matrices are row-major
    Mat4 m;
    if (v.size() < off + 16) return m;
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) m.at(r, c) = v[off + size_t(r * 4 + c)];
    return m;
}
Mat4 rotAxis(float x, float y, float z, float deg) {
    Vec3 a = normalize(Vec3(x, y, z));
    float t = deg * 3.14159265358979f / 180.f, s = std::sin(t), c = std::cos(t), k = 1 - c;
    Mat4 m;
    m.at(0, 0) = k * a.x * a.x + c;       m.at(0, 1) = k * a.x * a.y - s * a.z; m.at(0, 2) = k * a.x * a.z + s * a.y;
    m.at(1, 0) = k * a.x * a.y + s * a.z; m.at(1, 1) = k * a.y * a.y + c;       m.at(1, 2) = k * a.y * a.z - s * a.x;
    m.at(2, 0) = k * a.x * a.z - s * a.y; m.at(2, 1) = k * a.y * a.z + s * a.x; m.at(2, 2) = k * a.z * a.z + c;
    return m;
}

// a node's transform elements, in order, each with its sid and values
struct XformEl { std::string kind, sid; std::vector<float> v; };
std::vector<XformEl> xforms(const Node& n) {
    std::vector<XformEl> r;
    for (auto& c : n.children)
        if (c->name == "matrix" || c->name == "translate" || c->name == "rotate" || c->name == "scale" || c->name == "lookat" || c->name == "skew")
            r.push_back({c->name, c->get("sid"), xml::floats(c->text)});
    return r;
}
Mat4 compose(const std::vector<XformEl>& els) {
    Mat4 M;
    for (const XformEl& e : els) {
        Mat4 T;
        if (e.kind == "matrix") T = mat16(e.v);
        else if (e.kind == "translate" && e.v.size() >= 3) T = Mat4::translate({e.v[0], e.v[1], e.v[2]});
        else if (e.kind == "scale" && e.v.size() >= 3) T = Mat4::scale({e.v[0], e.v[1], e.v[2]});
        else if (e.kind == "rotate" && e.v.size() >= 4) T = rotAxis(e.v[0], e.v[1], e.v[2], e.v[3]);
        M = M * T;
    }
    return M;
}

std::string urlDecode(std::string s) {
    if (s.rfind("file://", 0) == 0) {
        s = s.substr(7);
        if (s.size() > 2 && s[0] == '/' && s[2] == ':') s = s.substr(1);  // file:///C:/...
    }
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(uint8_t(s[i + 1])) && std::isxdigit(uint8_t(s[i + 2]))) {
            r += char(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else r += s[i];
    }
    return r;
}

}  // namespace

void readDae(const std::string& path, ImportScene& s) {
    Dae d;
    d.doc = xml::parseFile(path);
    d.index(*d.doc);
    d.dir = fs::u8path(path).parent_path();
    s.container = "COLLADA";
    const Node* root = d.doc->find("COLLADA");
    if (!root) throw FormatError(path + " is not a COLLADA file");

    // ---- images and materials
    std::map<std::string, int> imageIndex;  // <image> id -> scene image
    auto imageFor = [&](const std::string& id) -> int {
        auto it = imageIndex.find(id);
        if (it != imageIndex.end()) return it->second;
        const Node* im = d.ref(id);
        int r = -1;
        if (im) {
            const Node* init = im->find("init_from");
            std::string file = init ? init->text : "";
            if (const Node* ref = init ? init->child("ref") : nullptr) file = ref->text;
            while (!file.empty() && std::isspace(uint8_t(file.back()))) file.pop_back();
            while (!file.empty() && std::isspace(uint8_t(file.front()))) file.erase(file.begin());
            file = urlDecode(file);
            IImage img;
            fs::path fp = fs::u8path(file);
            if (fp.is_relative()) fp = d.dir / fp;
            if (loadImageFile(fp.string(), img) || loadImageFile((d.dir / fp.filename()).string(), img)) {
                img.name = fs::u8path(file).stem().string();
                r = int(s.images.size());
                s.images.push_back(std::move(img));
            } else {
                s.notes.push_back("texture not found: " + file);
            }
        }
        imageIndex[id] = r;
        return r;
    };
    std::map<std::string, int> matIndex;  // <material> id -> scene material
    std::map<std::string, std::string> matTexcoord;  // material id -> texture's texcoord name
    auto materialFor = [&](const std::string& id) -> int {
        auto it = matIndex.find(id);
        if (it != matIndex.end()) return it->second;
        const Node* mat = d.ref(id);
        IMat im;
        im.name = mat ? (mat->get("name").empty() ? mat->get("id") : mat->get("name")) : id;
        const Node* ie = mat ? mat->find("instance_effect") : nullptr;
        const Node* fx = ie ? d.ref(ie->get("url")) : nullptr;
        if (fx) {
            const Node* tech = fx->find("technique");
            const Node* shading = nullptr;
            if (tech) for (const char* k : {"phong", "blinn", "lambert", "constant"}) if (!shading) shading = tech->child(k);
            if (shading) {
                im.unlit = shading->name == "constant";
                const Node* col = shading->child(im.unlit ? "emission" : "diffuse");
                if (col) {
                    if (const Node* c = col->child("color")) {
                        auto v = xml::floats(c->text);
                        if (v.size() >= 3) im.diffuse = {v[0], v[1], v[2], 1};
                    }
                    if (const Node* t = col->child("texture")) {
                        // sampler newparam -> surface newparam -> image (1.4), or the image id directly
                        std::string samp = t->get("texture");
                        std::string imgId = samp;
                        std::vector<const Node*> params;
                        fx->findAll("newparam", params);
                        for (const Node* p : params) {
                            if (p->get("sid") != samp) continue;
                            if (const Node* src = p->find("source")) {
                                std::string surf = src->text;
                                while (!surf.empty() && std::isspace(uint8_t(surf.back()))) surf.pop_back();
                                for (const Node* q : params)
                                    if (q->get("sid") == surf)
                                        if (const Node* init = q->find("init_from")) imgId = init->text;
                            } else if (const Node* inst = p->find("instance_image")) {
                                imgId = inst->get("url");
                            }
                            if (const Node* ws = p->find("wrap_s")) im.wrapS = ws->text.find("CLAMP") != std::string::npos ? 0 : ws->text.find("MIRROR") != std::string::npos ? 2 : 1;
                            if (const Node* wt = p->find("wrap_t")) im.wrapT = wt->text.find("CLAMP") != std::string::npos ? 0 : wt->text.find("MIRROR") != std::string::npos ? 2 : 1;
                        }
                        while (!imgId.empty() && std::isspace(uint8_t(imgId.back()))) imgId.pop_back();
                        im.image = imageFor(imgId);
                        matTexcoord[id] = t->get("texcoord");
                    }
                }
                if (const Node* sp = shading->child("specular"))
                    if (const Node* c = sp->child("color")) {
                        auto v = xml::floats(c->text);
                        if (v.size() >= 3) im.specular = {v[0], v[1], v[2], 1};
                    }
                if (const Node* sh = shading->child("shininess"))
                    if (const Node* f = sh->child("float")) im.shininess = float(std::atof(f->text.c_str()));
                if (const Node* tr = shading->child("transparency"))
                    if (const Node* f = tr->child("float")) {
                        float a = float(std::atof(f->text.c_str()));
                        const Node* tp = shading->child("transparent");
                        if (tp && tp->get("opaque") == "RGB_ZERO") a = 1 - a;
                        if (a < 0.999f && a > 0) { im.diffuse.w = a; im.blend = true; }
                        if (tp && tp->child("texture")) im.blend = true;
                    }
            }
            std::vector<const Node*> ds;
            fx->findAll("double_sided", ds);
        }
        int r = int(s.mats.size());
        s.mats.push_back(im);
        matIndex[id] = r;
        return r;
    };

    // ---- node hierarchy
    const Node* scene = nullptr;
    if (const Node* sc = root->child("scene"))
        if (const Node* ivs = sc->child("instance_visual_scene")) scene = d.ref(ivs->get("url"));
    if (!scene) scene = root->find("visual_scene");
    if (!scene) throw FormatError(path + ": no visual scene");

    struct NodeInfo { const Node* n; int parent; Mat4 local, world; };
    std::vector<NodeInfo> nodes;
    std::function<void(const Node&, int, const Mat4&)> walk = [&](const Node& n, int parent, const Mat4& pw) {
        NodeInfo ni{&n, parent, compose(xforms(n)), Mat4()};
        ni.world = pw * ni.local;
        int me = int(nodes.size());
        nodes.push_back(ni);
        for (const Node* c : n.all("node")) walk(*c, me, nodes[size_t(me)].world);
        for (const Node* in : n.all("instance_node"))
            if (const Node* t = d.ref(in->get("url"))) walk(*t, me, nodes[size_t(me)].world);
    };
    for (const Node* n : scene->all("node")) walk(*n, -1, Mat4());

    // bones: JOINT nodes, nodes a skin names as joints, and their ancestors
    std::vector<bool> isBone(nodes.size(), false);
    std::map<std::string, int> bySid, byId, byName;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const Node* n = nodes[i].n;
        if (!n->get("sid").empty()) bySid.emplace(n->get("sid"), int(i));
        if (!n->get("id").empty()) byId.emplace(n->get("id"), int(i));
        if (!n->get("name").empty()) byName.emplace(n->get("name"), int(i));
        if (n->get("type") == "JOINT") isBone[i] = true;
    }
    auto jointNode = [&](const std::string& j) -> int {
        for (auto* m : {&bySid, &byId, &byName}) { auto it = m->find(j); if (it != m->end()) return it->second; }
        return -1;
    };
    std::vector<const Node*> ctrls;
    root->findAll("controller", ctrls);
    for (const Node* c : ctrls)
        if (const Node* sk = c->child("skin"))
            if (const Node* ji = sk->find("joints"))
                for (const Node* in : ji->all("input"))
                    if (in->get("semantic") == "JOINT")
                        for (auto& j : namesOf(d.ref(in->get("source")))) { int k = jointNode(j); if (k >= 0) isBone[size_t(k)] = true; }
    for (size_t i = 0; i < nodes.size(); ++i)
        if (isBone[i]) for (int p = nodes[i].parent; p >= 0; p = nodes[size_t(p)].parent) isBone[size_t(p)] = true;
    std::vector<int> boneOf(nodes.size(), -1);
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (!isBone[i]) continue;
        IBone b;
        const Node* n = nodes[i].n;
        b.name = !n->get("name").empty() ? n->get("name") : !n->get("sid").empty() ? n->get("sid") : n->get("id");
        int p = nodes[i].parent;
        b.parent = p >= 0 ? boneOf[size_t(p)] : -1;
        // a bone's parent chain may pass through non-bone nodes only above the skeleton root
        b.local = p >= 0 && boneOf[size_t(p)] < 0 ? nodes[size_t(p)].world * nodes[i].local : nodes[i].local;
        boneOf[i] = int(s.bones.size());
        s.bones.push_back(b);
    }

    // ---- geometry
    auto readGeometry = [&](const Node* geo, const Node* bindMaterial, const Mat4& M, const std::vector<std::vector<std::pair<int, float>>>* weights,
                            const std::string& meshName) {
        const Node* mesh = geo ? geo->child("mesh") : nullptr;
        if (!mesh) return;
        const Node* verts = mesh->child("vertices");
        std::string posSrc;
        std::vector<std::pair<std::string, std::string>> vertInputs;  // semantic, source in <vertices>
        if (verts)
            for (const Node* in : verts->all("input")) {
                if (in->get("semantic") == "POSITION") posSrc = in->get("source");
                else vertInputs.emplace_back(in->get("semantic"), in->get("source"));
            }
        std::vector<float> P = floatsOf(d.ref(posSrc));
        int pStride = strideOf(d.ref(posSrc));
        // symbol -> material
        std::map<std::string, std::pair<std::string, std::map<std::string, int>>> symbols;  // symbol -> (material id, texcoord name -> set)
        if (bindMaterial) {
            std::vector<const Node*> ims;
            bindMaterial->findAll("instance_material", ims);
            for (const Node* im : ims) {
                auto& e = symbols[im->get("symbol")];
                e.first = im->get("target");
                for (const Node* bvi : im->all("bind_vertex_input"))
                    e.second[bvi->get("semantic")] = std::atoi(bvi->get("input_set").c_str());
            }
        }
        for (auto& prim : mesh->children) {
            const std::string& kind = prim->name;
            if (kind != "triangles" && kind != "polylist" && kind != "polygons" && kind != "trifans" && kind != "tristrips") continue;
            struct In { std::string sem, src; int off, set; std::vector<float> data; int stride; };
            std::vector<In> ins;
            int maxOff = 0;
            for (const Node* in : prim->all("input")) {
                In x{in->get("semantic"), in->get("source"), std::atoi(in->get("offset").c_str()),
                     in->attr("set") ? std::atoi(in->get("set").c_str()) : 0, {}, 1};
                if (x.sem != "VERTEX") { x.data = floatsOf(d.ref(x.src)); x.stride = strideOf(d.ref(x.src)); }
                maxOff = std::max(maxOff, x.off);
                ins.push_back(x);
            }
            int vertOff = -1;
            for (auto& x : ins) if (x.sem == "VERTEX") vertOff = x.off;
            if (vertOff < 0) continue;
            // inputs given inside <vertices> share the position index
            for (auto& [sem, src] : vertInputs) {
                In x{sem, src, vertOff, 0, floatsOf(d.ref(src)), strideOf(d.ref(src))};
                ins.push_back(x);
            }
            int step = maxOff + 1;
            // polygons -> triangle fans of index tuples
            std::vector<std::vector<int>> polys;
            if (kind == "triangles") {
                std::vector<int> p;
                for (const Node* pn : prim->all("p")) { auto v = ints(pn->text); p.insert(p.end(), v.begin(), v.end()); }
                for (size_t i = 0; i + size_t(step) * 3 <= p.size(); i += size_t(step) * 3) polys.emplace_back(p.begin() + long(i), p.begin() + long(i + size_t(step) * 3));
            } else if (kind == "polylist") {
                auto vc = ints(prim->child("vcount") ? prim->child("vcount")->text : "");
                auto p = ints(prim->child("p") ? prim->child("p")->text : "");
                size_t o = 0;
                for (int c : vc) {
                    if (o + size_t(c * step) > p.size()) break;
                    polys.emplace_back(p.begin() + long(o), p.begin() + long(o + size_t(c * step)));
                    o += size_t(c * step);
                }
            } else {  // polygons / trifans / tristrips: one <p> each
                for (const Node* pn : prim->all("p")) {
                    auto p = ints(pn->text);
                    if (kind == "tristrips") {
                        size_t n = p.size() / size_t(step);
                        for (size_t k = 0; k + 2 < n; ++k) {
                            std::vector<int> t;
                            size_t a = k, b = k + 1, c = k + 2;
                            if (k & 1) std::swap(b, c);
                            for (size_t q : {a, b, c}) t.insert(t.end(), p.begin() + long(q * size_t(step)), p.begin() + long((q + 1) * size_t(step)));
                            polys.push_back(t);
                        }
                    } else polys.push_back(p);
                }
            }
            IMesh me;
            me.name = meshName;
            std::string sym = prim->get("material");
            std::string matId = symbols.count(sym) ? symbols[sym].first : sym;
            if (!matId.empty() && d.ref(matId)) {
                me.material = materialFor(matId);
                // the texture's texcoord name bound to a TEXCOORD set
                auto tc = matTexcoord.find(matId[0] == '#' ? matId.substr(1) : matId);
                if (tc == matTexcoord.end()) tc = matTexcoord.find(matId);
                if (tc != matTexcoord.end() && symbols.count(sym) && symbols[sym].second.count(tc->second))
                    s.mats[size_t(me.material)].uvSet = symbols[sym].second[tc->second];
            }
            std::map<std::vector<int>, uint32_t> dedupe;
            std::vector<int> uvSets;
            for (auto& x : ins) if (x.sem == "TEXCOORD") uvSets.push_back(x.set);
            std::sort(uvSets.begin(), uvSets.end());
            uvSets.erase(std::unique(uvSets.begin(), uvSets.end()), uvSets.end());
            me.uvCount = std::max(1, std::min(4, int(uvSets.size())));
            me.hasNormals = false;
            Mat4 N = M.inverse();
            auto corner = [&](const std::vector<int>& poly, size_t c) -> uint32_t {
                std::vector<int> key(poly.begin() + long(c * size_t(step)), poly.begin() + long((c + 1) * size_t(step)));
                auto it = dedupe.find(key);
                if (it != dedupe.end()) return it->second;
                IVert v;
                int pi = key[size_t(vertOff)];
                if (pi >= 0 && size_t(pi * pStride + 2) < P.size()) v.p = M.point({P[size_t(pi * pStride)], P[size_t(pi * pStride + 1)], P[size_t(pi * pStride + 2)]});
                for (auto& x : ins) {
                    if (x.sem == "VERTEX") continue;
                    int idx = key[size_t(x.off)];
                    size_t b = size_t(idx) * size_t(x.stride);
                    if (idx < 0 || b >= x.data.size()) continue;
                    auto at = [&](size_t k) { return b + k < x.data.size() ? x.data[b + k] : 0.f; };
                    if (x.sem == "NORMAL") {
                        Vec3 n{at(0), at(1), at(2)};
                        v.n = normalize(Vec3(N.at(0, 0) * n.x + N.at(1, 0) * n.y + N.at(2, 0) * n.z, N.at(0, 1) * n.x + N.at(1, 1) * n.y + N.at(2, 1) * n.z,
                                             N.at(0, 2) * n.x + N.at(1, 2) * n.y + N.at(2, 2) * n.z));
                        me.hasNormals = true;
                    } else if (x.sem == "TEXCOORD") {
                        size_t k = size_t(std::find(uvSets.begin(), uvSets.end(), x.set) - uvSets.begin());
                        if (k < 4) v.uv[k] = {at(0), 1.f - at(1)};
                    } else if (x.sem == "COLOR") {
                        v.col = {at(0), at(1), at(2), x.stride >= 4 ? at(3) : 1.f};
                        me.hasColor = true;
                    }
                }
                if (weights && pi >= 0 && size_t(pi) < weights->size()) v.w = (*weights)[size_t(pi)];
                uint32_t r = uint32_t(me.v.size());
                me.v.push_back(v);
                dedupe[key] = r;
                return r;
            };
            for (auto& poly : polys) {
                size_t n = poly.size() / size_t(step);
                if (n < 3) continue;
                uint32_t a = corner(poly, 0);
                for (size_t k = 1; k + 1 < n; ++k) {
                    uint32_t b = corner(poly, k), c = corner(poly, k + 1);
                    me.tri.insert(me.tri.end(), {a, b, c});
                }
            }
            if (!me.tri.empty()) s.meshes.push_back(std::move(me));
        }
    };

    for (size_t i = 0; i < nodes.size(); ++i) {
        const Node* n = nodes[i].n;
        std::string nodeName = !n->get("name").empty() ? n->get("name") : n->get("id");
        for (const Node* ig : n->all("instance_geometry")) {
            // static mesh: baked into world space, attached to its node if that is a bone
            const Node* geo = d.ref(ig->get("url"));
            std::vector<std::vector<std::pair<int, float>>> w;
            size_t before = s.meshes.size();
            readGeometry(geo, ig->child("bind_material"), nodes[i].world, nullptr, nodeName);
            int bone = boneOf[i];
            for (int p = nodes[i].parent; bone < 0 && p >= 0; p = nodes[size_t(p)].parent) bone = boneOf[size_t(p)];
            if (bone >= 0)
                for (size_t k = before; k < s.meshes.size(); ++k) for (IVert& v : s.meshes[k].v) v.w = {{bone, 1.f}};
        }
        for (const Node* ic : n->all("instance_controller")) {
            const Node* ctrl = d.ref(ic->get("url"));
            const Node* sk = ctrl ? ctrl->child("skin") : nullptr;
            if (!sk) {
                if (ctrl && ctrl->child("morph")) s.notes.push_back(nodeName + ": morph controllers are not read");
                continue;
            }
            const Node* geo = d.ref(sk->get("source"));
            Mat4 bsm;
            if (const Node* b = sk->child("bind_shape_matrix")) bsm = mat16(xml::floats(b->text));
            std::vector<std::string> jn;
            std::vector<float> ibm;
            if (const Node* ji = sk->child("joints"))
                for (const Node* in : ji->all("input")) {
                    if (in->get("semantic") == "JOINT") jn = namesOf(d.ref(in->get("source")));
                    if (in->get("semantic") == "INV_BIND_MATRIX") ibm = floatsOf(d.ref(in->get("source")));
                }
            std::vector<int> jb(jn.size(), -1);
            for (size_t k = 0; k < jn.size(); ++k) {
                int nd = jointNode(jn[k]);
                jb[k] = nd >= 0 ? boneOf[size_t(nd)] : -1;
                if (jb[k] >= 0 && ibm.size() >= (k + 1) * 16 && !s.bones[size_t(jb[k])].hasBind) {
                    s.bones[size_t(jb[k])].hasBind = true;
                    s.bones[size_t(jb[k])].bindWorld = mat16(ibm, k * 16).inverse();
                }
            }
            std::vector<std::vector<std::pair<int, float>>> w;
            if (const Node* vw = sk->child("vertex_weights")) {
                int jOff = 0, wOff = 1;
                std::vector<float> wdata;
                int maxOff = 0;
                for (const Node* in : vw->all("input")) {
                    int off = std::atoi(in->get("offset").c_str());
                    maxOff = std::max(maxOff, off);
                    if (in->get("semantic") == "JOINT") jOff = off;
                    if (in->get("semantic") == "WEIGHT") { wOff = off; wdata = floatsOf(d.ref(in->get("source"))); }
                }
                auto vc = ints(vw->child("vcount") ? vw->child("vcount")->text : "");
                auto v = ints(vw->child("v") ? vw->child("v")->text : "");
                size_t o = 0;
                int step = maxOff + 1;
                for (int c : vc) {
                    std::vector<std::pair<int, float>> e;
                    for (int k = 0; k < c && o + size_t(step) <= v.size(); ++k, o += size_t(step)) {
                        int j = v[o + size_t(jOff)], wi = v[o + size_t(wOff)];
                        float wt = wi >= 0 && size_t(wi) < wdata.size() ? wdata[size_t(wi)] : 0.f;
                        if (j >= 0 && size_t(j) < jb.size() && jb[size_t(j)] >= 0) e.emplace_back(jb[size_t(j)], wt);
                    }
                    w.push_back(e);
                }
            }
            readGeometry(geo, ic->child("bind_material"), bsm, &w, nodeName);
        }
    }

    // ---- animations: per bone, sampled from its node's transform elements
    std::vector<const Node*> channels;
    root->findAll("channel", channels);
    if (!channels.empty() && !s.bones.empty()) {
        struct Ch { int node; std::string target; std::vector<float> t, v; int stride; std::string member; };
        std::vector<Ch> chs;
        float tMax = 0, dtMin = 1e9f;
        for (const Node* ch : channels) {
            std::string tgt = ch->get("target");
            size_t slash = tgt.find('/');
            if (slash == std::string::npos) continue;
            int nd = -1;
            auto it = byId.find(tgt.substr(0, slash));
            if (it != byId.end()) nd = it->second;
            if (nd < 0 || boneOf[size_t(nd)] < 0) continue;
            std::string rest = tgt.substr(slash + 1), member;
            size_t dot = rest.find_first_of(".(");
            if (dot != std::string::npos) { member = rest.substr(dot); rest = rest.substr(0, dot); }
            const Node* smp = d.ref(ch->get("source"));
            if (!smp) continue;
            std::vector<float> in, out;
            int stride = 1;
            for (const Node* i : smp->all("input")) {
                if (i->get("semantic") == "INPUT") in = floatsOf(d.ref(i->get("source")));
                if (i->get("semantic") == "OUTPUT") { out = floatsOf(d.ref(i->get("source"))); stride = strideOf(d.ref(i->get("source"))); }
            }
            if (in.empty() || out.size() < in.size()) continue;
            if (stride == 1 && out.size() >= in.size() * 16 && rest != "" && member.empty()) stride = int(out.size() / in.size());
            for (size_t k = 1; k < in.size(); ++k) if (in[k] - in[k - 1] > 1e-5f) dtMin = std::min(dtMin, in[k] - in[k - 1]);
            tMax = std::max(tMax, in.back());
            chs.push_back({nd, rest, in, out, stride, member});
        }
        if (!chs.empty()) {
            float fps = dtMin < 1e8f ? std::round(1.f / dtMin) : 30.f;
            if (fps < 1 || fps > 240) fps = 30;
            IAnim a;
            a.name = fs::u8path(path).stem().string();
            if (const Node* clip = root->find("animation_clip")) if (!clip->get("name").empty()) a.name = clip->get("name");
            a.fps = fps;
            a.frames = int(std::round(tMax * fps)) + 1;
            a.local.assign(s.bones.size(), {});
            auto sample = [](const Ch& c, float t, std::vector<float>& outv) {
                size_t n = c.t.size(), st = size_t(c.stride);
                outv.assign(st, 0);
                if (t <= c.t[0]) { for (size_t k = 0; k < st; ++k) outv[k] = c.v[k]; return; }
                if (t >= c.t[n - 1]) { for (size_t k = 0; k < st; ++k) outv[k] = c.v[(n - 1) * st + k]; return; }
                size_t i = size_t(std::upper_bound(c.t.begin(), c.t.end(), t) - c.t.begin()) - 1;
                float u = (t - c.t[i]) / std::max(1e-9f, c.t[i + 1] - c.t[i]);
                for (size_t k = 0; k < st; ++k) outv[k] = c.v[i * st + k] * (1 - u) + c.v[(i + 1) * st + k] * u;
            };
            std::set<int> animatedNodes;
            for (auto& c : chs) animatedNodes.insert(c.node);
            for (int nd : animatedNodes) {
                std::vector<XformEl> base = xforms(*nodes[size_t(nd)].n);
                int b = boneOf[size_t(nd)];
                const Mat4 pre = nodes[size_t(nd)].parent >= 0 && boneOf[size_t(nodes[size_t(nd)].parent)] < 0 ? nodes[size_t(nodes[size_t(nd)].parent)].world : Mat4();
                for (int f = 0; f < a.frames; ++f) {
                    float t = float(f) / fps;
                    std::vector<XformEl> els = base;
                    std::vector<float> v;
                    for (auto& c : chs) {
                        if (c.node != nd) continue;
                        sample(c, t, v);
                        for (XformEl& e : els) {
                            if (e.sid != c.target && !(c.target == "transform" && e.kind == "matrix" && e.sid.empty())) continue;
                            if (c.member.empty()) { e.v = v; if (e.v.size() < 16 && e.kind == "matrix") e.v.resize(16); }
                            else if (!v.empty()) {
                                static const std::map<std::string, int> comp = {{".X", 0}, {".Y", 1}, {".Z", 2}, {".ANGLE", 3}, {"(0)", 0}, {"(1)", 1}, {"(2)", 2}, {"(3)", 3}};
                                auto it = comp.find(c.member);
                                if (it != comp.end() && size_t(it->second) < e.v.size()) e.v[size_t(it->second)] = v[0];
                            }
                        }
                    }
                    a.local[size_t(b)].push_back(pre * compose(els));
                }
            }
            s.anims.push_back(std::move(a));
        }
    }

    // ---- up axis
    std::string up = "Y_UP";
    if (const Node* ax = root->find("up_axis")) up = ax->text;
    if (up.find("Z_UP") != std::string::npos) {
        Mat4 A;  // (x, y, z) -> (x, z, -y)
        A.at(1, 1) = 0; A.at(1, 2) = 1;
        A.at(2, 1) = -1; A.at(2, 2) = 0;
        transformScene(s, A);
        s.notes.push_back("Z-up file turned to Y-up");
    } else if (up.find("X_UP") != std::string::npos) {
        Mat4 A;  // (x, y, z) -> (-y, x, z)
        A.at(0, 0) = 0; A.at(0, 1) = -1;
        A.at(1, 0) = 1; A.at(1, 1) = 0;
        transformScene(s, A);
        s.notes.push_back("X-up file turned to Y-up");
    }
}

}  // namespace fv
