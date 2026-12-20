// PMX 2.0 / 2.1 reader (MikuMikuDance). Vertices (BDEF1/2/4, SDEF and QDEF
// read as linear blends), faces, textures, materials (one mesh each),
// bones (positions; MMD bones carry no rest rotation), vertex morphs.
// MMD is left-handed with models facing -z: positions are mirrored in z and
// the triangles turned around, the inverse of fsysview's PMX export.
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>

#include "import/import.h"
#include "util/binary.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

struct R {
    const Bytes& b;
    size_t o = 0;
    bool utf8 = false;
    void need(size_t n) { if (o + n > b.size()) throw FormatError("PMX: unexpected end of file"); }
    template <class T> T rd() { need(sizeof(T)); T v; std::memcpy(&v, b.data() + o, sizeof(T)); o += sizeof(T); return v; }
    float f() { return rd<float>(); }
    Vec3 v3() { float x = f(), y = f(), z = f(); return {x, y, z}; }
    Vec4 v4() { float x = f(), y = f(), z = f(), w = f(); return {x, y, z, w}; }
    void skip(size_t n) { need(n); o += n; }
    int idx(int size) {  // signed index
        if (size == 1) return rd<int8_t>();
        if (size == 2) return rd<int16_t>();
        return rd<int32_t>();
    }
    int vidx(int size) {  // vertex index: unsigned for 1 and 2 bytes
        if (size == 1) return rd<uint8_t>();
        if (size == 2) return rd<uint16_t>();
        return rd<int32_t>();
    }
    std::string text() {
        int32_t n = rd<int32_t>();
        if (n < 0) throw FormatError("PMX: bad text length");
        need(size_t(n));
        std::string r;
        if (utf8) r.assign(reinterpret_cast<const char*>(b.data() + o), size_t(n));
        else {
            for (size_t k = 0; k + 1 < size_t(n); k += 2) {
                uint32_t c = uint32_t(b[o + k]) | uint32_t(b[o + k + 1]) << 8;
                if (c >= 0xD800 && c < 0xDC00 && k + 3 < size_t(n)) {
                    uint32_t lo = uint32_t(b[o + k + 2]) | uint32_t(b[o + k + 3]) << 8;
                    c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                    k += 2;
                }
                if (c < 0x80) r += char(c);
                else if (c < 0x800) { r += char(0xC0 | (c >> 6)); r += char(0x80 | (c & 0x3F)); }
                else if (c < 0x10000) { r += char(0xE0 | (c >> 12)); r += char(0x80 | ((c >> 6) & 0x3F)); r += char(0x80 | (c & 0x3F)); }
                else { r += char(0xF0 | (c >> 18)); r += char(0x80 | ((c >> 12) & 0x3F)); r += char(0x80 | ((c >> 6) & 0x3F)); r += char(0x80 | (c & 0x3F)); }
            }
        }
        o += size_t(n);
        return r;
    }
};

Vec3 mir(const Vec3& v) { return {v.x, v.y, -v.z}; }

}  // namespace

