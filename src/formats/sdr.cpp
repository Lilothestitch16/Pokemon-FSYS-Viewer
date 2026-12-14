#include "sdr.h"

#include <cmath>
#include <array>
#include <map>
#include <unordered_map>

#include "gxtexture.h"

namespace fv {

namespace {

int pbrToGx(uint32_t code) {
    switch (code) {
        case 0x00: return gx::C4; case 0x01: return gx::C8; case 0x30: return gx::C14X2;
        case 0x40: return gx::I4; case 0x41: return gx::IA4; case 0x42: return gx::I8; case 0x43: return gx::IA8;
        case 0x44: return gx::RGB565; case 0x45: return gx::RGBA8; case 0x90: return gx::RGB5A3; case 0xB0: return gx::CMPR;
    }
    return -1;
}
int pbrPalToGx(uint32_t code) {
    switch (code) { case 1: return gx::TL_IA8; case 2: return gx::TL_RGB565; case 3: return gx::TL_RGB5A3; }
    return -1;
}

void addF(Fields& f, const std::string& l, FieldType t, size_t o, const std::string& tip = {}, bool ro = false) {
    f.push_back({l, t, o, tip, ro});
}

struct SdrLoader {
    const Bytes& b;
    Model& m;
    std::unordered_map<size_t, int> texIndex;  // texture struct -> image
    std::unordered_map<size_t, int> matIndex;  // material struct -> material
    std::map<std::pair<int, int>, int> boneById;  // (skeleton, bone idx field) -> bone
    bool precomputedPivots = true;
    size_t animBase = 0;  // first animation index of the current skeleton

    SdrLoader(const Bytes& b, Model& m) : b(b), m(m) {}

    bool valid(size_t p) const { return p != 0 && p < b.size(); }
    size_t ptr(size_t at) const {
        uint32_t v = rd32(b, at);
        return valid(v) ? v : 0;
    }
    std::string str(size_t at) const { size_t p = ptr(at); return p ? rdstr(b, p, 128) : std::string(); }

    int loadTexture(size_t t) {
        auto it = texIndex.find(t);
        if (it != texIndex.end()) return it->second;
        Image im;
        im.srcOffset = t;
        im.width = rd16(b, t);
        im.height = rd16(b, t + 2);
        uint32_t enc = rd32(b, t + 8), palEnc = rd32(b, t + 0x0C);
        im.format = pbrToGx(enc);
        im.palFormat = pbrPalToGx(palEnc);
        im.dataOffset = t + rd32(b, t + 0x28);
        uint32_t palAddr = rd32(b, t + 0x48);
        uint32_t size = rd32(b, t + 0x4C);
        im.dataCapacity = size;
        if (im.format >= 0 && gx::isPaletted(im.format) && palAddr) {
            if (palAddr >= im.dataOffset && palAddr < im.dataOffset + size) im.palOffset = palAddr;
            else if (t + palAddr < b.size()) im.palOffset = t + palAddr;
            im.palCount = size_t(gx::paletteEntries(im.format));
            im.dataCapacity = im.palOffset > im.dataOffset ? im.palOffset - im.dataOffset : size;
        }
        // mip levels that fit in the block
        if (im.format >= 0) {
            size_t used = 0;
            int w = im.width, h = im.height, lv = 0;
            while (lv < 12) {
                size_t s = gx::imageSize(im.format, w, h);
                if (used + s > im.dataCapacity) break;
                used += s; ++lv;
                if (w == 1 && h == 1) break;
                w = std::max(1, w / 2); h = std::max(1, h / 2);
            }
            im.mipLevels = std::max(1, lv);
        }
        im.name = "tex_" + std::to_string(m.images.size()) + "_" + (im.format >= 0 ? gx::texFmtName(im.format) : "?");
        if (im.format >= 0 && inRange(b, im.dataOffset, gx::imageSize(im.format, im.width, im.height))) {
            const uint8_t* pal = nullptr;
            size_t palLen = 0;
            if (im.palOffset && inRange(b, im.palOffset, im.palCount * 2)) { pal = &b[im.palOffset]; palLen = im.palCount * 2; }
            im.rgba = gx::decode(im.format, &b[im.dataOffset], gx::imageSize(im.format, im.width, im.height), im.width,
                                 im.height, pal, palLen, im.palFormat < 0 ? 0 : im.palFormat);
        } else {
            im.rgba.assign(size_t(std::max(1, im.width)) * std::max(1, im.height) * 4, 255);
            m.notes.push_back("unsupported PBR texture encoding 0x" + std::to_string(enc));
        }
        addF(im.fields, "Width", FieldType::U16, t, "", true);
        addF(im.fields, "Height", FieldType::U16, t + 2, "", true);
        addF(im.fields, "Encoding", FieldType::Hex32, t + 8, "0x40 I4 0x41 IA4 0x42 I8 0x43 IA8 0x44 RGB565 0x45 RGBA32 0x90 RGB5A3 0xB0 CMPR", true);
        addF(im.fields, "Palette enc", FieldType::U32, t + 0x0C, "", true);
        addF(im.fields, "Wrap S", FieldType::U32, t + 0x10, "0 clamp 1 repeat 2 mirror");
        addF(im.fields, "Wrap T", FieldType::U32, t + 0x14, "0 clamp 1 repeat 2 mirror");
        addF(im.fields, "Data size", FieldType::Hex32, t + 0x4C, "", true);
        int idx = int(m.images.size());
        m.images.push_back(std::move(im));
        texIndex[t] = idx;
        return idx;
    }

