#include "hsd.h"

#include <cmath>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>

#include "gxtexture.h"

namespace fv {

namespace {

enum : uint32_t {
    JOBJ_SKELETON = 1 << 0, JOBJ_SKELETON_ROOT = 1 << 1, JOBJ_ENVELOPE_MODEL = 1 << 2,
    JOBJ_HIDDEN = 1 << 4, JOBJ_PTCL = 1 << 5, JOBJ_SPLINE = 1 << 14, JOBJ_USE_QUAT = 1 << 17,
};
enum GXAttr { GX_PNMTXIDX = 0, GX_TEX0MTX = 1, GX_TEX7MTX = 8, GX_POS = 9, GX_NRM = 10, GX_CLR0 = 11, GX_CLR1 = 12,
              GX_TEX0 = 13, GX_TEX7 = 20, GX_NBT = 25, GX_NULL = 0xFF };

struct Attr {
    uint32_t name, type, compCnt, compType;
    int scale;
    int stride;
    size_t data;  // absolute (0 = none)
    size_t descOff;
};

const char* attrName(uint32_t n) {
    static const char* t[] = {"PNMTXIDX", "TEX0MTXIDX", "TEX1MTXIDX", "TEX2MTXIDX", "TEX3MTXIDX", "TEX4MTXIDX", "TEX5MTXIDX",
                              "TEX6MTXIDX", "TEX7MTXIDX", "POS", "NRM", "CLR0", "CLR1", "TEX0", "TEX1", "TEX2", "TEX3",
                              "TEX4", "TEX5", "TEX6", "TEX7"};
    if (n < 21) return t[n];
    if (n == GX_NBT) return "NBT";
    return "?";
}

class Dat {
public:
    Dat(const Bytes& b, size_t base) : b(b), base(base) {
        if (!inRange(b, base, 0x20)) throw FormatError("DAT header out of range");
        fileSize = rd32(b, base);
        dataSize = rd32(b, base + 4);
        relocCount = rd32(b, base + 8);
        rootCount = rd32(b, base + 12);
        refCount = rd32(b, base + 16);
        data = base + 0x20;
        if (!inRange(b, data, dataSize)) throw FormatError("DAT data section out of range");
        size_t relocTab = data + dataSize;
        for (uint32_t i = 0; i < relocCount && inRange(b, relocTab + i * 4, 4); ++i)
            relocs.insert(rd32(b, relocTab + i * 4));
        size_t rootTab = relocTab + size_t(relocCount) * 4;
        size_t strTab = rootTab + size_t(rootCount + refCount) * 8;
        for (uint32_t i = 0; i < rootCount; ++i) {
            uint32_t o = rd32(b, rootTab + i * 8), s = rd32(b, rootTab + i * 8 + 4);
            roots.push_back({rdstr(b, strTab + s), data + o});
        }
    }
    // Pointer stored at absolute offset `at`; returns absolute target or 0.
    size_t ptr(size_t at) const {
        if (at < data || at + 4 > data + dataSize) return 0;
        uint32_t v = rd32(b, at);
        if (!relocs.empty() && !relocs.count(uint32_t(at - data))) return 0;
        if (relocs.empty() && v == 0) return 0;
        if (v >= dataSize) return 0;
        return data + v;
    }
    bool isPtr(size_t at) const { return relocs.count(uint32_t(at - data)) != 0; }

    const Bytes& b;
    size_t base, data;
    uint32_t fileSize, dataSize, relocCount, rootCount, refCount;
    std::set<uint32_t> relocs;
    std::vector<HsdRoot> roots;
};

void addF(Fields& f, const std::string& label, FieldType t, size_t off, const std::string& tip = {}, bool ro = false) {
    f.push_back({label, t, off, tip, ro});
}

struct Loader {
    const Bytes& b;
    Dat dat;
    Model& m;
    std::unordered_map<size_t, int> jobjIndex;     // jobj abs -> bone
    std::vector<size_t> jobjOffsets;               // bone -> jobj abs
    std::unordered_map<size_t, int> mobjIndex;     // mobj abs -> material
    std::map<std::pair<size_t, size_t>, int> imageIndex;  // (data, tlut) -> image
    // (jobj bone, dobj index, pobj index) -> mesh
    std::map<std::tuple<int, int, int>, int> pobjMesh;
    std::map<std::pair<int, int>, int> dobjMaterial;  // (bone, dobj idx) -> material

    Loader(const Bytes& b, size_t datOff, Model& m) : b(b), dat(b, datOff), m(m) {}

    // ----------------------------------------------------------- textures
    int loadImage(size_t img, size_t tlut) {
        auto key = std::make_pair(img, tlut);
        auto it = imageIndex.find(key);
        if (it != imageIndex.end()) return it->second;
        Image im;
        im.srcOffset = img;
        size_t dataPtr = dat.ptr(img);
        im.width = rd16(b, img + 4);
        im.height = rd16(b, img + 6);
        im.format = int(rd32(b, img + 8));
        uint32_t mip = rd32(b, img + 0x0C);
        float maxLod = rdf(b, img + 0x14);
        im.mipLevels = mip ? std::max(1, int(maxLod) + 1) : 1;
        im.dataOffset = dataPtr;
        size_t cap = 0;
        int w = im.width, h = im.height;
        for (int l = 0; l < im.mipLevels; ++l) {
            cap += gx::imageSize(im.format, w, h);
            w = std::max(1, w / 2); h = std::max(1, h / 2);
        }
        im.dataCapacity = cap;
        const uint8_t* pal = nullptr;
        size_t palLen = 0;
        if (tlut) {
            im.palOffset = dat.ptr(tlut);
            im.palFormat = int(rd32(b, tlut + 4));
            im.palCount = rd16(b, tlut + 0x0C);
            if (im.palOffset && inRange(b, im.palOffset, im.palCount * 2)) {
                pal = &b[im.palOffset];
                palLen = im.palCount * 2;
            }
        }
        im.name = "tex_" + std::to_string(m.images.size()) + "_" + gx::texFmtName(im.format);
        if (dataPtr && gx::isKnownFormat(im.format) && im.width > 0 && im.height > 0 && im.width <= 4096 &&
            im.height <= 4096) {
            size_t avail = b.size() - dataPtr;
            im.rgba = gx::decode(im.format, &b[dataPtr], std::min(avail, gx::imageSize(im.format, im.width, im.height)),
                                 im.width, im.height, pal, palLen, im.palFormat);
        } else {
            im.rgba.assign(size_t(std::max(1, im.width)) * std::max(1, im.height) * 4, 255);
            m.notes.push_back("unsupported image at 0x" + std::to_string(img));
        }
        addF(im.fields, "Width", FieldType::U16, img + 4, "Changing size requires a matching replacement image", true);
        addF(im.fields, "Height", FieldType::U16, img + 6, "", true);
        addF(im.fields, "GX format", FieldType::U32, img + 8, "", true);
        addF(im.fields, "Mipmap", FieldType::U32, img + 0x0C, "", true);
        addF(im.fields, "Min LOD", FieldType::F32, img + 0x10);
        addF(im.fields, "Max LOD", FieldType::F32, img + 0x14, "", true);
        if (tlut) {
            addF(im.fields, "TLUT format", FieldType::U32, tlut + 4, "", true);
            addF(im.fields, "TLUT colors", FieldType::U16, tlut + 0x0C, "", true);
        }
        int idx = int(m.images.size());
        m.images.push_back(std::move(im));
        imageIndex[key] = idx;
        return idx;
    }