void readPmx(const std::string& path, ImportScene& s) {
    Bytes raw = readFile(path);
    if (raw.size() < 9 || std::memcmp(raw.data(), "PMX ", 4) != 0) throw FormatError(path + " is not a PMX file");
    R r{raw, 4};
    float ver = r.f();
    s.container = ver >= 2.05f ? "PMX 2.1" : "PMX 2.0";
    uint8_t ng = r.rd<uint8_t>();
    std::vector<uint8_t> g(std::max<size_t>(ng, 8), 0);
    for (size_t k = 0; k < ng; ++k) g[k] = r.rd<uint8_t>();
    r.utf8 = g[0] == 1;
    int addUV = g[1], VI = g[2], TI = g[3], MI = g[4], BI = g[5], MO = g[6], RI = g[7];
    for (int sz : {VI, TI, MI, BI, MO, RI}) if (sz != 1 && sz != 2 && sz != 4) throw FormatError("PMX: bad index size");
    std::string name = r.text();
    r.text(); r.text(); r.text();
    (void)name;

    // vertices
    int32_t nv = r.rd<int32_t>();
    if (nv < 0 || nv > (1 << 24)) throw FormatError("PMX: bad vertex count");
    std::vector<IVert> verts(static_cast<size_t>(nv));
    int sdef = 0, qdef = 0;
    for (IVert& v : verts) {
        v.p = mir(r.v3());
        v.n = normalize(mir(r.v3()));
        v.uv[0].x = r.f(); v.uv[0].y = r.f();
        std::vector<Vec4> add;
        for (int k = 0; k < addUV; ++k) add.push_back(r.v4());
        uint8_t wt = r.rd<uint8_t>();
        switch (wt) {
            case 0: v.w = {{r.idx(BI), 1.f}}; break;
            case 1: case 3: {
                int b0 = r.idx(BI), b1 = r.idx(BI);
                float w0 = r.f();
                v.w = {{b0, w0}, {b1, 1 - w0}};
                if (wt == 3) { r.skip(36); ++sdef; }
                break;
            }
            case 2: case 4: {
                int bb[4];
                for (int& x : bb) x = r.idx(BI);
                for (int k = 0; k < 4; ++k) v.w.emplace_back(bb[k], r.f());
                if (wt == 4) ++qdef;
                break;
            }
            default: throw FormatError("PMX: unknown weight type " + std::to_string(wt));
        }
        r.f();  // edge scale
        // fsysview's own export keeps colour in additional UV1 and UV1..3 in UV2/UV3
        if (addUV >= 3) {
            v.col = add[0];
            v.uv[1] = {add[1].x, add[1].y};
            v.uv[2] = {add[1].z, add[1].w};
            v.uv[3] = {add[2].x, add[2].y};
        } else if (addUV >= 1) {
            v.uv[1] = {add[0].x, add[0].y};
        }
    }
    if (sdef) s.notes.push_back(std::to_string(sdef) + " SDEF vertices read as linear (BDEF2) blends");
    if (qdef) s.notes.push_back(std::to_string(qdef) + " QDEF vertices read as linear (BDEF4) blends");

    int32_t nf = r.rd<int32_t>();
    if (nf < 0 || nf % 3) throw FormatError("PMX: bad face index count");
    std::vector<uint32_t> faces(static_cast<size_t>(nf));
    for (uint32_t& f : faces) {
        int v = r.vidx(VI);
        if (v < 0 || v >= nv) throw FormatError("PMX: face index out of range");
        f = uint32_t(v);
    }

    // textures
    fs::path dir = fs::u8path(path).parent_path();
    int32_t nt = r.rd<int32_t>();
    if (nt < 0 || nt > 65536) throw FormatError("PMX: bad texture count");
    std::vector<int> texImage(static_cast<size_t>(nt), -1);
    for (int32_t k = 0; k < nt; ++k) {
        std::string tp = r.text();
        std::replace(tp.begin(), tp.end(), '\\', '/');
        IImage img;
        if (loadImageFile((dir / fs::u8path(tp)).string(), img)) {
            img.name = fs::u8path(tp).stem().string();
            texImage[size_t(k)] = int(s.images.size());
            s.images.push_back(std::move(img));
        } else {
            s.notes.push_back("texture not found or not readable (DDS/SPA/SPH are not decoded): " + tp);
        }
    }

    // materials (one mesh each)
    int32_t nm = r.rd<int32_t>();
    if (nm < 0 || nm > 65536) throw FormatError("PMX: bad material count");
    size_t faceAt = 0;
    std::vector<std::pair<size_t, size_t>> matFaces;
    for (int32_t k = 0; k < nm; ++k) {
        IMat im;
        im.name = r.text();
        std::string en = r.text();
        if (im.name.empty()) im.name = en;
        im.diffuse = r.v4();
        Vec3 sp = r.v3();
        im.specular = {sp.x, sp.y, sp.z, 1};
        im.shininess = std::max(1.f, r.f());
        Vec3 am = r.v3();
        im.ambient = {am.x, am.y, am.z, 1};
        uint8_t flags = r.rd<uint8_t>();
        r.v4(); r.f();  // edge
        int tex = r.idx(TI);
        r.idx(TI);       // sphere
        r.rd<uint8_t>(); // sphere mode
        uint8_t shared = r.rd<uint8_t>();
        if (shared) r.rd<uint8_t>(); else r.idx(TI);
        r.text();        // memo
        int32_t cnt = r.rd<int32_t>();
        if (cnt < 0 || faceAt + size_t(cnt) > faces.size()) throw FormatError("PMX: material face count out of range");
        im.image = tex >= 0 && tex < nt ? texImage[size_t(tex)] : -1;
        im.blend = im.diffuse.w < 0.999f && im.diffuse.w > 0;
        IMesh me;
        me.name = en.empty() ? im.name : en;
        me.material = int(s.mats.size());
        me.doubleSided = flags & 1;
        me.hidden = im.diffuse.w <= 0;
        if (me.hidden) im.diffuse.w = 1;
        me.uvCount = addUV >= 3 ? 4 : addUV >= 1 ? 2 : 1;
        me.hasColor = addUV >= 3;
        s.mats.push_back(im);
        s.meshes.push_back(std::move(me));
        matFaces.emplace_back(faceAt, size_t(cnt));
        faceAt += size_t(cnt);
    }
    // split the shared vertex list per material
    std::vector<std::map<uint32_t, uint32_t>> remap(s.meshes.size());
    for (size_t k = 0; k < s.meshes.size(); ++k) {
        IMesh& me = s.meshes[k];
        auto [start, cnt] = matFaces[k];
        for (size_t f = start; f + 2 < start + cnt; f += 3) {
            uint32_t ids[3];
            for (int c = 0; c < 3; ++c) {
                uint32_t v = faces[f + size_t(c)];
                auto it = remap[k].find(v);
                if (it == remap[k].end()) {
                    it = remap[k].emplace(v, uint32_t(me.v.size())).first;
                    me.v.push_back(verts[v]);
                }
                ids[c] = it->second;
            }
            me.tri.insert(me.tri.end(), {ids[0], ids[2], ids[1]});  // mirrored: turn the faces around
        }
    }

    // bones
    int32_t nb = r.rd<int32_t>();
    if (nb < 0 || nb > 65536) throw FormatError("PMX: bad bone count");
    std::vector<Vec3> bpos(static_cast<size_t>(nb));
    for (int32_t k = 0; k < nb; ++k) {
        IBone b;
        b.name = r.text();
        std::string en = r.text();
        if (b.name.empty()) b.name = en;
        bpos[size_t(k)] = mir(r.v3());
        b.parent = r.idx(BI);
        if (b.parent >= nb || b.parent == k) b.parent = -1;
        r.rd<int32_t>();  // layer
        uint16_t fl = r.rd<uint16_t>();
        if (fl & 0x0001) r.idx(BI); else r.v3();
        if (fl & 0x0300) { r.idx(BI); r.f(); }
        if (fl & 0x0400) r.v3();
        if (fl & 0x0800) { r.v3(); r.v3(); }
        if (fl & 0x2000) r.rd<int32_t>();
        if (fl & 0x0020) {  // IK
            r.idx(BI); r.rd<int32_t>(); r.f();
            int32_t links = r.rd<int32_t>();
            if (links < 0 || links > 4096) throw FormatError("PMX: bad IK link count");
            for (int32_t l = 0; l < links; ++l) {
                r.idx(BI);
                if (r.rd<uint8_t>()) { r.v3(); r.v3(); }
            }
        }
        s.bones.push_back(b);
    }
    for (size_t k = 0; k < s.bones.size(); ++k) {
        int p = s.bones[k].parent;
        s.bones[k].local = Mat4::translate(p >= 0 ? bpos[k] - bpos[size_t(p)] : bpos[k]);
        s.bones[k].hasBind = true;
        s.bones[k].bindWorld = Mat4::translate(bpos[k]);
    }
    // a cycle in the parents would break the hierarchy: cut it
    for (size_t k = 0; k < s.bones.size(); ++k) {
        int steps = 0;
        for (int p = s.bones[k].parent; p >= 0 && steps <= nb; p = s.bones[size_t(p)].parent) ++steps;
        if (steps > nb) { s.bones[k].parent = -1; s.bones[k].local = s.bones[k].bindWorld; }
    }
    for (IMesh& me : s.meshes)
        for (IVert& v : me.v) {
            for (auto& w : v.w) if (w.first < 0 || w.first >= nb) w.second = 0;
        }

    // morphs: vertex morphs become shape targets of the meshes that use those vertices
    int32_t nmo = r.rd<int32_t>();
    if (nmo < 0 || nmo > 65536) throw FormatError("PMX: bad morph count");
    int skipped = 0;
    for (int32_t k = 0; k < nmo; ++k) {
        std::string mname = r.text();
        std::string en = r.text();
        r.rd<uint8_t>();  // panel
        uint8_t type = r.rd<uint8_t>();
        int32_t cnt = r.rd<int32_t>();
        if (cnt < 0 || cnt > (1 << 24)) throw FormatError("PMX: bad morph offset count");
        std::map<uint32_t, Vec3> offs;
        for (int32_t c = 0; c < cnt; ++c) {
            switch (type) {
                case 0: case 9: r.idx(MO); r.f(); break;  // group / flip
                case 1: { int v = r.vidx(VI); Vec3 d = mir(r.v3()); if (v >= 0 && v < nv) offs[uint32_t(v)] = d; break; }
                case 2: r.idx(BI); r.v3(); r.v4(); break;
                case 3: case 4: case 5: case 6: case 7: r.vidx(VI); r.v4(); break;
                case 8: r.idx(MI); r.rd<uint8_t>(); r.skip(4 * 4 + 3 * 4 + 4 + 3 * 4 + 4 * 4 + 4 + 4 * 4 * 3); break;
                case 10: r.idx(RI); r.rd<uint8_t>(); r.v3(); r.v3(); break;
                default: throw FormatError("PMX: unknown morph type " + std::to_string(type));
            }
        }
        if (type != 1) { ++skipped; continue; }
        for (size_t mi = 0; mi < s.meshes.size(); ++mi) {
            bool touches = false;
            for (auto& [v, d] : offs) if (remap[mi].count(v)) { touches = true; break; }
            if (!touches) continue;
            IMesh& me = s.meshes[mi];
            IMorph mo;
            mo.name = mname.empty() ? en : mname;
            mo.pos.resize(me.v.size());
            mo.nrm.resize(me.v.size());
            for (size_t q = 0; q < me.v.size(); ++q) { mo.pos[q] = me.v[q].p; mo.nrm[q] = me.v[q].n; }
            for (auto& [v, d] : offs) {
                auto it = remap[mi].find(v);
                if (it != remap[mi].end()) mo.pos[it->second] = me.v[it->second].p + d;
            }
            me.morphs.push_back(std::move(mo));
        }
    }
    if (skipped) s.notes.push_back(std::to_string(skipped) + " non-vertex morphs (group, bone, UV, material) were not read");
}

}  // namespace fv