    int loadMaterial(size_t mt) {
        auto it = matIndex.find(mt);
        if (it != matIndex.end()) return it->second;
        Material M;
        M.srcOffset = mt;
        M.name = str(mt);
        if (M.name.empty()) M.name = "material_" + std::to_string(m.materials.size());
        auto col = [&](size_t o) { return Vec4(rd8(b, o) / 255.f, rd8(b, o + 1) / 255.f, rd8(b, o + 2) / 255.f, rd8(b, o + 3) / 255.f); };
        if (inRange(b, mt, 0x84)) {
            M.ambient = col(mt + 0x60);
            M.diffuse = col(mt + 0x64);
            M.specular = col(mt + 0x78);
            M.shininess = rdf(b, mt + 0x7C);
            if (!std::isfinite(M.shininess) || M.shininess <= 0) M.shininess = 10;
            M.useSpecular = true;
            addF(M.fields, "Ambient", FieldType::RGBA8, mt + 0x60, "PBR material colour (layout inferred)");
            addF(M.fields, "Diffuse", FieldType::RGBA8, mt + 0x64, "PBR material colour (layout inferred)");
            addF(M.fields, "Specular", FieldType::RGBA8, mt + 0x78, "PBR material colour (layout inferred)");
            addF(M.fields, "Shininess", FieldType::F32, mt + 0x7C);
            addF(M.fields, "Unknown 0x68 (f32)", FieldType::F32, mt + 0x68);
            addF(M.fields, "Alpha", FieldType::U8, mt + 0x67,
                 "material alpha (0-255): the alpha byte of both colours; below 255 the material is drawn translucent (XLU)");
            M.fields.back().mirrors.push_back(mt + 0x63);
        }
        for (int i = 0; i < 4; ++i) {
            size_t tp = ptr(mt + 0x18 + i * 4);
            if (!tp || !texIndex.count(tp)) break;
            TexLayer L;
            L.srcOffset = tp;
            L.image = texIndex[tp];
            L.wrapS = int(rd32(b, tp + 0x10));
            L.wrapT = int(rd32(b, tp + 0x14));
            L.colorOp = i == 0 ? COP_MODULATE : COP_NONE;
            L.alphaOp = i == 0 ? AOP_MODULATE : AOP_NONE;
            size_t desc = ptr(mt + 0x2C + i * 4);
            if (desc) {
                L.texGenSrc = rd8(b, desc + 1);
                L.coordType = L.texGenSrc == 1 ? COORD_REFLECTION : COORD_UV;
                L.sdrScale = {rdf(b, desc + 0x10), rdf(b, desc + 0x14)};
                addF(L.fields, "Slot enable", FieldType::U8, desc, "1 on UV-mapped slots, 0 on normal-mapped (env) slots");
                addF(L.fields, "Tex gen source", FieldType::U8, desc + 1, "GXTexGenSrc: 4 = TEX0 (UV), 1 = NRM (sphere / env map)");
                addF(L.fields, "Tex gen byte 2", FieldType::U8, desc + 2);
                addF(L.fields, "Tex gen byte 3", FieldType::U8, desc + 3, "0, 5 or 7; differs between copies of the same material in different mesh nodes (meaning unknown)");
                L.fields.back().noMerge = true;
                addF(L.fields, "UV scale S", FieldType::F32, desc + 0x10);
                addF(L.fields, "UV scale T", FieldType::F32, desc + 0x14);
            }
            L.name = "slot " + std::to_string(i) + (L.coordType == COORD_REFLECTION ? " (env map, NRM texgen)" : " (UV)");
            addF(L.fields, "Texture pointer", FieldType::Hex32, mt + 0x18 + i * 4, "", true);
            M.layers.push_back(L);
        }
        if (inRange(b, mt, 0x84)) {
            auto& S = M.sdr;
            S.valid = true;
            S.flags = rd16(b, mt + 0x5C);
            auto slot = [&](size_t o) {  // (index, index) pair, 0xFF = unused
                uint8_t v = rd8(b, o);
                return v == 0xFF || v >= M.layers.size() ? -1 : int(v);
            };
            S.emisMask = slot(mt + 0x6C);
            S.emisMap = slot(mt + 0x6E);
            S.specMask = slot(mt + 0x74);
            S.specMap = slot(mt + 0x76);
            S.emisColor = col(mt + 0x70);
            S.specColor = M.specular;
            S.unk68 = rdf(b, mt + 0x68);
            // bit 0: lit. Only Cresselia's wings (0x1EA) clear it: they are drawn with the
            // material ambient colour alone (white, alpha 0xE5) and their diffuse is black.
            M.lighting = (S.flags & 1) != 0;
            M.alpha = M.lighting ? M.diffuse.w : M.ambient.w;
            // XLU: material alpha below 1, or a base texture with transparent texels
            if (!M.layers.empty() && M.layers[0].image >= 0) {
                const auto& px = m.images[size_t(M.layers[0].image)].rgba;
                bool mid = false, zero = false;
                for (size_t i = 3; i < px.size(); i += 4) {
                    if (px[i] == 0) zero = true;
                    else if (px[i] < 255) mid = true;
                }
                M.alphaFromTexture = zero || mid;
                M.alphaCutout = zero && !mid;
            }
            M.xlu = M.alpha < 0.999f || M.alphaFromTexture;
            addF(M.fields, "Shading flags", FieldType::Hex16, mt + 0x5C,
                 "bit0 lit (off: unlit, ambient colour only), bit1 emission layer, bit2 specular env map (others unknown)");
            M.fields.back().mergeMask = 0x7;  // copies of a material differ only in the unknown bits
            addF(M.fields, "Texture count", FieldType::U8, mt + 0x5A, "", true);
            addF(M.fields, "Emission slots", FieldType::Hex32, mt + 0x6C, "bytes: mask slot, mask slot, map slot, map slot (FF = none)");
            addF(M.fields, "Emission colour", FieldType::RGBA8, mt + 0x70);
            addF(M.fields, "Specular slots", FieldType::Hex32, mt + 0x74, "bytes: mask slot, mask slot, env slot, env slot (FF = none)");
        }
        int idx = int(m.materials.size());
        if (inRange(b, mt, 0x88) && ptr(mt + 0x84)) matAnimNodes.push_back({idx, ptr(mt + 0x84)});
        m.materials.push_back(std::move(M));
        matIndex[mt] = idx;
        return idx;
    }

