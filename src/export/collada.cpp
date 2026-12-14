// COLLADA 1.4.1 writer.
//
// Layout of a written file:
//   library_images      one <image> per texture (<stem>_textures/<name>.png)
//   library_effects     profile_COMMON phong (lambert-free), diffuse = the
//                       material's base texture (or colour), transparency for
//                       XLU materials, <constant> for unlit PBR materials
//   library_materials   one per material
//   library_geometries  one per mesh: POSITION, NORMAL, TEXCOORD sets 0..n-1
//                       (V flipped to the COLLADA convention), COLOR; the
//                       triangles are counter-clockwise
//   library_controllers one <skin> per mesh: identity bind shape, every bone as
//                       a joint, inverse bind matrices of the T-pose, weights
//   library_animations  one baked float4x4 channel per joint (LINEAR, every frame)
//   library_visual_scenes joint hierarchy (<matrix sid="transform">) and one
//                       node per mesh with an <instance_controller>
// Units: game units (1 unit = 1 "meter" in <asset>), Y up.
#include "export/collada.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#include "scene/tpose_ref.h"
#include "util/binary.h"
#include "util/image_io.h"
#include "util/xml.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

std::string idSafe(const std::string& s) {
    std::string r;
    for (char c : s) r += (std::isalnum(uint8_t(c)) || c == '_' || c == '-' || c == '.') ? c : '_';
    if (r.empty() || std::isdigit(uint8_t(r[0])) || r[0] == '-' || r[0] == '.') r = "_" + r;
    return r;
}
std::string fileSafe(const std::string& s) {
    std::string r;
    for (char c : s) r += (std::isalnum(uint8_t(c)) || c == '_' || c == '-' || c == '.') ? c : '_';
    return r.empty() ? "unnamed" : r;
}

struct Unique {
    std::set<std::string> used;
    std::string operator()(std::string s) {
        std::string b = s;
        for (int i = 2; used.count(s); ++i) s = b + "_" + std::to_string(i);
        used.insert(s);
        return s;
    }
};

void num(std::string& o, float v) {
    if (!std::isfinite(v)) v = 0;
    char b[32];
    std::snprintf(b, sizeof b, "%.7g", double(v));
    o += b;
}
void mat(std::string& o, const Mat4& m) {
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) { if (r || c) o += ' '; num(o, m.at(r, c)); }
}
Mat4 scaled(Mat4 m, float s) {
    for (int r = 0; r < 3; ++r) m.at(r, 3) *= s;
    return m;
}

// The texture layer standing for the material's colour (first UV-mapped layer that sets colour).
const TexLayer* baseLayer(const Material& mt) {
    for (const TexLayer& l : mt.layers)
        if (l.image >= 0 && l.coordType == COORD_UV && l.colorOp != COP_NONE) return &l;
    return nullptr;
}

struct Ctx {
    const Model& m;
    DaeOptions opt;
    std::vector<std::string> boneSid, boneId, imgFile, imgId, matId, meshId;
    Pose bind, nodes;
    std::string texDir;  // relative to the .dae
};

std::string header() {
    return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
           "<COLLADA xmlns=\"http://www.collada.org/2005/11/COLLADASchema\" version=\"1.4.1\">\n"
           "  <asset>\n    <contributor><authoring_tool>fsysview</authoring_tool></contributor>\n"
           "    <unit name=\"meter\" meter=\"1\"/>\n    <up_axis>Y_UP</up_axis>\n  </asset>\n";
}

void writeImages(std::string& o, const Ctx& c) {
    o += "  <library_images>\n";
    for (size_t i = 0; i < c.m.images.size(); ++i)
        o += "    <image id=\"" + c.imgId[i] + "\" name=\"" + xml::escape(c.m.images[i].name) + "\"><init_from>" +
             xml::escape(c.texDir + "/" + c.imgFile[i]) + "</init_from></image>\n";
    o += "  </library_images>\n";
}