    void loadTev(size_t t, TevStage& s, Fields& f) {
        s.colorOp = rd8(b, t); s.alphaOp = rd8(b, t + 1);
        s.colorBias = rd8(b, t + 2); s.alphaBias = rd8(b, t + 3);
        s.colorScale = rd8(b, t + 4); s.alphaScale = rd8(b, t + 5);
        s.colorClamp = rd8(b, t + 6); s.alphaClamp = rd8(b, t + 7);
        s.ca = rd8(b, t + 8); s.cb = rd8(b, t + 9); s.cc = rd8(b, t + 10); s.cd = rd8(b, t + 11);
        s.aa = rd8(b, t + 12); s.ab = rd8(b, t + 13); s.ac = rd8(b, t + 14); s.ad = rd8(b, t + 15);
        auto col = [&](size_t o) { return Vec4(rd8(b, o) / 255.f, rd8(b, o + 1) / 255.f, rd8(b, o + 2) / 255.f, rd8(b, o + 3) / 255.f); };
        s.konst = col(t + 0x10); s.tev0 = col(t + 0x14); s.tev1 = col(t + 0x18);
        s.active = rd32(b, t + 0x1C);
        addF(f, "TEV color op", FieldType::U8, t);
        addF(f, "TEV alpha op", FieldType::U8, t + 1);
        addF(f, "TEV color bias", FieldType::U8, t + 2);
        addF(f, "TEV color scale", FieldType::U8, t + 4);
        addF(f, "TEV color A", FieldType::U8, t + 8, "8 TEXC 9 TEXA 12 ONE 13 HALF 15 ZERO, 0x80|n KONST/TEV");
        addF(f, "TEV color B", FieldType::U8, t + 9);
        addF(f, "TEV color C", FieldType::U8, t + 10);
        addF(f, "TEV color D", FieldType::U8, t + 11);
        addF(f, "TEV alpha A", FieldType::U8, t + 12);
        addF(f, "TEV alpha B", FieldType::U8, t + 13);
        addF(f, "TEV alpha C", FieldType::U8, t + 14);
        addF(f, "TEV alpha D", FieldType::U8, t + 15);
        addF(f, "TEV konst", FieldType::RGBA8, t + 0x10);
        addF(f, "TEV reg0", FieldType::RGBA8, t + 0x14);
        addF(f, "TEV reg1", FieldType::RGBA8, t + 0x18);
        addF(f, "TEV active", FieldType::Hex32, t + 0x1C);
    }