    void loadMesh(size_t mh, int bone, int skel) {
        int nv = rd16(b, mh + 2);
        size_t verts = ptr(mh + 8);
        size_t weights = ptr(mh + 0x0C);
        size_t uvLayer = ptr(mh + 0x14);
        size_t uvData = uvLayer ? ptr(uvLayer) : 0;
        int nuv = uvLayer ? rd16(b, uvLayer + 4) : 0;
        if (!verts || nv == 0) return;

        // per-vertex influences
        std::vector<std::vector<std::pair<int, float>>> inf(nv);
        auto mapBone = [&](int id) {
            auto it = boneById.find({skel, id});
            return it != boneById.end() ? it->second : bone;
        };
        if (weights) {
            size_t vi = 0;
            int n1 = rd16(b, weights);
            size_t a1 = ptr(weights + 4);
            for (int i = 0; i < n1 && a1; ++i) {
                int cnt = rd16(b, a1 + i * 4), bn = rd16(b, a1 + i * 4 + 2);
                for (int k = 0; k < cnt && vi < size_t(nv); ++k) inf[vi++] = {{mapBone(bn), 1.f}};
            }
            int n2 = rd16(b, weights + 8);
            size_t b1 = ptr(weights + 0x0C), b2 = ptr(weights + 0x10);
            size_t count = 0;
            for (int i = 0; i < n2 && b1 && b2; ++i) {
                int cnt = rd16(b, b1 + i * 6), bn1 = rd16(b, b1 + i * 6 + 2), bn2 = rd16(b, b1 + i * 6 + 4);
                for (int k = 0; k < cnt && vi < size_t(nv); ++k) {
                    float w = rd16(b, b2 + (count + k) * 2) / 65535.f;
                    inf[vi++] = {{mapBone(bn1), w}, {mapBone(bn2), 1.f - w}};
                }
                count += size_t(cnt);
            }
            int n3 = rd16(b, weights + 0x14);
            size_t c1 = ptr(weights + 0x18);
            for (int i = 0; i < n3 && c1; ++i) {
                size_t e = c1 + size_t(i) * 10;
                int v = rd16(b, e), bn1 = rd16(b, e + 2), bn2 = rd16(b, e + 4);
                float w1 = rd16(b, e + 6) / 65535.f, w2 = rd16(b, e + 8) / 65535.f;
                if (v >= nv) continue;
                for (auto& p : inf[v]) p.second *= (1.f - w1 - w2);
                inf[v].push_back({mapBone(bn1), w1});
                if (bn2 != 0xFFFF) inf[v].push_back({mapBone(bn2), w2});
            }
        }

        int part = 0;
        for (size_t p = ptr(mh + 0x18); p && part < 256; p = ptr(p + 0x1C), ++part) {
            Mesh mesh;
            mesh.srcOffset = p;
            mesh.ownerBone = bone;
            size_t matp = ptr(p + 8);
            mesh.material = matp ? loadMaterial(matp) : -1;
            mesh.name = m.bones[bone].name + " part " + std::to_string(part);
            mesh.cull = 1;
            int groups = rd16(b, p + 0x0C);
            size_t va = ptr(p + 0x10);
            size_t faces = ptr(p + 0x14);
            std::vector<int> attrs;
            int vstride = 0x18, tstride = 8;
            for (int i = 0; va && i < 16; ++i) {
                uint8_t a = rd8(b, va + i * 8);
                if (a == 0xFF) break;
                attrs.push_back(a);
                int st = rd8(b, va + i * 8 + 5);
                if (a == 9 && st) vstride = st;
                if (a == 13 && st) tstride = st;
                if (!mesh.attribs.empty()) mesh.attribs += ", ";
                mesh.attribs += a == 9 ? "POS" : a == 10 ? "NRM" : a == 25 ? "NBT" : a == 11 ? "CLR0" : a >= 13 && a <= 20 ? "TEX" + std::to_string(a - 13) : "attr" + std::to_string(a);
            }
            addF(mesh.fields, "Face groups", FieldType::U16, p + 0x0C, "", true);
            addF(mesh.fields, "Material pointer", FieldType::Hex32, p + 8, "", true);
            if (!faces) continue;
            std::map<std::array<int, 3>, uint32_t> dedupe;
            size_t o = faces;
            for (int g = 0; g < groups; ++g) {
                uint8_t op = rd8(b, o);
                uint16_t count = rd16(b, o + 1);
                o += 3;
                std::vector<uint32_t> corner;
                for (int v = 0; v < count; ++v) {
                    int pi = 0, ti = -1;
                    for (int a : attrs) {
                        uint16_t idx = rd16(b, o);
                        o += 2;
                        if (a == 9) pi = idx;
                        else if (a == 13) ti = idx;
                    }
                    std::array<int, 3> key{pi, ti, 0};
                    auto it = dedupe.find(key);
                    if (it != dedupe.end()) { corner.push_back(it->second); continue; }
                    Vertex vx;
                    if (pi < nv) {
                        size_t vo = verts + size_t(pi) * vstride;
                        vx.pos = {rdf(b, vo), rdf(b, vo + 4), rdf(b, vo + 8)};
                        if (vstride >= 0x18) vx.nrm = {rdf(b, vo + 12), rdf(b, vo + 16), rdf(b, vo + 20)};
                    }
                    if (ti >= 0 && uvData && ti < std::max(nuv, 1 << 16)) {
                        size_t to = uvData + size_t(ti) * tstride;
                        if (inRange(b, to, 8)) vx.uv[0] = {rdf(b, to), rdf(b, to + 4)};
                    }
                    if (weights && pi < nv && !inf[pi].empty()) {
                        vx.rigid = false;
                        vx.nInf = int(std::min<size_t>(4, inf[pi].size()));
                        for (int k = 0; k < vx.nInf; ++k) { vx.bone[k] = inf[pi][k].first; vx.weight[k] = inf[pi][k].second; }
                    } else {
                        vx.rigid = true;
                        vx.nInf = 1;
                        vx.bone[0] = bone;
                        vx.weight[0] = 1;
                    }
                    uint32_t id = uint32_t(mesh.verts.size());
                    mesh.verts.push_back(vx);
                    dedupe[key] = id;
                    corner.push_back(id);
                }
                auto tri = [&](uint32_t a, uint32_t c, uint32_t d) {
                    if (a == c || c == d || a == d) return;
                    mesh.indices.push_back(a); mesh.indices.push_back(c); mesh.indices.push_back(d);
                };
                switch (op & 0xF8) {
                    case 0x80:
                        for (size_t i = 0; i + 3 < corner.size(); i += 4) {
                            tri(corner[i], corner[i + 1], corner[i + 2]);
                            tri(corner[i], corner[i + 2], corner[i + 3]);
                        }
                        break;
                    case 0x90:
                        for (size_t i = 0; i + 2 < corner.size(); i += 3) tri(corner[i], corner[i + 1], corner[i + 2]);
                        break;
                    case 0x98:
                        for (size_t i = 0; i + 2 < corner.size(); ++i) {
                            if (i & 1) tri(corner[i + 1], corner[i], corner[i + 2]);
                            else tri(corner[i], corner[i + 1], corner[i + 2]);
                        }
                        break;
                    case 0xA0:
                        for (size_t i = 1; i + 1 < corner.size(); ++i) tri(corner[0], corner[i], corner[i + 1]);
                        break;
                    default:
                        m.notes.push_back("unknown PBR primitive opcode");
                        g = groups;
                        break;
                }
            }
            mesh.uvCount = uvData ? 1 : 0;
            m.meshes.push_back(std::move(mesh));
        }
    }