void colorEl(std::string& o, const char* tag, const Vec4& v, float a = 1) {
    o += std::string("          <") + tag + "><color>";
    num(o, v.x); o += ' '; num(o, v.y); o += ' '; num(o, v.z); o += ' '; num(o, a);
    o += std::string("</color></") + tag + ">\n";
}

void writeEffects(std::string& o, const Ctx& c) {
    o += "  <library_effects>\n";
    for (size_t i = 0; i < c.m.materials.size(); ++i) {
        const Material& mt = c.m.materials[i];
        const TexLayer* bl = baseLayer(mt);
        std::string id = c.matId[i];
        o += "    <effect id=\"" + id + "-fx\" name=\"" + xml::escape(mt.name) + "\">\n      <profile_COMMON>\n";
        std::string tex;
        if (bl) {
            std::string img = c.imgId[size_t(bl->image)];
            static const char* wrap[] = {"CLAMP", "WRAP", "MIRROR"};
            o += "        <newparam sid=\"" + img + "-surface\"><surface type=\"2D\"><init_from>" + img + "</init_from></surface></newparam>\n";
            o += "        <newparam sid=\"" + img + "-sampler\"><sampler2D><source>" + img + "-surface</source><wrap_s>" +
                 wrap[std::clamp(bl->wrapS, 0, 2)] + "</wrap_s><wrap_t>" + wrap[std::clamp(bl->wrapT, 0, 2)] +
                 "</wrap_t><minfilter>LINEAR_MIPMAP_LINEAR</minfilter><magfilter>LINEAR</magfilter></sampler2D></newparam>\n";
            tex = "<texture texture=\"" + img + "-sampler\" texcoord=\"UVSET" + std::to_string(bl->uvSet) + "\"/>";
        }
        bool unlit = mt.sdr.valid && !mt.lighting;
        o += "        <technique sid=\"common\">\n";
        o += unlit ? "          <constant>\n" : "          <phong>\n";
        if (unlit) {
            if (bl) o += "          <emission>" + tex + "</emission>\n";
            else colorEl(o, "emission", mt.diffuse);
        } else {
            colorEl(o, "ambient", mt.ambient);
            if (bl) o += "          <diffuse>" + tex + "</diffuse>\n";
            else colorEl(o, "diffuse", mt.diffuse);
            colorEl(o, "specular", mt.useSpecular || mt.sdr.valid ? mt.specular : Vec4(0, 0, 0, 1));
            o += "          <shininess><float>";
            num(o, mt.shininess);
            o += "</float></shininess>\n";
        }
        float a = std::clamp(mt.alpha, 0.f, 1.f);
        if (mt.xlu && bl) o += "          <transparent opaque=\"A_ONE\">" + tex + "</transparent>\n";
        o += "          <transparency><float>";
        num(o, a);
        o += "</float></transparency>\n";
        o += unlit ? "          </constant>\n" : "          </phong>\n";
        o += "        </technique>\n";
        bool doubleSided = false;
        for (const Mesh& me : c.m.meshes) if (me.material == int(i) && me.cull == 0) doubleSided = true;
        if (doubleSided)
            o += "        <extra><technique profile=\"GOOGLEEARTH\"><double_sided>1</double_sided></technique>"
                 "<technique profile=\"MAX3D\"><double_sided>1</double_sided></technique></extra>\n";
        o += "      </profile_COMMON>\n";
        if (doubleSided) o += "      <extra><technique profile=\"MAX3D\"><double_sided>1</double_sided></technique></extra>\n";
        o += "    </effect>\n";
    }
    o += "  </library_effects>\n  <library_materials>\n";
    for (size_t i = 0; i < c.m.materials.size(); ++i)
        o += "    <material id=\"" + c.matId[i] + "\" name=\"" + xml::escape(c.m.materials[i].name) +
             "\"><instance_effect url=\"#" + c.matId[i] + "-fx\"/></material>\n";
    o += "  </library_materials>\n";
}