    int loadMaterial(size_t mobj, int bone, int dobjIdx) {
        auto it = mobjIndex.find(mobj);
        if (it != mobjIndex.end()) return it->second;
        Material mt;
        mt.srcOffset = mobj;
        mt.name = "MOBJ_" + std::to_string(m.materials.size()) + " (joint " + std::to_string(bone) + ")";
        mt.generatedName = true;
        mt.renderFlags = rd32(b, mobj + 4);
        uint32_t rf = mt.renderFlags;
        mt.useConstant = rf & 1;
        mt.useVertexColor = rf & 2;
        mt.useDiffuse = rf & 4;
        mt.useSpecular = rf & 8;
        mt.lighting = (rf & 4) != 0;
        mt.xlu = rf & (1u << 30);
        mt.zUpdate = !(rf & (1u << 29));
        addF(mt.fields, "Render flags", FieldType::Hex32, mobj + 4,
             "bit0 constant, 1 vertex, 2 diffuse, 3 specular, 4-11 TEX0-7, 12 toon, 13-14 alpha, 29 no-zupdate, 30 XLU");
        size_t mat = dat.ptr(mobj + 0x0C);
        if (mat) {
            auto col = [&](size_t o) { return Vec4(rd8(b, o) / 255.f, rd8(b, o + 1) / 255.f, rd8(b, o + 2) / 255.f, rd8(b, o + 3) / 255.f); };
            mt.ambient = col(mat);
            mt.diffuse = col(mat + 4);
            mt.specular = col(mat + 8);
            mt.alpha = rdf(b, mat + 0x0C);
            mt.shininess = rdf(b, mat + 0x10);
            addF(mt.fields, "Ambient", FieldType::RGBA8, mat);
            addF(mt.fields, "Diffuse", FieldType::RGBA8, mat + 4);
            addF(mt.fields, "Specular", FieldType::RGBA8, mat + 8);
            addF(mt.fields, "Alpha", FieldType::F32, mat + 0x0C);
            addF(mt.fields, "Shininess", FieldType::F32, mat + 0x10);
        }
        size_t pe = dat.ptr(mobj + 0x14);
        if (pe) {
            mt.hasPE = true;
            mt.alphaRef0 = rd8(b, pe + 1); mt.alphaRef1 = rd8(b, pe + 2);
            mt.blendMode = rd8(b, pe + 4); mt.srcFactor = rd8(b, pe + 5); mt.dstFactor = rd8(b, pe + 6);
            mt.depthFunc = rd8(b, pe + 8); mt.alphaComp0 = rd8(b, pe + 9); mt.alphaOp = rd8(b, pe + 0x0A);
            mt.alphaComp1 = rd8(b, pe + 0x0B);
            uint8_t pf = rd8(b, pe);
            mt.peFlags = pf;
            mt.zUpdate = (pf & (1 << 5)) != 0;
            addF(mt.fields, "PE flags", FieldType::U8, pe, "1 color upd, 2 alpha upd, 4 dst alpha, 8 before tex, 16 compare, 32 zupdate, 64 dither");
            addF(mt.fields, "PE alpha ref0", FieldType::U8, pe + 1);
            addF(mt.fields, "PE alpha ref1", FieldType::U8, pe + 2);
            addF(mt.fields, "PE blend mode", FieldType::U8, pe + 4, "0 none 1 blend 2 logic 3 subtract");
            addF(mt.fields, "PE src factor", FieldType::U8, pe + 5, "0 zero 1 one 2 srcclr 3 invsrcclr 4 srcalpha 5 invsrcalpha 6 dstalpha 7 invdstalpha");
            addF(mt.fields, "PE dst factor", FieldType::U8, pe + 6);
            addF(mt.fields, "PE depth func", FieldType::U8, pe + 8, "0 never 1 less 2 equal 3 lequal 4 greater 5 nequal 6 gequal 7 always");
            addF(mt.fields, "PE alpha comp0", FieldType::U8, pe + 9);
            addF(mt.fields, "PE alpha op", FieldType::U8, pe + 0x0A, "0 and 1 or 2 xor 3 xnor");
            addF(mt.fields, "PE alpha comp1", FieldType::U8, pe + 0x0B);
        }
        // texture layers
        int li = 0;
        for (size_t t = dat.ptr(mobj + 8); t && li < 8; t = dat.ptr(t + 4), ++li) {
            TexLayer L;
            L.srcOffset = t;
            L.texMapId = int(rd32(b, t + 8));
            int gensrc = int(rd32(b, t + 0x0C));
            L.texGenSrc = gensrc;
            L.uvSet = (gensrc >= 4 && gensrc <= 11) ? gensrc - 4 : 0;
            L.rot = {rdf(b, t + 0x10), rdf(b, t + 0x14), rdf(b, t + 0x18)};
            L.scale = {rdf(b, t + 0x1C), rdf(b, t + 0x20), rdf(b, t + 0x24)};
            L.trans = {rdf(b, t + 0x28), rdf(b, t + 0x2C), rdf(b, t + 0x30)};
            L.wrapS = int(rd32(b, t + 0x34));
            L.wrapT = int(rd32(b, t + 0x38));
            L.repeatS = std::max<int>(1, rd8(b, t + 0x3C));
            L.repeatT = std::max<int>(1, rd8(b, t + 0x3D));
            L.flags = rd32(b, t + 0x40);
            L.coordType = int(L.flags & 0xF);
            L.lmDiffuse = L.flags & (1 << 4);
            L.lmSpecular = L.flags & (1 << 5);
            L.lmAmbient = L.flags & (1 << 6);
            L.lmExt = L.flags & (1 << 7);
            L.colorOp = int((L.flags >> 16) & 0xF);
            L.alphaOp = int((L.flags >> 20) & 0xF);
            L.bump = L.flags & (1 << 24);
            L.blend = rdf(b, t + 0x44);
            L.magFilter = int(rd32(b, t + 0x48));
            size_t img = dat.ptr(t + 0x4C), tl = dat.ptr(t + 0x50);
            if (img) L.image = loadImage(img, tl);
            size_t tev = dat.ptr(t + 0x58);
            L.name = "TOBJ " + std::to_string(li) + " (texmap " + std::to_string(L.texMapId) + ")";
            addF(L.fields, "Tex map id", FieldType::U32, t + 8);
            addF(L.fields, "Tex gen src", FieldType::U32, t + 0x0C, "4 = TEX0, 5 = TEX1 ... 1 = normal");
            addF(L.fields, "Rotate X", FieldType::F32, t + 0x10);
            addF(L.fields, "Rotate Y", FieldType::F32, t + 0x14);
            addF(L.fields, "Rotate Z", FieldType::F32, t + 0x18);
            addF(L.fields, "Scale U", FieldType::F32, t + 0x1C);
            addF(L.fields, "Scale V", FieldType::F32, t + 0x20);
            addF(L.fields, "Translate U", FieldType::F32, t + 0x28);
            addF(L.fields, "Translate V", FieldType::F32, t + 0x2C);
            addF(L.fields, "Wrap S", FieldType::U32, t + 0x34, "0 clamp 1 repeat 2 mirror");
            addF(L.fields, "Wrap T", FieldType::U32, t + 0x38, "0 clamp 1 repeat 2 mirror");
            addF(L.fields, "Repeat S", FieldType::U8, t + 0x3C);
            addF(L.fields, "Repeat T", FieldType::U8, t + 0x3D);
            addF(L.fields, "Flags", FieldType::Hex32, t + 0x40,
                 "bits0-3 coord (0 UV 1 reflection 2 highlight 3 shadow 4 toon 5 gradation); 4 diffuse 5 specular 6 ambient 7 ext lightmap; "
                 "16-19 colormap (1 alphamask 2 rgbmask 3 blend 4 modulate 5 replace 6 pass 7 add 8 sub); 20-23 alphamap; 24 bump");
            addF(L.fields, "Blending", FieldType::F32, t + 0x44);
            addF(L.fields, "Mag filter", FieldType::U32, t + 0x48, "0 near 1 linear");
            if (tev) {
                L.hasTev = true;
                loadTev(tev, L.tev, L.fields);
            }
            mt.layers.push_back(std::move(L));
        }
        int idx = int(m.materials.size());
        m.materials.push_back(std::move(mt));
        mobjIndex[mobj] = idx;
        (void)dobjIdx;
        return idx;
    }