    // ------------------------------------------------------------ bones
    struct Pending { size_t node; int bone; };
    std::vector<Pending> meshNodes, animNodes;

    void walk(size_t o, int parent, int skel, int depth) {
        while (o && depth < 256) {
            Bone bn;
            uint32_t k = rd32(b, o);
            bn.sourceType = int(k);
            bn.kind = k == 2 ? BoneKind::SdrJoint : k == 3 ? BoneKind::SdrMesh : k == 0 ? BoneKind::SdrNull : BoneKind::SdrOther;
            bn.name = str(o + 4);
            int idField = rd16(b, o + 8);
            bn.flags = rd16(b, o + 0x0A);
            if (bn.name.empty()) bn.name = "node_" + std::to_string(idField);
            bn.parent = parent;
            bn.srcOffset = o;
            size_t pp = ptr(o + 0x0C), rp = ptr(o + 0x10), sp = ptr(o + 0x14);
            if (pp) { bn.trans = {rdf(b, pp), rdf(b, pp + 4), rdf(b, pp + 8)}; bn.transOffset = pp; }
            if (rp) { bn.rot = {rdf(b, rp), rdf(b, rp + 4), rdf(b, rp + 8)}; bn.rotOffset = rp; }
            if (sp) { bn.scale = {rdf(b, sp), rdf(b, sp + 4), rdf(b, sp + 8)}; bn.scaleOffset = sp; }
            addF(bn.fields, "Node type", FieldType::U32, o, "0 null, 2 joint, 3 skin/mesh", true);
            addF(bn.fields, "Index", FieldType::U16, o + 8, "", true);
            addF(bn.fields, "Flags", FieldType::Hex16, o + 0x0A);
            if (pp) { addF(bn.fields, "Translation X", FieldType::F32, pp); addF(bn.fields, "Translation Y", FieldType::F32, pp + 4); addF(bn.fields, "Translation Z", FieldType::F32, pp + 8); }
            if (rp) { addF(bn.fields, "Rotation X", FieldType::Angle, rp); addF(bn.fields, "Rotation Y", FieldType::Angle, rp + 4); addF(bn.fields, "Rotation Z", FieldType::Angle, rp + 8); }
            if (sp) { addF(bn.fields, "Scale X", FieldType::F32, sp); addF(bn.fields, "Scale Y", FieldType::F32, sp + 4); addF(bn.fields, "Scale Z", FieldType::F32, sp + 8); }
            if (k == 2) {
                bn.hasJointOrient = true;
                bn.jointOrient = {rdf(b, o + 0x34), rdf(b, o + 0x38), rdf(b, o + 0x3C)};
                bn.hasInvBind = true;
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c) bn.invBind.at(r, c) = rdf(b, o + 0x44 + size_t(r * 4 + c) * 4);
                addF(bn.fields, "Bone flags", FieldType::Hex32, o + 0x30);
                addF(bn.fields, "Joint orient X", FieldType::Angle, o + 0x34);
                addF(bn.fields, "Joint orient Y", FieldType::Angle, o + 0x38);
                addF(bn.fields, "Joint orient Z", FieldType::Angle, o + 0x3C);
            } else {
                size_t pv = ptr(o + 0x18);
                if (pv) {
                    bn.hasPivots = true;
                    bn.precomputedPivots = precomputedPivots;
                    auto v3 = [&](size_t a) { return Vec3(rdf(b, a), rdf(b, a + 4), rdf(b, a + 8)); };
                    bn.scalePivot = v3(pv); bn.scalePivotT = v3(pv + 12); bn.rotPivot = v3(pv + 24);
                    if (!precomputedPivots) bn.rotPivotT = v3(pv + 36);
                }
            }
            int idx = int(m.bones.size());
            if (parent >= 0) m.bones[parent].children.push_back(idx);
            m.bones.push_back(bn);
            boneById[{skel, idField}] = idx;
            if (k == 3 && ptr(o + 0x30)) meshNodes.push_back({ptr(o + 0x30), idx});
            if (ptr(o + 0x20)) animNodes.push_back({ptr(o + 0x20), idx});
            walk(ptr(o + 0x24), idx, skel, depth + 1);
            o = ptr(o + 0x28);
        }
    }