void floatSource(std::string& o, const std::string& id, const std::vector<float>& v, int stride,
                 const std::vector<const char*>& params, const char* type = "float") {
    o += "        <source id=\"" + id + "\">\n          <float_array id=\"" + id + "-array\" count=\"" + std::to_string(v.size()) + "\">";
    for (size_t i = 0; i < v.size(); ++i) { if (i) o += ' '; num(o, v[i]); }
    o += "</float_array>\n          <technique_common><accessor source=\"#" + id + "-array\" count=\"" +
         std::to_string(v.size() / size_t(stride)) + "\" stride=\"" + std::to_string(stride) + "\">";
    for (const char* p : params) o += std::string("<param name=\"") + p + "\" type=\"" + type + "\"/>";
    o += "</accessor></technique_common>\n        </source>\n";
}

void writeGeometries(std::string& o, const Ctx& c) {
    o += "  <library_geometries>\n";
    std::vector<Vec3> pos, nrm;
    for (size_t mi = 0; mi < c.m.meshes.size(); ++mi) {
        const Mesh& me = c.m.meshes[mi];
        skinMesh(c.m, me, c.bind, pos, nrm);
        std::string id = c.meshId[mi];
        o += "    <geometry id=\"" + id + "-geo\" name=\"" + xml::escape(me.name) + "\">\n      <mesh>\n";
        std::vector<float> v;
        for (auto& p : pos) { v.push_back(p.x * c.opt.scale); v.push_back(p.y * c.opt.scale); v.push_back(p.z * c.opt.scale); }
        floatSource(o, id + "-pos", v, 3, {"X", "Y", "Z"});
        v.clear();
        for (auto& n0 : nrm) { Vec3 n = normalize(n0); v.push_back(n.x); v.push_back(n.y); v.push_back(n.z); }
        floatSource(o, id + "-nrm", v, 3, {"X", "Y", "Z"});
        int uvs = std::clamp(me.uvCount, 0, 4);
        for (int s = 0; s < uvs; ++s) {
            v.clear();
            for (const Vertex& vx : me.verts) { v.push_back(vx.uv[s].x); v.push_back(1.f - vx.uv[s].y); }
            floatSource(o, id + "-uv" + std::to_string(s), v, 2, {"S", "T"});
        }
        if (me.hasColor) {
            v.clear();
            for (const Vertex& vx : me.verts) for (float k : {vx.color.x, vx.color.y, vx.color.z, vx.color.w}) v.push_back(k);
            floatSource(o, id + "-col", v, 4, {"R", "G", "B", "A"});
        }
        o += "        <vertices id=\"" + id + "-vtx\"><input semantic=\"POSITION\" source=\"#" + id + "-pos\"/></vertices>\n";
        size_t nt = me.indices.size() / 3;
        o += "        <triangles count=\"" + std::to_string(nt) + "\"";
        if (me.material >= 0) o += " material=\"" + c.matId[size_t(me.material)] + "\"";
        o += ">\n          <input semantic=\"VERTEX\" source=\"#" + id + "-vtx\" offset=\"0\"/>\n";
        o += "          <input semantic=\"NORMAL\" source=\"#" + id + "-nrm\" offset=\"0\"/>\n";
        for (int s = 0; s < uvs; ++s)
            o += "          <input semantic=\"TEXCOORD\" source=\"#" + id + "-uv" + std::to_string(s) + "\" offset=\"0\" set=\"" +
                 std::to_string(s) + "\"/>\n";
        if (me.hasColor) o += "          <input semantic=\"COLOR\" source=\"#" + id + "-col\" offset=\"0\" set=\"0\"/>\n";
        o += "          <p>";
        for (size_t t = 0; t < nt; ++t) {
            // GX front faces are clockwise; COLLADA's are counter-clockwise
            uint32_t a = me.indices[t * 3], b = me.indices[t * 3 + 2], d = me.indices[t * 3 + 1];
            if (t) o += ' ';
            o += std::to_string(a) + ' ' + std::to_string(b) + ' ' + std::to_string(d);
        }
        o += "</p>\n        </triangles>\n      </mesh>\n";
        if (me.cull == 0) o += "      <extra><technique profile=\"MAYA\"><double_sided>1</double_sided></technique></extra>\n";
        o += "    </geometry>\n";
    }
    o += "  </library_geometries>\n";
}