    // -------------------------------------------------------- geometry
    std::vector<Attr> readAttrs(size_t a) {
        std::vector<Attr> v;
        for (int i = 0; i < 32 && a; ++i, a += 0x18) {
            Attr at;
            at.descOff = a;
            at.name = rd32(b, a);
            if (at.name == GX_NULL) break;
            at.type = rd32(b, a + 4);
            at.compCnt = rd32(b, a + 8);
            at.compType = rd32(b, a + 0x0C);
            at.scale = rd8(b, a + 0x10);
            at.stride = rd16(b, a + 0x12);
            at.data = dat.ptr(a + 0x14);
            v.push_back(at);
        }
        return v;
    }

    static int compSize(uint32_t ct) { return ct == 0 || ct == 1 ? 1 : ct == 2 || ct == 3 ? 2 : 4; }
    static int colorSize(uint32_t ct) {
        switch (ct) { case 0: return 2; case 1: return 3; case 2: return 4; case 3: return 2; case 4: return 3; default: return 4; }
    }
    int numComps(const Attr& a) const {
        switch (a.name) {
            case GX_POS: return a.compCnt == 0 ? 2 : 3;
            case GX_NRM: return a.compCnt == 0 ? 3 : 9;
            case GX_NBT: return 9;
            default:
                if (a.name >= GX_TEX0 && a.name <= GX_TEX7) return a.compCnt == 0 ? 1 : 2;
                return 0;
        }
    }
    // Direct value size in the display list.
    int directSize(const Attr& a) const {
        if (a.name <= GX_TEX7MTX) return 1;
        if (a.name == GX_CLR0 || a.name == GX_CLR1) return colorSize(a.compType);
        return numComps(a) * compSize(a.compType);
    }
    void readColor(const Attr& a, size_t o, Vec4& c) {
        auto u = [&](int i) { return rd8(b, o + i) / 255.f; };
        switch (a.compType) {
            case 0: { uint16_t v = rd16(b, o); c = {((v >> 11) & 31) / 31.f, ((v >> 5) & 63) / 63.f, (v & 31) / 31.f, 1}; break; }
            case 1: c = {u(0), u(1), u(2), 1}; break;
            case 2: c = {u(0), u(1), u(2), 1}; break;
            case 3: { uint16_t v = rd16(b, o); c = {((v >> 12) & 15) / 15.f, ((v >> 8) & 15) / 15.f, ((v >> 4) & 15) / 15.f, (v & 15) / 15.f}; break; }
            case 4: { uint32_t v = uint32_t(rd8(b, o)) << 16 | rd8(b, o + 1) << 8 | rd8(b, o + 2);
                      c = {((v >> 18) & 63) / 63.f, ((v >> 12) & 63) / 63.f, ((v >> 6) & 63) / 63.f, (v & 63) / 63.f}; break; }
            default: c = {u(0), u(1), u(2), u(3)}; break;
        }
    }
    void readComps(const Attr& a, size_t o, float* out, int n) {
        float sc = 1.f / float(1 << a.scale);
        int cs = compSize(a.compType);
        for (int i = 0; i < n; ++i) {
            size_t p = o + size_t(i) * cs;
            switch (a.compType) {
                case 0: out[i] = rd8(b, p) * sc; break;
                case 1: out[i] = rds8(b, p) * sc; break;
                case 2: out[i] = rd16(b, p) * sc; break;
                case 3: out[i] = rds16(b, p) * sc; break;
                default: out[i] = rdf(b, p); break;
            }
        }
    }
    void fetch(const Attr& a, uint32_t idx, float* out, int n) {
        if (!a.data) { for (int i = 0; i < n; ++i) out[i] = 0; return; }
        size_t o = a.data + size_t(idx) * a.stride;
        readComps(a, o, out, n);
    }

    struct RawVtx {
        uint32_t idx[32];
        size_t directOff[32];
    };