    float readVal(int type, size_t base, size_t index, size_t comp, int ncomp, size_t* where) {
        size_t sz = type == 5 || type == 6 ? 1 : type == 7 || type == 8 ? 2 : 4;
        size_t o = base + (index * ncomp + comp) * sz;
        if (where) *where = o;
        if (!inRange(b, o, sz)) return 0;
        switch (type) {
            case 5: return rd8(b, o);
            case 6: return rds8(b, o);
            case 7: return rd16(b, o);
            case 8: return rds16(b, o);
            default: return rdf(b, o);
        }
    }

    // Keyframes of one component of an SDR curve record (values, Hermite keys or a sampled track).
    void fillKeys(Curve& cv, int type, float scale, size_t kf, int c, int ncomp, float fps) {
        size_t vals = ptr(kf), ders = ptr(kf + 4);
        int nvals = rd16(b, kf + 8);
        size_t keys = ptr(kf + 0x10);
        int nkeys = rd16(b, kf + 0x14);
        int rate = rd16(b, kf + 0x16) & 0xFF;
                        if (nkeys > 0 && keys) {
                            for (int k = 0; k < nkeys; ++k) {
                                size_t ko = keys + size_t(k) * 0x0C;
                                Key key;
                                key.op = std::min<int>(2, rd16(b, ko));
                                int vi = rd16(b, ko + 2);
                                size_t where = SIZE_MAX;
                                key.value = readVal(type, vals, size_t(vi), size_t(c), ncomp, &where) / scale;
                                if (ders) {
                                    int dl = rd16(b, ko + 4), dr = rd16(b, ko + 6);
                                    if (ncomp > 1) {
                                        key.tanIn = rdf(b, ders + (size_t(dl) * ncomp + c) * 4);
                                        key.tanOut = rdf(b, ders + (size_t(dr) * ncomp + c) * 4);
                                    } else {
                                        key.tanIn = rdf(b, ders + size_t(dl) * 4);
                                        key.tanOut = rdf(b, ders + size_t(dr) * 4);
                                    }
                                }
                                key.frame = rdf(b, ko + 8) * fps;
                                cv.keys.push_back(key);
                                cv.valueOffsets.push_back(where);
                            }
                        } else if (nvals > 0 && vals && rate > 0) {
                            for (int k = 0; k < nvals; ++k) {
                                Key key;
                                key.op = 0;  // sampled ("baked") tracks hold each sample (constant), as in the reference importer
                                size_t where = SIZE_MAX;
                                key.value = readVal(type, vals, size_t(k), size_t(c), ncomp, &where) / scale;
                                key.frame = (0.5f + float(k - 1)) / float(rate) * fps;
                                cv.keys.push_back(key);
                                cv.valueOffsets.push_back(where);
                            }
                        }
    }