void writeControllers(std::string& o, const Ctx& c) {
    o += "  <library_controllers>\n";
    size_t nb = c.m.bones.size();
    for (size_t mi = 0; mi < c.m.meshes.size(); ++mi) {
        const Mesh& me = c.m.meshes[mi];
        std::string id = c.meshId[mi];
        o += "    <controller id=\"" + id + "-skin\" name=\"" + xml::escape(me.name) + "_skin\">\n      <skin source=\"#" + id +
             "-geo\">\n        <bind_shape_matrix>1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1</bind_shape_matrix>\n";
        o += "        <source id=\"" + id + "-joints\">\n          <Name_array id=\"" + id + "-joints-array\" count=\"" +
             std::to_string(nb) + "\">";
        for (size_t b = 0; b < nb; ++b) { if (b) o += ' '; o += c.boneSid[b]; }
        o += "</Name_array>\n          <technique_common><accessor source=\"#" + id + "-joints-array\" count=\"" + std::to_string(nb) +
             "\" stride=\"1\"><param name=\"JOINT\" type=\"name\"/></accessor></technique_common>\n        </source>\n";
        std::vector<float> ib;
        for (size_t b = 0; b < nb; ++b) {
            Mat4 inv = scaled(c.bind.world[b], c.opt.scale).inverse();
            for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) ib.push_back(inv.at(r, k));
        }
        floatSource(o, id + "-ibm", ib, 16, {"TRANSFORM"}, "float4x4");
        // weights
        std::vector<float> w;
        std::map<float, int> wIndex;
        auto wi = [&](float x) {
            auto it = wIndex.find(x);
            if (it != wIndex.end()) return it->second;
            int k = int(w.size());
            w.push_back(x);
            wIndex[x] = k;
            return k;
        };
        std::string vcount, vv;
        for (const Vertex& vx : me.verts) {
            float sum = 0;
            for (int j = 0; j < vx.nInf; ++j) sum += vx.weight[j];
            if (!vx.nInf || sum <= 0) {
                vcount += "1 ";
                vv += std::to_string(std::max(0, me.ownerBone)) + ' ' + std::to_string(wi(1.f)) + ' ';
            } else {
                int n = 0;
                std::string part;
                for (int j = 0; j < vx.nInf; ++j) {
                    if (vx.weight[j] <= 0) continue;
                    part += std::to_string(vx.bone[j]) + ' ' + std::to_string(wi(vx.weight[j] / sum)) + ' ';
                    ++n;
                }
                vcount += std::to_string(n) + ' ';
                vv += part;
            }
        }
        if (!vcount.empty()) vcount.pop_back();
        if (!vv.empty()) vv.pop_back();
        floatSource(o, id + "-weights", w, 1, {"WEIGHT"});
        o += "        <joints><input semantic=\"JOINT\" source=\"#" + id + "-joints\"/><input semantic=\"INV_BIND_MATRIX\" source=\"#" +
             id + "-ibm\"/></joints>\n";
        o += "        <vertex_weights count=\"" + std::to_string(me.verts.size()) + "\">\n          <input semantic=\"JOINT\" source=\"#" +
             id + "-joints\" offset=\"0\"/>\n          <input semantic=\"WEIGHT\" source=\"#" + id + "-weights\" offset=\"1\"/>\n";
        o += "          <vcount>" + vcount + "</vcount>\n          <v>" + vv + "</v>\n        </vertex_weights>\n";
        o += "      </skin>\n    </controller>\n";
    }
    o += "  </library_controllers>\n";
}