    void loadPobj(size_t pobj, int bone, int dobjIdx, int pobjIdx, int material) {
        size_t attrOff = dat.ptr(pobj + 8);
        uint16_t pflags = rd16(b, pobj + 0x0C);
        size_t dlSize = size_t(rd16(b, pobj + 0x0E)) * 32;
        size_t dl = dat.ptr(pobj + 0x10);
        if (!attrOff || !dl) return;
        std::vector<Attr> attrs = readAttrs(attrOff);
        int ptype = (pflags >> 12) & 3;
        size_t ref = dat.ptr(pobj + 0x14);

        Mesh mesh;
        mesh.srcOffset = pobj;
        mesh.material = material;
        mesh.ownerBone = bone;
        mesh.name = "J" + std::to_string(bone) + " D" + std::to_string(dobjIdx) + " P" + std::to_string(pobjIdx);
        mesh.cull = ((pflags >> 15) & 1) | (((pflags >> 14) & 1) << 1);
        for (auto& a : attrs) {
            if (!mesh.attribs.empty()) mesh.attribs += ", ";
            mesh.attribs += attrName(a.name);
            mesh.attribs += a.type == 1 ? "(direct)" : a.type == 2 ? "(idx8)" : a.type == 3 ? "(idx16)" : "";
            if (a.name >= GX_TEX0 && a.name <= GX_TEX7) mesh.uvCount = std::max<int>(mesh.uvCount, int(a.name - GX_TEX0) + 1);
            if (a.name == GX_CLR0) mesh.hasColor = true;
        }
        addF(mesh.fields, "POBJ flags", FieldType::Hex16, pobj + 0x0C, "", true);
        addF(mesh.fields, "Display list blocks", FieldType::U16, pobj + 0x0E, "", true);

        // envelopes
        struct Env { std::vector<std::pair<int, float>> w; };
        std::vector<Env> envs;
        bool ownerIsSkelRoot = (rd32(b, jobjOffsets[bone] + 4) & JOBJ_SKELETON_ROOT) != 0;
        if (ptype == 2 && ref) {
            for (size_t e = 0; e < 64; ++e) {
                size_t ep = dat.ptr(ref + e * 4);
                if (!ep) break;
                Env env;
                for (size_t k = 0; k < 16; ++k) {
                    size_t j = dat.ptr(ep + k * 8);
                    if (!j) break;
                    float w = rdf(b, ep + k * 8 + 4);
                    auto it = jobjIndex.find(j);
                    env.w.push_back({it != jobjIndex.end() ? it->second : bone, w});
                }
                envs.push_back(env);
            }
            if (!ownerIsSkelRoot) mesh.preBone = bone;
        }
        int rigidBone = bone;
        bool rigidUsesBind = false;
        if (ptype == 0 && ref) {
            auto it = jobjIndex.find(ref);
            if (it != jobjIndex.end()) { rigidBone = it->second; rigidUsesBind = m.bones[rigidBone].hasInvBind; }
        }
        // shape set
        size_t shapeSet = ptype == 1 ? ref : 0;
        int shapeCount = 0;
        std::vector<size_t> shapeIdxArrays;
        Attr shapePos{};
        bool haveShapePos = false;
        if (shapeSet) {
            shapeCount = rd16(b, shapeSet + 2);
            size_t posDesc = dat.ptr(shapeSet + 8);
            if (posDesc) { auto v = readAttrs(posDesc); if (!v.empty()) { shapePos = v[0]; haveShapePos = true; } }
            size_t arr = dat.ptr(shapeSet + 0x0C);
            for (int i = 0; i < shapeCount && arr; ++i) shapeIdxArrays.push_back(dat.ptr(arr + i * 4));
            mesh.morphs.resize(shapeCount);
            for (int i = 0; i < shapeCount; ++i) mesh.morphs[i].name = "shape " + std::to_string(i);
        }

        // parse display list
        size_t end = dl + dlSize;
        size_t o = dl;
        std::map<std::vector<uint32_t>, uint32_t> dedupe;
        int posAttr = -1;
        for (size_t i = 0; i < attrs.size(); ++i) if (attrs[i].name == GX_POS) posAttr = int(i);
        while (o + 3 <= end && o + 3 <= b.size()) {
            uint8_t op = rd8(b, o);
            if (op == 0) break;
            uint16_t count = rd16(b, o + 1);
            o += 3;
            uint8_t prim = op & 0xF8;
            std::vector<uint32_t> corner;
            corner.reserve(count);
            for (uint16_t v = 0; v < count; ++v) {
                std::vector<uint32_t> key(attrs.size() * 3, 0);
                Vertex vx;
                uint32_t pnmtx = 0;
                uint32_t posIndex = 0;
                for (size_t ai = 0; ai < attrs.size(); ++ai) {
                    const Attr& a = attrs[ai];
                    int nIdx = (a.name == GX_NBT || (a.name == GX_NRM && a.compCnt == 2)) && a.type != 1 ? (a.compCnt == 2 ? 3 : 1) : 1;
                    uint32_t idx = 0;
                    size_t direct = 0;
                    for (int r = 0; r < nIdx; ++r) {
                        uint32_t cur = 0;
                        if (a.type == 1) { direct = o; o += size_t(directSize(a)); }
                        else if (a.type == 2) { cur = rd8(b, o); o += 1; }
                        else if (a.type == 3) { cur = rd16(b, o); o += 2; }
                        if (r == 0) idx = cur;
                        key[ai * 3 + r] = cur;
                    }
                    if (a.type == 1) key[ai * 3] = uint32_t(direct - dl);
                    switch (a.name) {
                        case GX_PNMTXIDX: if (a.type == 1) pnmtx = rd8(b, direct); break;
                        case GX_POS: {
                            float f[3] = {0, 0, 0};
                            if (a.type == 1) readComps(a, direct, f, numComps(a)); else fetch(a, idx, f, numComps(a));
                            vx.pos = {f[0], f[1], f[2]};
                            posIndex = idx;
                            break;
                        }
                        case GX_NRM: case GX_NBT: {
                            float f[9] = {0};
                            int n = a.name == GX_NRM && a.compCnt == 0 ? 3 : 3;
                            if (a.type == 1) readComps(a, direct, f, n); else fetch(a, idx, f, n);
                            vx.nrm = {f[0], f[1], f[2]};
                            break;
                        }
                        case GX_CLR0: {
                            if (a.type == 1) readColor(a, direct, vx.color);
                            else if (a.data) readColor(a, a.data + size_t(idx) * a.stride, vx.color);
                            break;
                        }
                        default:
                            if (a.name >= GX_TEX0 && a.name <= GX_TEX0 + 3) {
                                float f[2] = {0, 0};
                                if (a.type == 1) readComps(a, direct, f, numComps(a)); else fetch(a, idx, f, numComps(a));
                                vx.uv[a.name - GX_TEX0] = {f[0], f[1]};
                            }
                            break;
                    }
                }
                // skinning
                if (ptype == 2 && !envs.empty()) {
                    size_t ei = pnmtx / 3;
                    const Env& env = envs[std::min(ei, envs.size() - 1)];
                    vx.nInf = int(std::min<size_t>(4, env.w.size()));
                    for (int k = 0; k < vx.nInf; ++k) { vx.bone[k] = env.w[k].first; vx.weight[k] = env.w[k].second; }
                    if (vx.nInf == 1 && std::fabs(vx.weight[0] - 1.f) < 1e-4f && ownerIsSkelRoot) vx.rigid = true;
                    else vx.rigid = false;
                    float tw = 0;
                    for (int k = 0; k < vx.nInf; ++k) tw += vx.weight[k];
                    if (tw > 0 && vx.nInf > 1) for (int k = 0; k < vx.nInf; ++k) vx.weight[k] /= tw;
                } else {
                    vx.nInf = 1;
                    vx.bone[0] = rigidBone;
                    vx.weight[0] = 1;
                    vx.rigid = !rigidUsesBind;
                }
                auto it = dedupe.find(key);
                uint32_t vi;
                if (it != dedupe.end()) vi = it->second;
                else {
                    vi = uint32_t(mesh.verts.size());
                    mesh.verts.push_back(vx);
                    dedupe[key] = vi;
                    if (shapeSet && posAttr >= 0) {
                        const Attr& pa = haveShapePos ? shapePos : attrs[posAttr];
                        for (int s = 0; s < shapeCount; ++s) {
                            Vec3 p = vx.pos;
                            if (s < int(shapeIdxArrays.size()) && shapeIdxArrays[s]) {
                                uint16_t si = rd16(b, shapeIdxArrays[s] + size_t(posIndex) * 2);
                                float f[3] = {0, 0, 0};
                                fetch(pa, si, f, 3);
                                p = {f[0], f[1], f[2]};
                            }
                            mesh.morphs[s].pos.push_back(p);
                            mesh.morphs[s].nrm.push_back(vx.nrm);
                        }
                    }
                }
                corner.push_back(vi);
            }
            auto tri = [&](uint32_t a, uint32_t c, uint32_t d) {
                if (a == c || c == d || a == d) return;
                mesh.indices.push_back(a); mesh.indices.push_back(c); mesh.indices.push_back(d);
            };
            switch (prim) {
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
                default: break;  // lines / points ignored
            }
        }
        int mi = int(m.meshes.size());
        pobjMesh[{bone, dobjIdx, pobjIdx}] = mi;
        m.meshes.push_back(std::move(mesh));
    }