    // PBR material curves (material +0x84): a linked list of per-action nodes
    // {u16 action, u16 count, curve records, f32, next}. Record bytes: [1] target
    // (0x14 texture translation, 0x1B texture-slot colour), [2] axis (1..3),
    // [3] texture slot, [6] value type, [7] fixed-point exponent, [8] keyframes.
    std::vector<std::pair<int, size_t>> matAnimNodes;  // (material, first node)
    void loadMaterialAnims(int skelActions) {
        for (auto& [mi, first] : matAnimNodes) {
            int guard = 0;
            for (size_t e = first; e && guard < 512; e = ptr(e + 0x0C), ++guard) {
                int action = rd16(b, e), nfc = rd16(b, e + 2);
                size_t list = ptr(e + 4);
                if (action >= skelActions || !list) continue;
                Animation& A = m.anims[animBase + action];
                for (int i = 0; i < nfc; ++i) {
                    size_t f = list + size_t(i) * 0x10;
                    int target = rd8(b, f + 1), axis = rd8(b, f + 2), slot = rd8(b, f + 3), type = rd8(b, f + 6), ex = rd8(b, f + 7);
                    size_t kf = ptr(f + 8);
                    int chn = 0;
                    if (target == 0x14 && axis == 1) chn = TC_TRAU;
                    else if (target == 0x14 && axis == 2) chn = TC_TRAV;
                    else if (target == 0x1B && axis >= 1 && axis <= 4) chn = TC_COLR + axis - 1;
                    if (!chn || !kf || slot >= int(m.materials[mi].layers.size())) {
                        m.notes.push_back("material curve not decoded: target 0x" + std::to_string(target) + " axis " + std::to_string(axis));
                        continue;
                    }
                    bool isFloat = type == 0 || type == 2;
                    float scale = isFloat ? 1.f : float(1u << ex);
                    if (chn >= TC_COLR) scale *= 255.f;  // u8 colour -> 0..1
                    Curve cv;
                    cv.kind = CurveKind::SdrHermite;
                    cv.channel = chn;
                    cv.valueFormat = type;
                    cv.valueScale = scale;
                    static const char* names[] = {"", "image", "U", "V", "", "", "", "", "", "", "R", "G", "B", "A"};
                    cv.desc = m.materials[mi].name + ".slot" + std::to_string(slot) + "." + (chn < 14 ? names[chn] : "?");
                    fillKeys(cv, type, scale, kf, 0, 1, A.fps);
                    if (cv.keys.empty()) continue;  // (material curves never lengthen the action)
                    TexTrack* tt = nullptr;
                    for (auto& t : A.texs) if (t.material == mi && t.layer == slot) tt = &t;
                    if (!tt) { A.texs.push_back(TexTrack()); tt = &A.texs.back(); tt->material = mi; tt->layer = slot; }
                    tt->curves.push_back({chn, std::move(cv)});
                }
            }
        }
    }