void writeAnimation(std::string& o, const Ctx& c, const Animation& a, const std::string& animId) {
    int frames = std::max(1, int(std::ceil(a.frameCount - 1e-3f))) + 1;
    size_t nb = c.m.bones.size();
    std::vector<std::vector<float>> out(nb);
    Pose p;
    for (int f = 0; f < frames; ++f) {
        evaluatePose(c.m, &a, float(f), p);
        for (size_t b = 0; b < nb; ++b) {
            Mat4 l = scaled(p.local[b], c.opt.scale);
            for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) out[b].push_back(l.at(r, k));
        }
    }
    float fps = a.fps > 0 ? a.fps : 60.f;
    o += "  <library_animations>\n    <animation id=\"" + animId + "\" name=\"" + xml::escape(a.name) + "\">\n";
    for (size_t b = 0; b < nb; ++b) {
        std::string id = animId + "-" + c.boneId[b];
        o += "      <animation id=\"" + id + "\">\n";
        std::vector<float> t;
        for (int f = 0; f < frames; ++f) t.push_back(float(f) / fps);
        std::string s;
        floatSource(s, id + "-input", t, 1, {"TIME"});
        floatSource(s, id + "-output", out[b], 16, {"TRANSFORM"}, "float4x4");
        o += s;
        o += "        <source id=\"" + id + "-interp\"><Name_array id=\"" + id + "-interp-array\" count=\"" + std::to_string(frames) + "\">";
        for (int f = 0; f < frames; ++f) o += f ? " LINEAR" : "LINEAR";
        o += "</Name_array><technique_common><accessor source=\"#" + id + "-interp-array\" count=\"" + std::to_string(frames) +
             "\" stride=\"1\"><param name=\"INTERPOLATION\" type=\"name\"/></accessor></technique_common></source>\n";
        o += "        <sampler id=\"" + id + "-sampler\"><input semantic=\"INPUT\" source=\"#" + id +
             "-input\"/><input semantic=\"OUTPUT\" source=\"#" + id + "-output\"/><input semantic=\"INTERPOLATION\" source=\"#" + id +
             "-interp\"/></sampler>\n";
        o += "        <channel source=\"#" + id + "-sampler\" target=\"" + c.boneId[b] + "/transform\"/>\n      </animation>\n";
    }
    o += "    </animation>\n  </library_animations>\n";
    o += "  <library_animation_clips>\n    <animation_clip id=\"" + animId + "-clip\" name=\"" + xml::escape(a.name) +
         "\" start=\"0\" end=\"";
    num(o, float(frames - 1) / fps);
    o += "\"><instance_animation url=\"#" + animId + "\"/></animation_clip>\n  </library_animation_clips>\n";
}

void writeJoint(std::string& o, const Ctx& c, size_t b, int depth) {
    std::string ind(size_t(depth) * 2 + 6, ' ');
    const Bone& bone = c.m.bones[b];
    o += ind + "<node id=\"" + c.boneId[b] + "\" name=\"" + xml::escape(bone.name.empty() ? c.boneSid[b] : bone.name) + "\" sid=\"" +
         c.boneSid[b] + "\" type=\"JOINT\">\n";
    o += ind + "  <matrix sid=\"transform\">";
    mat(o, scaled(c.nodes.local[b], c.opt.scale));
    o += "</matrix>\n";
    for (int ch : bone.children) writeJoint(o, c, size_t(ch), depth + 1);
    o += ind + "</node>\n";
}