    // -------------------------------------------------------- skeleton
    void walkJobj(size_t j, int parent, int depth) {
        while (j && depth < 256) {
            if (jobjIndex.count(j)) { m.notes.push_back("JOBJ cycle detected"); return; }
            Bone bn;
            bn.kind = BoneKind::HsdJoint;
            bn.srcOffset = j;
            int idx = int(m.bones.size());
            size_t namePtr = dat.ptr(j);
            bn.name = namePtr ? rdstr(b, namePtr, 64) : "JOBJ_" + std::to_string(idx);
            bn.flags = rd32(b, j + 4);
            bn.parent = parent;
            bn.rot = {rdf(b, j + 0x14), rdf(b, j + 0x18), rdf(b, j + 0x1C)};
            bn.scale = {rdf(b, j + 0x20), rdf(b, j + 0x24), rdf(b, j + 0x28)};
            bn.trans = {rdf(b, j + 0x2C), rdf(b, j + 0x30), rdf(b, j + 0x34)};
            bn.rotOffset = j + 0x14; bn.scaleOffset = j + 0x20; bn.transOffset = j + 0x2C;
            bn.hidden = bn.flags & JOBJ_HIDDEN;
            size_t ib = dat.ptr(j + 0x38);
            if (ib) {
                bn.hasInvBind = true;
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c) bn.invBind.at(r, c) = rdf(b, ib + size_t(r * 4 + c) * 4);
            }
            addF(bn.fields, "Flags", FieldType::Hex32, j + 4,
                 "0 skeleton, 1 skel root, 2 envelope model, 3 classical scale, 4 hidden, 7 lighting, 9-11 billboard, 17 quaternion, 18 OPA, 19 XLU, 20 TEXEDGE");
            addF(bn.fields, "Rotation X", FieldType::Angle, j + 0x14);
            addF(bn.fields, "Rotation Y", FieldType::Angle, j + 0x18);
            addF(bn.fields, "Rotation Z", FieldType::Angle, j + 0x1C);
            addF(bn.fields, "Scale X", FieldType::F32, j + 0x20);
            addF(bn.fields, "Scale Y", FieldType::F32, j + 0x24);
            addF(bn.fields, "Scale Z", FieldType::F32, j + 0x28);
            addF(bn.fields, "Translation X", FieldType::F32, j + 0x2C);
            addF(bn.fields, "Translation Y", FieldType::F32, j + 0x30);
            addF(bn.fields, "Translation Z", FieldType::F32, j + 0x34);
            if (parent >= 0) m.bones[parent].children.push_back(idx);
            m.bones.push_back(bn);
            jobjIndex[j] = idx;
            jobjOffsets.push_back(j);
            walkJobj(dat.ptr(j + 8), idx, depth + 1);
            j = dat.ptr(j + 0x0C);
        }
    }

    void loadGeometry() {
        for (size_t bi = 0; bi < jobjOffsets.size(); ++bi) {
            size_t j = jobjOffsets[bi];
            uint32_t fl = rd32(b, j + 4);
            if (fl & (JOBJ_SPLINE | JOBJ_PTCL)) continue;
            int di = 0;
            for (size_t d = dat.ptr(j + 0x10); d && di < 256; d = dat.ptr(d + 4), ++di) {
                size_t mobj = dat.ptr(d + 8);
                int mat = mobj ? loadMaterial(mobj, int(bi), di) : -1;
                dobjMaterial[{int(bi), di}] = mat;
                int pi = 0;
                for (size_t p = dat.ptr(d + 0x0C); p && pi < 256; p = dat.ptr(p + 4), ++pi) {
                    try {
                        loadPobj(p, int(bi), di, pi, mat);
                    } catch (const std::exception& e) {
                        m.notes.push_back(std::string("POBJ parse error: ") + e.what());
                    }
                }
            }
        }
    }