    void loadAnims(int skelActions) {
        for (auto& an : animNodes) {
            int guard = 0;
            for (size_t e = an.node; e && guard < 512; e = ptr(e + 0x0C), ++guard) {
                int action = rd16(b, e);
                int nfc = rd16(b, e + 2);
                size_t list = ptr(e + 4);
                if (action >= skelActions || !list) continue;
                Animation& A = m.anims[animBase + action];
                BoneTrack bt;
                bt.bone = an.bone;
                for (int i = 0; i < nfc; ++i) {
                    size_t f = list + size_t(i) * 0x10;
                    int comp = rd8(b, f + 1), axis = rd8(b, f + 2), type = rd8(b, f + 6), ex = rd8(b, f + 7);
                    size_t kf = ptr(f + 8);
                    if (comp > 2 || !kf || axis > 3) continue;
                    int ncomp = type == 2 ? 4 : axis == 0 ? 3 : 1;
                    bool isFloat = type == 0 || type == 2;
                    float scale = isFloat ? 1.f : float(1u << ex);
                    for (int c = 0; c < ncomp; ++c) {
                        Curve cv;
                        cv.kind = CurveKind::SdrHermite;
                        if (type == 2) cv.channel = CH_QUATX + c;
                        else cv.channel = comp * 3 + (axis == 0 ? c : axis - 1);
                        static const int remap[3] = {1, 0, 2};  // comp: 0 translate, 1 rotate, 2 scale
                        if (type != 2) {
                            int group = remap[comp];  // our order: rot(0) trans(1) scale(2)
                            cv.channel = group * 3 + (axis == 0 ? c : axis - 1);
                        }
                        cv.valueFormat = type;
                        cv.valueScale = scale;
                        cv.desc = m.bones[an.bone].name + "." + channelName(cv.channel);
                        fillKeys(cv, type, scale, kf, c, ncomp, A.fps);
                        if (!cv.keys.empty()) {
                            A.frameCount = std::max(A.frameCount, cv.keys.back().frame);
                            bt.curves.push_back(std::move(cv));
                        }
                    }
                }
                if (!bt.curves.empty()) A.bones.push_back(std::move(bt));
            }
        }
    }