void writeScene(std::string& o, const Ctx& c) {
    o += "  <library_visual_scenes>\n    <visual_scene id=\"scene\" name=\"" + xml::escape(c.m.name) + "\">\n";
    std::vector<size_t> roots;
    for (size_t b = 0; b < c.m.bones.size(); ++b) if (c.m.bones[b].parent < 0) roots.push_back(b);
    for (size_t r : roots) writeJoint(o, c, r, 0);
    for (size_t mi = 0; mi < c.m.meshes.size(); ++mi) {
        const Mesh& me = c.m.meshes[mi];
        std::string id = c.meshId[mi];
        o += "      <node id=\"" + id + "\" name=\"" + xml::escape(me.name) + "\" type=\"NODE\">\n";
        o += "        <instance_controller url=\"#" + id + "-skin\">\n";
        for (size_t r : roots) o += "          <skeleton>#" + c.boneId[r] + "</skeleton>\n";
        if (me.material >= 0) {
            const Material& mt = c.m.materials[size_t(me.material)];
            std::string mid = c.matId[size_t(me.material)];
            o += "          <bind_material><technique_common><instance_material symbol=\"" + mid + "\" target=\"#" + mid + "\">";
            std::set<int> sets;
            for (const TexLayer& l : mt.layers) sets.insert(std::clamp(l.uvSet, 0, 3));
            sets.insert(0);
            for (int s : sets)
                o += "<bind_vertex_input semantic=\"UVSET" + std::to_string(s) + "\" input_semantic=\"TEXCOORD\" input_set=\"" +
                     std::to_string(s) + "\"/>";
            o += "</instance_material></technique_common></bind_material>\n";
        }
        o += "        </instance_controller>\n";
        bool hidden = !me.visible || (me.ownerBone >= 0 && c.m.bones[size_t(me.ownerBone)].hidden);
        if (hidden) o += "        <extra><technique profile=\"fsysview\"><hidden>1</hidden></technique></extra>\n";
        o += "      </node>\n";
    }
    o += "    </visual_scene>\n  </library_visual_scenes>\n  <scene><instance_visual_scene url=\"#scene\"/></scene>\n";
}

std::string document(const Ctx& c, const Animation* a) {
    std::string o = header();
    writeImages(o, c);
    writeEffects(o, c);
    writeGeometries(o, c);
    writeControllers(o, c);
    if (a) writeAnimation(o, c, *a, "anim_" + idSafe(a->name));
    writeScene(o, c);
    o += "</COLLADA>\n";
    return o;
}

}  // namespace

std::vector<std::string> exportDae(const Model& m, const std::string& path, const DaeOptions& opt) {
    fs::path p(path);
    fs::path dir = p.parent_path().empty() ? fs::path(".") : p.parent_path();
    fs::create_directories(dir);
    std::string stem = p.stem().string();
    std::vector<std::string> written;

    Ctx c{m, opt, {}, {}, {}, {}, {}, {}, {}, {}, stem + "_textures"};
    tPose(m, c.bind);
    if (opt.tpose) c.nodes = c.bind;
    else restPose(m, c.nodes);

    Unique sids, ids;
    for (size_t b = 0; b < m.bones.size(); ++b) {
        std::string n = idSafe(m.bones[b].name.empty() ? "bone_" + std::to_string(b) : m.bones[b].name);
        c.boneSid.push_back(sids(n));
        c.boneId.push_back(ids(c.boneSid.back()));
    }
    Unique files;
    fs::create_directories(dir / c.texDir);
    for (size_t i = 0; i < m.images.size(); ++i) {
        const Image& im = m.images[i];
        c.imgFile.push_back(files(fileSafe(im.name)) + ".png");
        c.imgId.push_back(ids("img_" + idSafe(im.name)));
        fs::path tp = dir / c.texDir / c.imgFile.back();
        if (!im.rgba.empty() && writePng(tp.string(), im.rgba, im.width, im.height)) written.push_back(tp.string());
    }
    for (size_t i = 0; i < m.materials.size(); ++i) c.matId.push_back(ids("mat_" + idSafe(m.materials[i].name)));
    for (size_t i = 0; i < m.meshes.size(); ++i)
        c.meshId.push_back(ids("mesh_" + idSafe(m.meshes[i].name.empty() ? std::to_string(i) : m.meshes[i].name)));

    auto save = [&](const fs::path& fp, const std::string& s) {
        std::ofstream f(fp, std::ios::binary);
        if (!f) throw FormatError("cannot write " + fp.string());
        f.write(s.data(), std::streamsize(s.size()));
        written.push_back(fp.string());
    };
    const Animation* a = opt.anim >= 0 && size_t(opt.anim) < m.anims.size() ? &m.anims[size_t(opt.anim)] : nullptr;
    save(p, document(c, a));
    if (opt.allAnims) {
        Unique an;
        for (const Animation& anim : m.anims) save(dir / (stem + "_" + an(fileSafe(anim.name)) + ".dae"), document(c, &anim));
    }
    return written;
}

}  // namespace fv