    // ------------------------------------------------------- animation
    Curve decodeFobj(size_t fd, int channel) {
        Curve c;
        c.kind = CurveKind::HsdFobj;
        c.channel = channel;
        uint32_t len = rd32(b, fd + 4);
        c.startFrame = rdf(b, fd + 8);
        uint8_t vflag = rd8(b, fd + 0x0D), tflag = rd8(b, fd + 0x0E);
        size_t data = dat.ptr(fd + 0x10);
        c.valueFormat = vflag & 0xE0;
        c.valueScale = float(1u << (vflag & 0x1F));
        float tanScale = float(1u << (tflag & 0x1F));
        int tanFmt = tflag & 0xE0;
        c.littleEndian = true;
        if (!data || !inRange(b, data, len)) return c;
        size_t o = data, end = data + len;
        auto packed = [&]() -> uint32_t {
            uint32_t r = 0;
            int sh = 0;
            while (o < end) {
                uint8_t v = b[o++];
                r |= uint32_t(v & 0x7F) << sh;
                sh += 7;
                if (!(v & 0x80) || sh > 28) break;
            }
            return r;
        };
        auto value = [&](int fmt, float scale, size_t* where) -> float {
            if (where) *where = o;
            switch (fmt) {
                case 0x00: {
                    if (o + 4 > end) { o = end; return 0; }
                    uint32_t v = uint32_t(b[o]) | uint32_t(b[o + 1]) << 8 | uint32_t(b[o + 2]) << 16 | uint32_t(b[o + 3]) << 24;
                    o += 4;
                    float f; std::memcpy(&f, &v, 4); return f;
                }
                case 0x20: { if (o + 2 > end) { o = end; return 0; } int16_t v = int16_t(b[o] | b[o + 1] << 8); o += 2; return v / scale; }
                case 0x40: { if (o + 2 > end) { o = end; return 0; } uint16_t v = uint16_t(b[o] | b[o + 1] << 8); o += 2; return v / scale; }
                case 0x60: { if (o + 1 > end) { o = end; return 0; } int8_t v = int8_t(b[o]); o += 1; return v / scale; }
                case 0x80: { if (o + 1 > end) { o = end; return 0; } uint8_t v = b[o]; o += 1; return v / scale; }
            }
            return 0;
        };
        float clock = 0;
        while (o < end) {
            uint32_t type = packed();
            int interp = int(type & 0x0F);
            int n = int(type >> 4) + 1;
            if (interp == 0) break;
            for (int i = 0; i < n && o < end; ++i) {
                Key k;
                k.op = interp;
                size_t where = SIZE_MAX;
                uint32_t time = 0;
                switch (interp) {
                    case 1: case 2: case 3:
                        k.value = value(c.valueFormat, c.valueScale, &where);
                        time = packed();
                        break;
                    case 4:
                        k.value = value(c.valueFormat, c.valueScale, &where);
                        k.tanIn = k.tanOut = value(tanFmt, tanScale, nullptr);
                        time = packed();
                        break;
                    case 5:
                        k.tanIn = k.tanOut = value(tanFmt, tanScale, nullptr);
                        break;
                    case 6:
                        k.value = value(c.valueFormat, c.valueScale, &where);
                        break;
                    default:
                        o = end;
                        break;
                }
                k.frame = clock;
                c.keys.push_back(k);
                c.valueOffsets.push_back(where);
                clock += float(time);
            }
        }
        return c;
    }

    void parseAobj(size_t aobj, std::vector<std::pair<int, Curve>>& out, float& frames, Fields* f, const std::string& label) {
        if (!aobj) return;
        frames = std::max(frames, rdf(b, aobj + 4));
        if (f) {
            addF(*f, label + " end frame", FieldType::F32, aobj + 4);
            addF(*f, label + " flags", FieldType::Hex32, aobj);
        }
        int guard = 0;
        for (size_t fd = dat.ptr(aobj + 8); fd && guard < 64; fd = dat.ptr(fd), ++guard) {
            int type = rd8(b, fd + 0x0C);
            out.push_back({type, decodeFobj(fd, type)});
        }
    }

    static int jointTrackToChannel(int t) {
        switch (t) {
            case 1: return CH_ROTX; case 2: return CH_ROTY; case 3: return CH_ROTZ;
            case 5: return CH_TRAX; case 6: return CH_TRAY; case 7: return CH_TRAZ;
            case 8: return CH_SCAX; case 9: return CH_SCAY; case 10: return CH_SCAZ;
        }
        return -1;
    }

    // Walk an anim tree (child at cOff, next at nOff) in parallel with JOBJs.
    template <class Fn>
    void walkParallel(size_t node, size_t cOff, size_t nOff, size_t jobj, Fn&& fn, int depth = 0) {
        while (node && jobj && depth < 256) {
            auto it = jobjIndex.find(jobj);
            if (it != jobjIndex.end()) fn(node, it->second);
            walkParallel(dat.ptr(node + cOff), cOff, nOff, dat.ptr(jobj + 8), fn, depth + 1);
            node = dat.ptr(node + nOff);
            jobj = dat.ptr(jobj + 0x0C);
        }
    }

    Animation& animAt(size_t i, const std::vector<std::string>& names) {
        while (m.anims.size() <= i) {
            Animation a;
            size_t k = m.anims.size();
            a.name = k < names.size() && !names[k].empty() ? names[k] : "anim_" + std::to_string(k);
            a.fps = 60.f;
            m.anims.push_back(a);
        }
        return m.anims[i];
    }