    void run() {
        uint8_t idk = rd8(b, 0);
        uint16_t idk1 = rd16(b, 2);
        uint8_t idk2 = rd8(b, 4);
        precomputedPivots = idk < 1 || idk1 < 3 || idk2 == 0;
        size_t skelList = ptr(8), texList = ptr(0x0C), matList = ptr(0x14);
        int nSkel = rd16(b, 0x18), nTex = rd16(b, 0x1A), nMat = rd16(b, 0x1E);
        Fields hdr;
        addF(hdr, "Skeleton count", FieldType::U16, 0x18, "", true);
        addF(hdr, "Texture count", FieldType::U16, 0x1A, "", true);
        addF(hdr, "Material count", FieldType::U16, 0x1E, "", true);
        m.extraFields.push_back({"SDR header", hdr});
        for (int i = 0; i < nTex && texList; ++i) {
            size_t t = ptr(texList + i * 4);
            if (t) loadTexture(t);
        }
        for (int i = 0; i < nMat && matList; ++i) {
            size_t mt = ptr(matList + i * 4);
            if (mt) loadMaterial(mt);
        }
        for (int s = 0; s < nSkel && skelList; ++s) {
            size_t sk = ptr(skelList + s * 4);
            if (!sk) continue;
            std::string skName = str(sk);
            int nActions = rd16(b, sk + 8);
            size_t actions = ptr(sk + 0x0C);
            animBase = m.anims.size();
            for (int a = 0; a < nActions; ++a) {
                Animation A;
                size_t ao = actions + size_t(a) * 0x30;
                A.srcOffset = ao;
                A.name = actions ? str(ao) : "action_" + std::to_string(a);
                A.fps = 60.f;
                addF(A.fields, "Marker 0x04 (s)", FieldType::F32, ao + 4, "Event time inside the clip (e.g. hit frame)");
                addF(A.fields, "Marker 0x08 (s)", FieldType::F32, ao + 8, "Second event / loop time inside the clip");
                addF(A.fields, "Length (s)", FieldType::F32, ao + 0x0C, "Clip length; frames = seconds x 60");
                m.anims.push_back(A);
            }
            meshNodes.clear();
            animNodes.clear();
            walk(ptr(sk + 0x10), -1, s, 0);
            for (auto& mn : meshNodes) {
                try { loadMesh(mn.node, mn.bone, s); }
                catch (const std::exception& e) { m.notes.push_back(std::string("mesh parse error: ") + e.what()); }
            }
            loadAnims(nActions);
            if (s == 0) loadMaterialAnims(nActions);  // material curves are indexed by the first skeleton's actions
            // Clip length: the action header's end time (+0x0C, seconds). The curves
            // are cut from one long timeline shared by all actions and still hold
            // keys of the neighbouring clips (negative times and past the end), so
            // the last key is only a fallback for actions without a length.
            for (size_t a = animBase; a < m.anims.size(); ++a) {
                Animation& A = m.anims[a];
                float end = rdf(b, A.srcOffset + 0x0C) * A.fps, mid = rdf(b, A.srcOffset + 8) * A.fps;
                if (!std::isfinite(end) || end <= 0) end = std::isfinite(mid) && mid > 0 ? mid : 0;
                if (end > 0) A.frameCount = end;
            }
            m.notes.push_back("skeleton '" + skName + "': " + std::to_string(nActions) + " actions");
        }
    }
};

}  // namespace

bool looksLikeSdr(const Bytes& d) {
    if (d.size() < 0x40) return false;
    uint32_t skel = rd32(d, 8), tex = rd32(d, 0x0C), mat = rd32(d, 0x14);
    return d[0] <= 2 && skel && skel < d.size() && tex < d.size() && mat < d.size() && rd16(d, 0x18) > 0 &&
           rd16(d, 0x18) < 16;
}

void loadSdr(const Bytes& data, Model& model) {
    model.container = "SDR (Battle Revolution)";
    SdrLoader L(data, model);
    L.run();
}

bool sdrWriteKeyValue(Bytes& data, const Curve& c, size_t k, float value) {
    if (k >= c.valueOffsets.size() || c.valueOffsets[k] == SIZE_MAX) return false;
    size_t o = c.valueOffsets[k];
    float raw = value * c.valueScale;
    switch (c.valueFormat) {
        case 5: wr8(data, o, uint8_t(std::clamp(std::lround(raw), 0L, 255L))); return true;
        case 6: wr8(data, o, uint8_t(int8_t(std::clamp(std::lround(raw), -128L, 127L)))); return true;
        case 7: wr16(data, o, uint16_t(std::clamp(std::lround(raw), 0L, 65535L))); return true;
        case 8: wr16(data, o, uint16_t(int16_t(std::clamp(std::lround(raw), -32768L, 32767L)))); return true;
        default: wrf(data, o, raw); return true;
    }
}

}  // namespace fv