    void loadAnimations(size_t desc, const std::vector<std::string>& names) {
        size_t root = dat.ptr(desc);
        size_t animArr = dat.ptr(desc + 4);
        for (size_t i = 0; animArr && i < 256; ++i) {
            size_t aj = dat.ptr(animArr + i * 4);
            if (!aj) break;
            Animation& A = animAt(i, names);
            A.srcOffset = aj;
            int boneTracks = 0;
            walkParallel(aj, 0, 4, root, [&](size_t node, int bone) {
                size_t aobj = dat.ptr(node + 8);
                if (!aobj) return;
                std::vector<std::pair<int, Curve>> tracks;
                Fields* f = boneTracks == 0 ? &A.fields : nullptr;
                parseAobj(aobj, tracks, A.frameCount, f, "Joint AOBJ");
                BoneTrack bt;
                bt.bone = bone;
                for (auto& [type, c] : tracks) {
                    int ch = jointTrackToChannel(type);
                    if (ch < 0) continue;
                    c.channel = ch;
                    c.desc = m.bones[bone].name + "." + channelName(ch);
                    bt.curves.push_back(std::move(c));
                }
                if (!bt.curves.empty()) { A.bones.push_back(std::move(bt)); ++boneTracks; }
            });
        }
        // material / texture animation
        size_t matArr = dat.ptr(desc + 8);
        for (size_t i = 0; matArr && i < 256; ++i) {
            size_t maj = dat.ptr(matArr + i * 4);
            if (!maj) break;
            Animation& A = animAt(i, names);
            walkParallel(maj, 0, 4, root, [&](size_t node, int bone) {
                int di = 0;
                for (size_t ma = dat.ptr(node + 8); ma && di < 256; ma = dat.ptr(ma), ++di) {
                    auto it = dobjMaterial.find({bone, di});
                    if (it == dobjMaterial.end() || it->second < 0) continue;
                    int mat = it->second;
                    size_t aobj = dat.ptr(ma + 4);
                    if (aobj) {
                        MatTrack mt;
                        mt.material = mat;
                        float fr = A.frameCount;
                        std::vector<std::pair<int, Curve>> tr;
                        parseAobj(aobj, tr, fr, nullptr, "");
                        A.frameCount = fr;
                        for (auto& [t, c] : tr) {
                            if (t >= MC_AMB_R && t <= MC_ALPHA) {
                                c.desc = m.materials[mat].name + " color track " + std::to_string(t);
                                mt.curves.push_back({t, std::move(c)});
                            }
                        }
                        if (!mt.curves.empty()) A.mats.push_back(std::move(mt));
                    }
                    for (size_t ta = dat.ptr(ma + 8); ta; ta = dat.ptr(ta)) {
                        TexTrack tt;
                        tt.material = mat;
                        int mapId = int(rd32(b, ta + 4));
                        const Material& M = m.materials[mat];
                        for (size_t l = 0; l < M.layers.size(); ++l)
                            if (M.layers[l].texMapId == mapId) { tt.layer = int(l); break; }
                        size_t imgTab = dat.ptr(ta + 0x0C), palTab = dat.ptr(ta + 0x10);
                        int nImg = rds16(b, ta + 0x14), nPal = rds16(b, ta + 0x16);
                        for (int k = 0; k < nImg && imgTab; ++k) {
                            size_t im = dat.ptr(imgTab + k * 4);
                            size_t pl = (palTab && k < nPal) ? dat.ptr(palTab + k * 4) : 0;
                            tt.images.push_back(im ? loadImage(im, pl) : -1);
                        }
                        float fr = A.frameCount;
                        std::vector<std::pair<int, Curve>> tr;
                        parseAobj(dat.ptr(ta + 8), tr, fr, nullptr, "");
                        A.frameCount = fr;
                        for (auto& [t, c] : tr) {
                            c.desc = M.name + " texmap" + std::to_string(mapId) + " track " + std::to_string(t);
                            tt.curves.push_back({t, std::move(c)});
                        }
                        if (tt.layer >= 0 && !tt.curves.empty()) A.texs.push_back(std::move(tt));
                    }
                }
            });
        }
        // shape (morph) animation
        size_t shpArr = dat.ptr(desc + 0x0C);
        for (size_t i = 0; shpArr && i < 256; ++i) {
            size_t saj = dat.ptr(shpArr + i * 4);
            if (!saj) break;
            Animation& A = animAt(i, names);
            walkParallel(saj, 0, 4, root, [&](size_t node, int bone) {
                int di = 0;
                for (size_t sa = dat.ptr(node + 8); sa && di < 256; sa = dat.ptr(sa), ++di) {
                    int pi = 0;
                    for (size_t ad = dat.ptr(sa + 4); ad && pi < 256; ad = dat.ptr(ad), ++pi) {
                        auto it = pobjMesh.find({bone, di, pi});
                        if (it == pobjMesh.end()) continue;
                        std::vector<std::pair<int, Curve>> tr;
                        float fr = A.frameCount;
                        parseAobj(dat.ptr(ad + 4), tr, fr, nullptr, "");
                        A.frameCount = fr;
                        for (auto& [t, c] : tr)
                            if (t == 1) {
                                MorphTrack mt;
                                mt.mesh = it->second;
                                c.desc = m.meshes[it->second].name + " shape blend";
                                mt.blend = std::move(c);
                                A.morphs.push_back(std::move(mt));
                            }
                    }
                }
            });
        }
    }

    void run(const std::vector<std::string>& names) {
        size_t scene = 0;
        std::vector<size_t> jointRoots;
        for (auto& r : dat.roots) {
            if (r.name == "scene_data") scene = r.offset;
            else if (r.name.size() > 6 && r.name.compare(r.name.size() - 6, 6, "_joint") == 0) jointRoots.push_back(r.offset);
        }
        std::vector<size_t> descs;
        if (scene) {
            size_t arr = dat.ptr(scene);
            for (size_t i = 0; arr && i < 16; ++i) {
                size_t d = dat.ptr(arr + i * 4);
                if (!d) break;
                descs.push_back(d);
            }
        }
        if (descs.empty() && jointRoots.empty()) throw FormatError("DAT has no scene_data or *_joint root");
        for (size_t d : descs) walkJobj(dat.ptr(d), -1, 0);
        for (size_t j : jointRoots) walkJobj(j, -1, 0);
        loadGeometry();
        for (size_t d : descs) loadAnimations(d, names);
        m.notes.push_back("DAT: " + std::to_string(dat.relocCount) + " relocations, " + std::to_string(dat.roots.size()) + " roots");
    }
};

}  // namespace

std::vector<HsdRoot> hsdRoots(const Bytes& data, size_t datOffset) {
    Dat d(data, datOffset);
    return d.roots;
}

void loadHsd(const Bytes& data, size_t datOffset, Model& model, const std::vector<std::string>& animNames) {
    Loader L(data, datOffset, model);
    L.run(animNames);
}

bool hsdWriteKeyValue(Bytes& data, const Curve& c, size_t keyIndex, float value) {
    if (keyIndex >= c.valueOffsets.size()) return false;
    size_t o = c.valueOffsets[keyIndex];
    if (o == SIZE_MAX) return false;
    switch (c.valueFormat) {
        case 0x00: {
            uint32_t v; std::memcpy(&v, &value, 4);
            if (!inRange(data, o, 4)) return false;
            data[o] = uint8_t(v); data[o + 1] = uint8_t(v >> 8); data[o + 2] = uint8_t(v >> 16); data[o + 3] = uint8_t(v >> 24);
            return true;
        }
        case 0x20: case 0x40: {
            long v = std::lround(value * c.valueScale);
            v = c.valueFormat == 0x20 ? std::clamp(v, -32768L, 32767L) : std::clamp(v, 0L, 65535L);
            if (!inRange(data, o, 2)) return false;
            data[o] = uint8_t(v); data[o + 1] = uint8_t(v >> 8);
            return true;
        }
        case 0x60: case 0x80: {
            long v = std::lround(value * c.valueScale);
            v = c.valueFormat == 0x60 ? std::clamp(v, -128L, 127L) : std::clamp(v, 0L, 255L);
            if (!inRange(data, o, 1)) return false;
            data[o] = uint8_t(v);
            return true;
        }
    }
    return false;
}

}  // namespace fv
