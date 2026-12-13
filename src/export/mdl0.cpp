#include "mdl0.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <cstring>
#include <map>
#include <set>

#include "brres.h"
#include "formats/gxtexture.h"
#include "scene/tev.h"

namespace fv {

namespace {

// ---------------------------------------------------------------- constants
constexpr int kBoneSize = 0xD0;
constexpr int kObjectSize = 0x64;
constexpr int kMatSize = 0x414;
constexpr int kMatDlSize = 0x180;
constexpr int kShaderSize = 0x200;
constexpr int kTexRefSize = 0x34;
constexpr int kHeaderSize = 0x80;  // MDL0 header + props + offsets

// WiiVertexComponentType
enum WVertType : int { WT_None = 0, WT_Direct = 1, WT_Index8 = 2, WT_Index16 = 3 };

// GX display list opcodes (CP)
constexpr uint8_t DL_INDEX_A = 0x80;
constexpr uint8_t DL_TRIANGLES = 0x90;
constexpr uint8_t DL_TRISTRIP = 0x98;
constexpr uint8_t DL_QUADS = 0x80;

// ---- small helpers -------------------------------------------------------
void putf(Bytes& b, size_t o, float f) { wrf(b, o, f); }

std::string sanitize(const std::string& s) {
    std::string r = s;
    for (char& c : r)
        if (c == '\0') c = '_';
    return r.empty() ? std::string("node") : r;
}

// =========================================================== TEX0 writing
struct TexInfo {
    std::string name;
    int width = 0, height = 0;
    int format = 0;
    Bytes data;     // level 0..n
    int mipCount = 1;
    Bytes palette;
    int palFormat = -1;
    int palCount = 0;
};

// Encodes one image as a TEX0 v1 resource.
Bytes buildTex0(const Image& img, const Mdl0Options& opt, std::string& outName, int forcedFormat) {
    TexInfo t;
    t.width = img.width;
    t.height = img.height;
    int fmt = forcedFormat >= 0 ? forcedFormat : img.format;
    if (fmt < 0 || !gx::isKnownFormat(fmt) || img.rgba.empty()) fmt = gx::RGBA8;
    if (img.rgba.empty()) return {};
    t.format = fmt;

    // Palette handling for paletted formats.
    Bytes pal;
    if (gx::isPaletted(fmt)) {
        int entries = gx::paletteEntries(fmt);
        if (fmt == gx::C4) entries = 16;
        if (fmt == gx::C14X2) entries = 16384;
        if (fmt == gx::C8) entries = 256;
        int palFmt = img.palFormat >= 0 ? img.palFormat : gx::TL_RGB5A3;
        if (img.palCount > 0 && !img.rgba.empty() && fmt == img.format && !img.palOffset == false) {
            // keep the original palette when the format did not change
        }
        // Build an optimal palette from the decoded image.
        int count = std::min(entries, 256);
        if (fmt == gx::C14X2) count = 16384;
        if (fmt == gx::C4) count = 16;
        std::vector<uint8_t> palRGBA = gx::buildPalette(img.rgba, count);
        pal = gx::encodePalette(palRGBA, palFmt);
        t.palFormat = palFmt;
        t.palCount = count;
        Bytes pix = gx::encode(fmt, img.rgba, img.width, img.height, &palRGBA);
        t.data = pix;
    } else {
        t.data = gx::encode(fmt, img.rgba, img.width, img.height, nullptr);
    }

    // Mip chain
    int levels = std::max(1, img.mipLevels);
    int w = img.width, h = img.height;
    std::vector<uint8_t> cur = img.rgba;
    for (int i = 1; i < levels; ++i) {
        if (w <= 1 && h <= 1) break;
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
        cur = gx::halfSize(cur, std::max(1, w * 2), std::max(1, h * 2));
        Bytes lvl = gx::encode(fmt, cur, w, h, nullptr);
        t.data.insert(t.data.end(), lvl.begin(), lvl.end());
        ++t.mipCount;
    }

    outName = sanitize(img.name);
    if (outName.size() > 55) outName.resize(55);

    // header 0x40
    // dataLen covers the 0x40 header plus the image (and palette): BrawlLib reads the pixels from
    // _dataOffset inside this span.
    Bytes b(0x40, 0);
    std::memcpy(&b[0], "TEX0", 4);
    wr32(b, 0, uint32_t(0x40 + t.data.size() + pal.size()));
    wr32(b, 8, 1);        // version
    wr32(b, 12, 0);       // bresOffset (patched by BRRES writer if needed)
    wr32(b, 0x10, 0x40);  // headerLen
    wr32(b, 0x14, 0);     // stringOffset (patched)
    wr32(b, 0x18, t.palCount > 0 ? 1 : 0);
    wr32(b, 0x1C, img.width);
    wr32(b, 0x20, img.height);
    wr32(b, 0x24, t.format);
    wr32(b, 0x28, t.mipCount);  // levelOfDetail
    wr32(b, 0x2C, 0);           // minLod
    wr32(b, 0x30, 0);           // maxLod
    wr32(b, 0x34, 0);           // origPathOffset
    b.insert(b.end(), t.data.begin(), t.data.end());
    if (!pal.empty()) b.insert(b.end(), pal.begin(), pal.end());
    return b;
}

// =========================================================== shader writing
struct TevParam {
    int kcSel = 0;   // TevKColorSel
    int kaSel = 0;   // TevKAlphaSel
};

// Maps a TEV program constant to (kcSel, kaSel) or -1 when not constant.
struct ConstMap {
    // kcSel values (TevKColorSel): 0x00=1, 0x04=0.5, 0x08=KonstR, ...
    std::map<int, int> colorSel;   // const index -> kcSel
    std::map<int, int> alphaSel;   // const index -> kaSel
};

int kcSelFor(fv::tev::ConstId id) {
    using namespace fv::tev;
    switch (id) {
        case ConstId::Konst: return 0x0C;      // K0_RGB
        case ConstId::KonstR: return 0x0C;
        case ConstId::KonstG: return 0x0C;
        case ConstId::KonstB: return 0x0C;
        case ConstId::KonstA: return 0x0C;
        case ConstId::Reg0: return 0x0D;       // K1_RGB
        case ConstId::Reg1: return 0x0E;       // K2_RGB
        case ConstId::One: return 0x00;
        default: return -1;
    }
}
int kaSelFor(fv::tev::ConstId id) {
    using namespace fv::tev;
    switch (id) {
        case ConstId::Konst:
        case ConstId::KonstA: return 0x0C;     // K0_A
        case ConstId::KonstR: return 0x0C;
        case ConstId::KonstG: return 0x0C;
        case ConstId::KonstB: return 0x0C;
        case ConstId::Reg0A: return 0x0D;
        case ConstId::Reg1A: return 0x0E;
        case ConstId::One: return 0x00;
        default: return -1;
    }
}

// TEV color argument (GXTevColorArg)
int tevColorArg(const fv::tev::In& in) {
    using namespace fv::tev;
    switch (in.src) {
        case Src::Tex:
            switch (in.sel) {
                case Sel::RGB: return 8;
                case Sel::A: return 9;
                default: return 8;
            }
        case Src::Ras:
            switch (in.sel) {
                case Sel::RGB: return in.idx == 1 ? 7 : 6;
                case Sel::A: return in.idx == 1 ? 7 : 6;
                default: return in.idx == 1 ? 7 : 6;
            }
        case Src::Node:
            switch (in.sel) {
                case Sel::RGB: return 0;
                case Sel::A: return 1;
                default: return 0;
            }
        case Src::Const:
            switch (in.sel) {
                case Sel::Zero: return 15;
                case Sel::One: return 12;
                case Sel::Half: return 13;
                case Sel::RGB: return 14;
                case Sel::A: return 11;
                default: return 15;
            }
        default:
            return 15;
    }
}
int tevAlphaArg(const fv::tev::In& in) {
    using namespace fv::tev;
    switch (in.src) {
        case Src::Tex: return 5;
        case Src::Ras: return in.idx == 1 ? 4 : 3;
        case Src::Node: return 0;
        case Src::Const:
            switch (in.sel) {
                case Sel::Zero: return 7;
                case Sel::One: return 6;
                case Sel::Half: return 7;
                default: return 7;
            }
        default: return 7;
    }
}

// TEV op -> GXTevOp
int tevOp(int cop) {
    // fv::tev stages store GX-style ops already (0 add, 1 sub, ...)
    return cop & 3;
}

struct ShaderBuild {
    Bytes data;               // 512 bytes
    int stageCount = 0;
};

// Writes one BP command (reg|mem|value24) at `o`.
void bpCmd(Bytes& b, size_t o, uint8_t reg, uint8_t mem, uint32_t value) {
    if (o + 8 > b.size()) return;  // never write past the block
    b[o] = reg;
    b[o + 1] = mem;
    b[o + 2] = uint8_t(value >> 16);
    b[o + 3] = uint8_t(value >> 8);
    b[o + 4] = uint8_t(value);
    b[o + 5] = 0;
    b[o + 6] = 0;
    b[o + 7] = 0;
}

// Builds a 0x200-byte MDL0Shader from a TEV program.
ShaderBuild buildShader(const fv::tev::Program& prog, const Material& mat, int matIndex) {
    using namespace fv::tev;
    ShaderBuild sb;
    Bytes b(kShaderSize, 0);
    wr32(b, 0, kShaderSize);
    wr32(b, 8, matIndex);  // index

    // stage list: dependency order, unique
    std::vector<int> order = prog.order;
    if (order.empty())
        for (size_t i = 0; i < prog.stages.size(); ++i) order.push_back(int(i));
    int stages = std::min<int>(int(order.size()), 16);
    b[12] = uint8_t(stages);
    sb.stageCount = stages;

    // texture references: layer index per shader texmap
    for (int i = 0; i < 8; ++i) b[16 + i] = int8_t(i < int(mat.layers.size()) ? i : -1);

    // ---- KSelSwapBlock at 0x20 ----
    const uint8_t kselSwap[] = {0xFE, 0xF6, 0xFE, 0xF7, 0xFE, 0xF8, 0xFE, 0xF9,
                                0xFE, 0xFA, 0xFE, 0xFB, 0xFE, 0xFC, 0xFE, 0xFD};
    const uint32_t kselVal[] = {0x00000F, 0x000004, 0x00000F, 0x00000E, 0x00000F, 0x000000,
                                0x00000F, 0x00000C, 0x00000F, 0x000005, 0x00000F, 0x00000D,
                                0x00000F, 0x00000A, 0x00000F, 0x00000E};
    for (int i = 0; i < 16; ++i) {
        size_t o = 0x20 + size_t(i) * 8;  // each BP command is 8 bytes
        b[o] = 0x61;
        b[o + 1] = kselSwap[i];
        b[o + 2] = uint8_t(kselVal[i] >> 16);
        b[o + 3] = uint8_t(kselVal[i] >> 8);
        b[o + 4] = uint8_t(kselVal[i]);
    }
    // IRef
    bpCmd(b, 0x20 + 16 * 8, 0x61, 0x27, 0xFFFFFF);

    // ---- stage groups at 0x80 ----
    for (int s = 0; s < stages; ++s) {
        const Stage& st = prog.stages[order[s]];
        int grp = s >> 1;
        bool odd = (s & 1) != 0;
        size_t g = 0x80 + size_t(grp) * 0x30;

        if (!odd) {
            // mask, ksel, tref, even envs
            bpCmd(b, g + 0x00, 0x61, 0xFE, 0xFFFFF0);
            bpCmd(b, g + 0x08, 0x61, uint8_t(0xF6 + grp), 0);
            bpCmd(b, g + 0x10, 0x61, uint8_t(0xF7 + grp), 0);
        }

        // color / alpha env words
        auto envWord = [&](const In c[4], int op, int bias, int scale, bool clamp, bool alpha) {
            uint32_t v = 0;
            v |= uint32_t(tevColorArg(c[0])) << 0;
            v |= uint32_t(tevColorArg(c[1])) << 4;
            v |= uint32_t(tevColorArg(c[2])) << 8;
            v |= uint32_t(tevColorArg(c[3])) << 12;
            v |= uint32_t(op & 3) << 16;
            v |= uint32_t(bias & 3) << 18;
            v |= uint32_t(scale & 3) << 20;
            v |= uint32_t(clamp ? 1 : 0) << 22;
            return v;
        };
        uint32_t cEnv = envWord(st.c, st.cop, st.cbias, st.cscale, st.cclamp, false);
        uint32_t aEnv = 0;
        {
            aEnv |= uint32_t(tevAlphaArg(st.a[0])) << 0;
            aEnv |= uint32_t(tevAlphaArg(st.a[1])) << 4;
            aEnv |= uint32_t(tevAlphaArg(st.a[2])) << 8;
            aEnv |= uint32_t(tevAlphaArg(st.a[3])) << 12;
            aEnv |= uint32_t(st.aop & 3) << 16;
            aEnv |= uint32_t(st.abias & 3) << 18;
            aEnv |= uint32_t(st.ascale & 3) << 20;
            aEnv |= uint32_t(st.aclamp ? 1 : 0) << 22;
        }
        if (!odd) {
            bpCmd(b, g + 0x18, 0x61, uint8_t(0xC0 + (s << 1)), cEnv);
            bpCmd(b, g + 0x20, 0x61, uint8_t(0xC2 + (s << 1)), aEnv);
        } else {
            bpCmd(b, g + 0x04, 0x61, uint8_t(0xC1 + ((s - 1) << 1)), cEnv);
            bpCmd(b, g + 0x0C, 0x61, uint8_t(0xC3 + ((s - 1) << 1)), aEnv);
        }
    }
    // ksel / tref per group, combining even+odd
    for (int grp = 0; grp * 2 < stages; ++grp) {
        size_t g = 0x80 + size_t(grp) * 0x30;
        auto selFor = [&](int s, bool alpha) -> uint32_t {
            if (s >= stages) return alpha ? 0x07 : 0x0F;  // zero
            const Stage& st = prog.stages[order[s]];
            // pick the constant used by the first argument, if it is a constant
            const In* args = alpha ? st.a : st.c;
            for (int i = 0; i < 4; ++i) {
                if (args[i].src == Src::Const && args[i].sel == Sel::RGB) {
                    int idx = args[i].idx;
                    if (idx >= 0 && idx < int(prog.consts.size())) {
                        int v = alpha ? kaSelFor(prog.consts[idx].id) : kcSelFor(prog.consts[idx].id);
                        if (v >= 0) return uint32_t(v);
                    }
                }
            }
            return alpha ? 0x07 : 0x0F;
        };
        uint32_t ksel = 0;
        ksel |= uint32_t(selFor(grp * 2, false)) << 4;
        ksel |= uint32_t(selFor(grp * 2, true)) << 9;
        ksel |= uint32_t(selFor(grp * 2 + 1, false)) << 14;
        ksel |= uint32_t(selFor(grp * 2 + 1, true)) << 19;
        bpCmd(b, g + 0x08, 0x61, uint8_t(0xF6 + grp), ksel);

        auto trefFor = [&](int s, int shift) -> uint32_t {
            if (s >= stages) {
                // unused slot: texmap 7, texcoord 7, disabled
                return (uint32_t(7) | (uint32_t(7) << 3) | (uint32_t(0) << 6) | (uint32_t(0) << 7)) << shift;
            }
            const Stage& st = prog.stages[order[s]];
            int tm = st.tex >= 0 ? st.tex : 7;
            int tc = st.tex >= 0 ? 0 : 7;
            uint32_t v = uint32_t(tm & 7) | (uint32_t(tc & 7) << 3) | (uint32_t(st.tex >= 0 ? 1 : 0) << 6) |
                         (uint32_t(0) << 7);
            return v << shift;
        };
        uint32_t tref = trefFor(grp * 2, 0) | trefFor(grp * 2 + 1, 12);
        bpCmd(b, g + 0x10, 0x61, uint8_t(0xF7 + grp), tref);
    }

    sb.data = b;
    return sb;
}

// ========================================================= material writing
struct LayerRef {
    int image = -1;
    std::string texName;
    int wrapS = 1, wrapT = 1;
    int magFilter = 1;
    int minFilter = 5;
};

// Display list command helpers
void dlCmd(Bytes& b, size_t& o, uint8_t reg, uint8_t mem, uint32_t value) {
    b[o++] = reg;
    b[o++] = mem;
    b[o++] = uint8_t(value >> 16);
    b[o++] = uint8_t(value >> 8);
    b[o++] = uint8_t(value);
}

Bytes buildMaterial(const Material& mat, const fv::tev::Program& prog, int index, const std::vector<LayerRef>& refs,
                    const ShaderBuild& sh, int shaderOffset) {
    Bytes b(kMatSize + refs.size() * kTexRefSize + kMatDlSize, 0);
    wr32(b, 0, uint32_t(b.size()));
    wr32(b, 8, 0);  // stringOffset (patched)
    wr32(b, 12, uint32_t(index));

    int texRefOffset = kMatSize;
    int userDataOffset = refs.empty() ? 0 : 0;
    int dlOffset = int(b.size()) - kMatDlSize;

    // +0x10 usage flags
    wr32(b, 0x10, 0);
    b[0x14] = uint8_t(std::min<size_t>(8, refs.size()));   // numTexGens
    b[0x15] = 1;                                        // numLightChans
    b[0x16] = uint8_t(std::min<int>(16, sh.stageCount)); // activeTEVStages
    b[0x17] = 0;                                        // numIndTexStages
    wr32(b, 0x18, 0u);                                 // cull (per object)
    b[0x1C] = 0;                                        // depthTestBeforeTexture
    b[0x1D] = 0;                                        // lightSet
    b[0x1E] = 0;                                        // fogSet
    b[0x1F] = 0;                                        // pad
    for (int i = 0; i < 4; ++i) b[0x20 + i] = 0;        // indirect methods
    for (int i = 0; i < 4; ++i) b[0x24 + i] = 0xFF;     // normMapRefLight (s8 -1)
    wr32(b, 0x28, uint32_t(shaderOffset));              // shaderOffset
    wr32(b, 0x2C, uint32_t(texRefOffset));              // matRefOffset
    wr32(b, 0x30, uint32_t(userDataOffset));            // dataOffset1
    wr32(b, 0x34, uint32_t(dlOffset));                  // dataOffset2 (display lists)

    wr32(b, 0x38, uint32_t(refs.size()));               // numTextures

    // TextureSRT data at 0x1A0: u32 layerFlags + u32 mtxFlags, then 8*0x20 SRT + 8*0x34 effects
    size_t srt = 0x1A0;
    uint32_t layerFlags = 0;
    for (int i = int(refs.size()) - 1; i >= 0; --i) {
        const TexLayer& l = mat.layers[size_t(i)];
        uint32_t flags = 1;  // enabled
        if (l.scale.x == 1.f && l.scale.y == 1.f) flags |= 2;
        if (l.rot.x == 0 && l.rot.y == 0 && l.rot.z == 0) flags |= 4;
        if (l.trans.x == 0 && l.trans.y == 0 && l.trans.z == 0) flags |= 8;
        layerFlags = (layerFlags << 4) | (flags & 0xF);
    }
    wr32(b, srt, layerFlags);
    wr32(b, srt + 4, 0);  // mtxFlags (all ST/AB11/Regular)
    for (int i = 0; i < 8; ++i) {
        size_t o = srt + 8 + size_t(i) * 0x20;
        const TexLayer* l = i < int(mat.layers.size()) ? &mat.layers[size_t(i)] : nullptr;
        putf(b, o + 0x00, l ? l->scale.x : 1.f);
        putf(b, o + 0x04, l ? l->scale.y : 1.f);
        putf(b, o + 0x08, l ? l->rot.z : 0.f);
        putf(b, o + 0x0C, l ? l->trans.x : 0.f);
        putf(b, o + 0x10, l ? l->trans.y : 0.f);
        // TexMtxEffect at +0x14: SCNCamera, SCNLight, mapMode, identity, 3x4 matrix
        size_t e = o + 0x14;
        b[e + 0] = 0xFF;  // SCNCamera -1
        b[e + 1] = 0xFF;  // SCNLight -1
        b[e + 2] = 0;     // mapMode texcoord
        b[e + 3] = 1;     // identity
        putf(b, e + 4, 1.f);
        putf(b, e + 0x10, 1.f);
        putf(b, e + 0x1C, 1.f);
    }

    // Lighting at 0x3E8: flags, matColor, ambColor, colorCtrl, alphaCtrl per channel
    size_t lt = 0x3E8;
    for (int ch = 0; ch < 2; ++ch) {
        size_t o = lt + size_t(ch) * 0x14;
        wr32(b, o + 0x00, ch == 0 ? 0x1Fu : 0x00u);
        // RGBA8 material / ambient colour
        auto rgba8 = [](const Vec4& c) {
            return uint32_t(std::min(255, std::max(0, int(std::lround(c.x * 255))))) |
                   uint32_t(std::min(255, std::max(0, int(std::lround(c.y * 255))))) << 8 |
                   uint32_t(std::min(255, std::max(0, int(std::lround(c.z * 255))))) << 16 |
                   uint32_t(std::min(255, std::max(0, int(std::lround(c.w * 255))))) << 24;
        };
        wr32(b, o + 0x04, ch == 0 ? rgba8(mat.diffuse) : 0xFFFFFFFFu);
        wr32(b, o + 0x08, ch == 0 ? rgba8(mat.ambient) : 0xFFFFFFFFu);
        // colour control: light0 enabled, material colour source, diffuse function
        uint32_t ctrl = 1u | (1u << 2) | (0u << 3) | (0u << 6) | (2u << 7) | (0u << 9);
        wr32(b, o + 0x0C, ch == 0 ? ctrl : 0u);
        wr32(b, o + 0x10, 0);
    }

    // ---- display lists at dlOffset ----
    size_t o = size_t(dlOffset);
    // MatModeBlock (0x20)
    {
        // AlphaFunction: comp0 GX_ALWAYS, ref0 0, comp1 GX_ALWAYS, ref1 0, logic GX_ALWAYS
        uint32_t alpha = 0x3Fu;
        dlCmd(b, o, 0x61, 0xF3, alpha);
        // ZMode: depth test + compare + update
        uint32_t zmode = uint32_t(mat.zUpdate ? 1 : 0) | (uint32_t(std::min(7, std::max(0, mat.depthFunc))) << 1) |
                         (uint32_t(mat.zUpdate ? 1 : 0) << 4);
        dlCmd(b, o, 0x61, 0x40, zmode);
        // Pixel mask
        dlCmd(b, o, 0x61, 0xFE, 0x00FFE3u);
        // Blend mode
        uint32_t blend = uint32_t(mat.xlu ? 1 : 0) | (uint32_t(1) << 3) | (uint32_t(1) << 4) |
                         (uint32_t(std::min(7, std::max(0, mat.dstFactor))) << 5) |
                         (uint32_t(std::min(7, std::max(0, mat.srcFactor))) << 8) |
                         (uint32_t(std::min(7, std::max(0, mat.blendMode))) << 11);
        dlCmd(b, o, 0x61, 0x41, blend);
        // Constant alpha
        dlCmd(b, o, 0x61, 0x42, uint32_t(std::min(255, std::max(0, int(std::lround(mat.alpha * 255))))));
        o = size_t(dlOffset) + 0x20;
        o = size_t(dlOffset) + 0x20;
    }
    // MatTevColorBlock (0x40) - TEV colour registers 1..3
    {
        for (int r = 1; r <= 3; ++r) {
            uint32_t lo = 0, hi = 0;
            for (int i = 0; i < 3; ++i) {
                uint32_t v = i == 0 ? 0x80u : 0x80u;
                if (i == 0) lo = v;
                else if (i == 1) hi = v;
                else hi = hi;
            }
            dlCmd(b, o, 0x61, uint8_t(0xC0 + (r - 1) * 2), lo);
            dlCmd(b, o, 0x61, uint8_t(0xC1 + (r - 1) * 2), hi);
        }
        o = size_t(dlOffset) + 0x20 + 0x40;
    }
    // MatTevKonstBlock (0x40) - K0..K3 from TEV constants
    {
        for (int r = 0; r < 4; ++r) {
            dlCmd(b, o, 0x61, uint8_t(0xE0 + r * 2), 0x80u);
            dlCmd(b, o, 0x61, uint8_t(0xE1 + r * 2), 0x80u);
        }
        o = size_t(dlOffset) + 0x20 + 0x40 + 0x40;
    }
    // MatIndMtxBlock (0x60)
    o = size_t(dlOffset) + 0x20 + 0x40 + 0x40 + 0x60;

    // XF commands at dlOffset + 0xE0
    o = size_t(dlOffset) + 0xE0;
    uint16_t addr = 0x1040, dual = 0x1050;
    for (size_t i = 0; i < refs.size() && o + 16 <= size_t(dlOffset) + kMatDlSize; ++i) {
        b[o++] = 0x10;
        b[o++] = 0;
        b[o++] = uint8_t(addr >> 8);
        b[o++] = uint8_t(addr);
        // TexMtxInfo: projection ST(0), inputForm AB11(1), texgen Regular(0), srcRow 0
        uint32_t tm = (0u << 1) | (1u << 2) | (0u << 4) | (0u << 7);
        b[o++] = uint8_t(tm >> 24);
        b[o++] = uint8_t(tm >> 16);
        b[o++] = uint8_t(tm >> 8);
        b[o++] = uint8_t(tm);
        b[o++] = 0x10;
        b[o++] = 0;
        b[o++] = uint8_t(dual >> 8);
        b[o++] = uint8_t(dual);
        uint32_t dv = uint32_t(i * 3);
        b[o++] = uint8_t(dv >> 24);
        b[o++] = uint8_t(dv >> 16);
        b[o++] = uint8_t(dv >> 8);
        b[o++] = uint8_t(dv);
        ++addr;
        ++dual;
    }

    return b;
}

// =================================================================== driver
struct ObjectBuild {
    std::string name;
    int material = -1;
    int bone = 0;
    int numVerts = 0, numFaces = 0;
    Bytes dl;          // GX display list
    Bytes defs;        // PrimDataGroup payload (definitions)
    Bytes prims;       // PrimDataGroup payload (primitives)
    uint32_t cpLo = 0, cpHi = 0;
    uint32_t specs = 0;
    uint32_t arrayFlags = 0;
    int uvCount = 0;
    bool hasNormals = false;
    bool hasColor = false;
};

}  // namespace

// ---------------------------------------------------------------------------
Bytes writeMdl0(const Model& model, const Mdl0Options& optIn) {
    Mdl0Options opt = optIn;
    if (opt.name.empty()) opt.name = model.name.empty() ? "model" : model.name;

    // ---- 1. group images into TEX0 resources ----
    struct TexSlot {
        int image = -1;
        std::string name;
        Bytes tex0;
        int index = 0;
    };
    std::vector<TexSlot> texSlots;
    std::map<int, int> imageToSlot;
    for (size_t i = 0; i < model.images.size(); ++i) {
        const Image& img = model.images[i];
        if (img.rgba.empty() || img.width <= 0 || img.height <= 0) continue;
        std::string nm;
        int fmt = -1;
        if (opt.texFormat >= 0) fmt = opt.texFormat;
        if (opt.texPaletted && fmt < 0 && img.width * img.height <= 256 * 256) fmt = gx::C8;
        Bytes t = buildTex0(img, opt, nm, fmt);
        if (t.empty()) continue;
        TexSlot s;
        s.image = int(i);
        s.name = nm;
        s.tex0 = t;
        s.index = int(texSlots.size());
        imageToSlot[int(i)] = s.index;
        texSlots.push_back(s);
    }

    // ---- 2. objects (one per mesh) ----
    std::vector<ObjectBuild> objects;
    objects.reserve(model.meshes.size());
    struct MeshAssets {
        Bytes verts, normals, uvs[4], colors;
        int vCount = 0;
    };
    std::vector<MeshAssets> meshAssets;

    for (size_t mi = 0; mi < model.meshes.size(); ++mi) {
        const Mesh& me = model.meshes[mi];
        if (me.verts.empty() || me.indices.size() < 3) continue;
        ObjectBuild ob;
        ob.name = sanitize(me.name);
        ob.material = me.material;
        ob.bone = me.ownerBone >= 0 ? me.ownerBone : 0;
        ob.numVerts = int(me.verts.size());
        ob.numFaces = int(me.indices.size() / 3);
        ob.uvCount = std::min(4, std::max(0, me.uvCount));
        for (const Vertex& v : me.verts)
            if (length(v.nrm) > 1e-6f) {
                ob.hasNormals = true;
                break;
            }
        ob.hasColor = me.hasColor;

        // --- vertex array (float32 xyz) ---
        MeshAssets a;
        a.vCount = ob.numVerts;
        a.verts.resize(size_t(ob.numVerts) * 12);
        Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
        for (int i = 0; i < ob.numVerts; ++i) {
            const Vec3& p = me.verts[size_t(i)].pos;
            putf(a.verts, size_t(i) * 12 + 0, p.x);
            putf(a.verts, size_t(i) * 12 + 4, p.y);
            putf(a.verts, size_t(i) * 12 + 8, p.z);
            for (int k = 0; k < 3; ++k) {
                mn[k] = std::min(mn[k], p[k]);
                mx[k] = std::max(mx[k], p[k]);
            }
        }
        // --- normals (float32 xyz) ---
        if (ob.hasNormals) {
            a.normals.resize(size_t(ob.numVerts) * 12);
            for (int i = 0; i < ob.numVerts; ++i) {
                Vec3 n = normalize(me.verts[size_t(i)].nrm);
                putf(a.normals, size_t(i) * 12 + 0, n.x);
                putf(a.normals, size_t(i) * 12 + 4, n.y);
                putf(a.normals, size_t(i) * 12 + 8, n.z);
            }
        }
        // --- uv sets (float32 st) ---
        for (int u = 0; u < ob.uvCount; ++u) {
            a.uvs[u].resize(size_t(ob.numVerts) * 8);
            for (int i = 0; i < ob.numVerts; ++i) {
                const Vec2& uv = me.verts[size_t(i)].uv[u];
                putf(a.uvs[u], size_t(i) * 8 + 0, uv.x);
                putf(a.uvs[u], size_t(i) * 8 + 4, uv.y);
            }
        }
        // --- colors (RGBA8) ---
        if (ob.hasColor) {
            a.colors.resize(size_t(ob.numVerts) * 4);
            for (int i = 0; i < ob.numVerts; ++i) {
                const Vec4& c = me.verts[size_t(i)].color;
                for (int k = 0; k < 4; ++k)
                    a.colors[size_t(i) * 4 + size_t(k)] =
                        uint8_t(std::min(255, std::max(0, int(std::lround(c[k] * 255.f)))));
            }
        }

        // --- CP vertex format ---
        uint32_t lo = 0, hi = 0;
        lo |= 0u;                                      // posMtx id 0
        lo |= (uint32_t(1) << 9);                      // position: direct
        lo |= (uint32_t(ob.hasNormals ? 1 : 0) << 11); // normal: direct / none
        lo |= (uint32_t(ob.hasColor ? 3 : 0) << 13);   // colour0: RGBA8
        lo |= 0u << 15;                                // colour1: none
        for (int u = 0; u < ob.uvCount; ++u) hi |= uint32_t(1) << (2 * u);
        ob.cpLo = lo;
        ob.cpHi = hi;
        ob.specs = (uint32_t(ob.uvCount & 0xF) << 4) | (uint32_t(ob.hasColor ? 1 : 0)) |
                   (uint32_t(0) << 2);  // normal format: xyz
        ob.arrayFlags = 1u | (ob.uvCount ? 0x3FCu : 0) | (ob.hasNormals ? 0x400u : 0) |
                        (ob.hasColor ? 0x800u : 0);

        // --- GX display list ---
        Bytes& dl = ob.dl;
        int arrId = 0;
        dl.push_back(uint8_t(DL_INDEX_A + arrId++));
        dl.push_back(0);
        dl.push_back(12);  // stride
        dl.push_back(1);   // count
        dl.push_back(0);
        dl.push_back(0);
        if (ob.hasNormals) {
            dl.push_back(uint8_t(DL_INDEX_A + arrId++));
            dl.push_back(0);
            dl.push_back(12);
            dl.push_back(1);
            dl.push_back(0);
            dl.push_back(0);
        }
        if (ob.hasColor) {
            dl.push_back(uint8_t(DL_INDEX_A + arrId++));
            dl.push_back(0);
            dl.push_back(4);
            dl.push_back(1);
            dl.push_back(0);
            dl.push_back(0);
        }
        for (int u = 0; u < ob.uvCount; ++u) {
            dl.push_back(uint8_t(DL_INDEX_A + arrId++));
            dl.push_back(0);
            dl.push_back(8);
            dl.push_back(1);
            dl.push_back(0);
            dl.push_back(0);
        }
        // triangles
        dl.push_back(DL_TRIANGLES);
        dl.push_back(0);
        dl.push_back(uint8_t(ob.numFaces >> 8));
        dl.push_back(uint8_t(ob.numFaces));
        for (uint32_t idx : me.indices) {
            dl.push_back(uint8_t(idx >> 8));
            dl.push_back(uint8_t(idx));
        }

        // --- PrimDataGroup payloads: one group each, direct arrays ---
        // definitions: vertex descriptors (one per array), 8 bytes each
        Bytes& defs = ob.defs;
        auto def = [&defs](int arrId, int stride, int count, uint32_t fmt) {
            defs.push_back(uint8_t(arrId));
            defs.push_back(0);
            defs.push_back(uint8_t(stride));
            defs.push_back(1);
            defs.push_back(uint8_t(count >> 8));
            defs.push_back(uint8_t(count));
            defs.push_back(uint8_t(fmt >> 8));
            defs.push_back(uint8_t(fmt));
        };
        def(0, 12, ob.numVerts, 0);
        if (ob.hasNormals) def(1, 12, ob.numVerts, 0);
        if (ob.hasColor) def(2, 4, ob.numVerts, 0);
        for (int u = 0; u < ob.uvCount; ++u) def(4 + u, 8, ob.numVerts, 0);

        // primitives: the display list itself (copy it, `dl` is a reference into `ob.dl`)
        ob.prims.assign(ob.dl.begin(), ob.dl.end());


        objects.push_back(ob);
        meshAssets.push_back(a);
    }

    if (objects.empty()) throw FormatError("model has no drawable meshes for MDL0");

    // ---- 3. bones ----
    struct BoneBuild {
        std::string name;
        int parent = -1;
        std::vector<int> children;
        Bytes data;
    };
    std::vector<BoneBuild> bones;
    for (size_t i = 0; i < model.bones.size(); ++i) {
        BoneBuild bb;
        bb.name = sanitize(model.bones[i].name);
        bb.parent = model.bones[i].parent;
        bones.push_back(bb);
    }
    if (bones.empty()) {
        BoneBuild root;
        root.name = opt.name;
        bones.push_back(root);
        for (ObjectBuild& ob : objects) ob.bone = 0;
    }
    for (size_t i = 0; i < bones.size(); ++i)
        if (bones[i].parent >= 0 && bones[i].parent < int(bones.size())) bones[size_t(bones[i].parent)].children.push_back(int(i));

    // Compute bind matrices (world transforms of the rest pose).
    std::vector<Mat4> world(bones.size());
    for (size_t i = 0; i < bones.size(); ++i) {
        const Bone& b = model.bones.empty() ? Bone{} : model.bones[std::min(i, model.bones.size() - 1)];
        Mat4 local = Mat4::translate(b.trans) * Mat4::rotateXYZ(b.rot) * Mat4::scale(b.scale);
        int p = bones[i].parent;
        world[i] = (p >= 0) ? world[size_t(p)] * local : local;
    }

    for (size_t i = 0; i < bones.size(); ++i) {
        const Bone* src = i < model.bones.size() ? &model.bones[i] : nullptr;
        Bytes& d = bones[i].data;
        d.assign(kBoneSize, 0);
        wr32(d, 0x00, kBoneSize);
        wr32(d, 0x04, 0);  // mdl0Offset (patched)
        wr32(d, 0x08, 0);  // stringOffset (patched)
        wr32(d, 0x0C, uint32_t(i));
        wr32(d, 0x10, uint32_t(i));  // nodeId
        uint32_t flags = 0x11F;      // visible, identity rot/scale, etc.
        bool hasGeom = false;
        for (const ObjectBuild& ob : objects)
            if (ob.bone == int(i)) hasGeom = true;
        if (hasGeom) flags |= 0x100;
        wr32(d, 0x14, flags);
        wr32(d, 0x18, 0);
        wr32(d, 0x1C, 0);
        Vec3 sc = src ? src->scale : Vec3(1, 1, 1);
        Vec3 ro = src ? src->rot : Vec3(0, 0, 0);
        Vec3 tr = src ? src->trans : Vec3(0, 0, 0);
        putf(d, 0x20, sc.x);
        putf(d, 0x24, sc.y);
        putf(d, 0x28, sc.z);
        putf(d, 0x2C, ro.x);
        putf(d, 0x30, ro.y);
        putf(d, 0x34, ro.z);
        putf(d, 0x38, tr.x);
        putf(d, 0x3C, tr.y);
        putf(d, 0x40, tr.z);
        // extents
        putf(d, 0x44, -1.f);
        putf(d, 0x48, -1.f);
        putf(d, 0x4C, -1.f);
        putf(d, 0x50, 1.f);
        putf(d, 0x54, 1.f);
        putf(d, 0x58, 1.f);
        wr32(d, 0x5C, bones[i].parent >= 0 ? uint32_t(bones[i].parent) : 0);
        wr32(d, 0x60, bones[i].children.empty() ? 0 : uint32_t(bones[i].children.front()));
        wr32(d, 0x64, 0);
        wr32(d, 0x68, 0);
        wr32(d, 0x6C, 0);  // userDataOffset
        // transform (3x4) and inverse
        Mat4 m = world[i];
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) putf(d, 0x70 + size_t(r * 4 + c) * 4, m.at(r, c));
        Mat4 inv = m.inverse();
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) putf(d, 0xA0 + size_t(r * 4 + c) * 4, inv.at(r, c));
    }

    // ---- 4. materials + shaders ----
    struct MatBuild {
        std::string name;
        Bytes data;
        Bytes shader;
        int stageCount = 0;
    };
    std::vector<MatBuild> mats;
    for (size_t mi = 0; mi < model.materials.size(); ++mi) {
        const Material& m = model.materials[mi];
        MatBuild mb;
        mb.name = sanitize(m.name);

        std::vector<LayerRef> refs;
        for (const TexLayer& l : m.layers) {
            LayerRef r;
            r.image = l.image;
            auto it = imageToSlot.find(l.image);
            if (it != imageToSlot.end()) r.texName = texSlots[size_t(it->second)].name;
            r.wrapS = l.wrapS;
            r.wrapT = l.wrapT;
            r.magFilter = l.magFilter;
            refs.push_back(r);
        }

        fv::tev::Program prog = fv::tev::build(model, &m);
        ShaderBuild sh = buildShader(prog, m, int(mi));
        mb.shader = sh.data;
        mb.stageCount = sh.stageCount;
        mb.data = buildMaterial(m, prog, int(mi), refs, sh, 0);
        mats.push_back(mb);
    }
    // Materials referenced by objects but missing from the model get a default.
    for (const ObjectBuild& ob : objects) {
        if (ob.material >= 0 && ob.material < int(mats.size())) continue;
        // find or append default
        Material def;
        def.name = "material" + std::to_string(ob.material < 0 ? 0 : ob.material);
        fv::tev::Program prog = fv::tev::buildDefault();
        ShaderBuild sh = buildShader(prog, def, 0);
        MatBuild mb;
        mb.name = sanitize(def.name);
        mb.shader = sh.data;
        mb.stageCount = sh.stageCount;
        mb.data = buildMaterial(def, prog, int(mats.size()), {}, sh, 0);
        mats.push_back(mb);
    }

    // ---- 5. lay out sections ----
    // Node table: one entry per bone (nodeId = bone index).
    int nodeCount = int(bones.size());
    size_t tableLen = size_t(nodeCount + 1) * 4;

    // Group header sizes: 0x18 + entries*0x10 (ResourceGroup.Size)
    // ResourceGroup: totalSize|numEntries|first|last (0x10), then one ResourceEntry per
    // resource plus the sentinel entry at index 0.
    // ResourceGroup: 0x10 header + one sentinel entry + one entry per resource.
    // ResourceGroup: 0x18 header (totalSize|numEntries|sentinel entry) + numEntries records.
    // A BRRES ResourceGroup is 0x10 header + 0x10 sentinel record + n records.
    auto groupLen = [](size_t entries) { return entries == 0 ? size_t(0) : 0x18 + entries * 0x10; };

    // Definitions (node tree, node mix, draw opa, draw xlu)
    Bytes defsTree, defsMix, defsOpa, defsXlu;
    for (size_t i = 0; i < bones.size(); ++i) {
        defsTree.push_back(2);
        uint16_t parent = bones[i].parent >= 0 ? uint16_t(bones[i].parent) : 0;
        defsTree.push_back(uint8_t(uint16_t(i) >> 8));
        defsTree.push_back(uint8_t(uint16_t(i)));
        defsTree.push_back(uint8_t(parent >> 8));
        defsTree.push_back(uint8_t(parent));
    }
    defsTree.push_back(1);
    while (defsTree.size() % 4) defsTree.push_back(0);

    // one weight group per object (single bind -> weight 1 on the owner bone)
    std::vector<std::pair<int, int>> drawOpa, drawXlu;
    for (size_t oi = 0; oi < objects.size(); ++oi) {
        const ObjectBuild& ob = objects[oi];
        int mat = ob.material >= 0 ? ob.material : 0;
        bool xlu = mat < int(model.materials.size()) && model.materials[size_t(mat)].xlu;
        (xlu ? drawXlu : drawOpa).push_back({mat, int(oi)});
    }
    auto writeDraw = [](Bytes& b, const std::vector<std::pair<int, int>>& list) {
        for (const auto& e : list) {
            b.push_back(4);
            b.push_back(uint8_t(uint16_t(e.first) >> 8));
            b.push_back(uint8_t(uint16_t(e.first)));
            b.push_back(uint8_t(uint16_t(e.second) >> 8));
            b.push_back(uint8_t(uint16_t(e.second)));
            b.push_back(0);
            b.push_back(0);
            b.push_back(0);
        }
        b.push_back(1);
        while (b.size() % 4) b.push_back(0);
    };
    writeDraw(defsOpa, drawOpa);
    writeDraw(defsXlu, drawXlu);

    size_t defEntries = 0;
    if (!defsTree.empty()) ++defEntries;
    if (!defsMix.empty()) ++defEntries;
    if (!defsOpa.empty()) ++defEntries;
    if (!defsXlu.empty()) ++defEntries;
    size_t defGroupLen = defEntries ? 0x10 + (defEntries + 2) * 0x10 : 0;
    size_t defDataLen = defsTree.size() + defsMix.size() + defsOpa.size() + defsXlu.size();

    size_t boneDataLen = 0;
    for (const BoneBuild& b : bones) boneDataLen += b.data.size();

    // ---- lay out the file ----
    // header | node table | per-section group headers | section data | strings
    size_t headerLen = kHeaderSize;
    size_t pos = headerLen + tableLen;

    const size_t boneGroup = groupLen(bones.size());
    const size_t vertGroup = groupLen(objects.size());
    const size_t normGroup = groupLen(objects.size());
    const size_t matGroup = groupLen(mats.size());
    const size_t shaderGroup = groupLen(mats.size());
    const size_t objGroup = groupLen(objects.size());
    const size_t texGroup = groupLen(texSlots.size());

    size_t offDefs = alignUp(pos, 0x20);
    pos = offDefs + defGroupLen + defDataLen;
    size_t offBones = alignUp(pos, 0x20);
    pos = offBones + boneGroup + boneDataLen;
    size_t offVerts = alignUp(pos, 0x20);
    pos = offVerts + vertGroup;
    for (const MeshAssets& a : meshAssets) pos += alignUp(a.verts.size(), 0x20) + 0x40;
    size_t offNorms = alignUp(pos, 0x20);
    pos = offNorms + normGroup;
    for (const MeshAssets& a : meshAssets)
        if (!a.normals.empty()) pos += alignUp(a.normals.size(), 0x20) + 0x20;
    size_t offColors = pos;  // empty section
    size_t offUvs = pos;
    size_t offMats = alignUp(pos, 0x20);
    pos = offMats + matGroup;
    for (const MatBuild& m : mats) pos += m.data.size();
    size_t offShaders = alignUp(pos, 0x20);
    pos = offShaders + shaderGroup;
    for (const MatBuild& m : mats) pos += m.shader.size();
    size_t offObjects = alignUp(pos, 0x20);
    pos = offObjects + objGroup;
    for (const ObjectBuild& ob : objects) pos += kObjectSize + ob.defs.size() + ob.prims.size();
    size_t offTex = alignUp(pos, 0x20);
    pos = offTex + texGroup;
    for (const TexSlot& t : texSlots) pos += t.tex0.size();
    size_t offPal = 0;

    size_t dataEnd = pos;

    // String table
    std::vector<std::string> strings;
    auto addStr = [&strings](const std::string& s) {
        if (s.empty()) return;
        if (std::find(strings.begin(), strings.end(), s) == strings.end()) strings.push_back(s);
    };
    addStr(opt.name);
    for (const BoneBuild& b : bones) addStr(b.name);
    for (const ObjectBuild& ob : objects) addStr(ob.name);
    for (const MatBuild& m : mats) addStr(m.name);
    for (const TexSlot& t : texSlots) addStr(t.name);
    for (const TexSlot& t : texSlots) addStr(t.name);
    std::sort(strings.begin(), strings.end());

    size_t strOffset = alignUp(dataEnd, 4);
    size_t strLen = 0;
    for (const std::string& s : strings) strLen += 4 + alignUp(s.size() + 1, 4);  // u32 length prefix
    size_t total = strOffset + strLen;

    Bytes out(total, 0);

    // ---- MDL0 header ----
    std::memcpy(&out[0], "MDL0", 4);
    wr32(out, 4, uint32_t(total));
    wr32(out, 8, 9);   // version 9
    wr32(out, 12, 0);  // bresOffset
    size_t offsets[11] = {offBones, offVerts, offColors, offUvs, offNorms, offMats,
                          offShaders, offObjects, offTex, offPal, 0};
    for (int i = 0; i < 11; ++i) wr32(out, 0x10 + size_t(i) * 4, uint32_t(offsets[i]));

    // ---- props (0x40) ----
    size_t props = 0x40;
    wr32(out, props + 0x00, 0x40);
    wr32(out, props + 0x04, 0);  // mdl0Offset
    wr32(out, props + 0x08, 0);  // scalingRule
    wr32(out, props + 0x0C, 0);  // texMatrixMode
    int totalVerts = 0, totalFaces = 0;
    for (const ObjectBuild& ob : objects) {
        totalVerts += ob.numVerts;
        totalFaces += ob.numFaces;
    }
    wr32(out, props + 0x10, uint32_t(totalVerts));
    wr32(out, props + 0x14, uint32_t(totalFaces));
    wr32(out, props + 0x18, 0);  // origPathOffset
    wr32(out, props + 0x1C, uint32_t(nodeCount));
    out[props + 0x20] = 0;       // needNrmMtxArray
    out[props + 0x21] = 0;       // needTexMtxArray
    out[props + 0x22] = 1;       // enableExtents
    out[props + 0x23] = 0;       // envMtxMode
    wr32(out, props + 0x24, 0x40);
    // extents
    Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
    for (const Mesh& me : model.meshes)
        for (const Vertex& v : me.verts)
            for (int k = 0; k < 3; ++k) {
                mn[k] = std::min(mn[k], v.pos[k]);
                mx[k] = std::max(mx[k], v.pos[k]);
            }
    for (int k = 0; k < 3; ++k) putf(out, props + 0x28 + size_t(k) * 4, mn[k]);
    for (int k = 0; k < 3; ++k) putf(out, props + 0x34 + size_t(k) * 4, mx[k]);

    // ---- node table ----
    wr32(out, headerLen, uint32_t(nodeCount));
    for (int i = 0; i < nodeCount; ++i) wr32(out, headerLen + 4 + size_t(i) * 4, uint32_t(i));

    // ---- string table ----
    std::map<std::string, size_t> strPos;
    {
        size_t o = strOffset;
        for (const std::string& s : strings) {
            // BRESString: u32 length, then the characters. ResourceEntry.stringOffset points at the
            // length word (BrawlLib reads `new string((sbyte*) group + _stringOffset)`).
            strPos[s] = o;
            wr32(out, o, uint32_t(s.size()));
            std::memcpy(&out[o + 4], s.data(), s.size());
            o += alignUp(s.size() + 1, 4);
        }
    }
    auto stringAt = [&strPos](const std::string& s) -> size_t {
        auto it = strPos.find(s);
        return it == strPos.end() ? 0 : it->second;
    };

    // Writes a resource group header + entry table.
    struct GroupEntry {
        std::string name;
        size_t offset;
        Bytes data;
    };
    // Writes a group header + its ResourceEntry table.
    //
    // Layout (BrawlLib ResourceGroup): { u32 totalSize; u32 numEntries; u16 first; u16 last }
    // then numEntries + 1 entries of 0x10 bytes. Element 0 is the sentinel (id 0xFFFF) whose
    // left link is the tree root; elements 1..n are the resources. The table is a binary search
    // tree keyed by the prefix-compressed id, and `last` is the *id* of the final node, not an
    // index - writing an index there makes BrawlLib's lookup walk off the table.
    auto writeGroup = [&](size_t at, const std::vector<GroupEntry>& entries) {
        if (std::getenv("FV_DEBUG_GROUPS")) {
            std::printf("writeGroup @%zX n=%zu", at, entries.size());
            for (const GroupEntry& e : entries) std::printf(" [%s@%zX]", e.name.c_str(), e.offset);
            std::printf("\n");
        }
        if (entries.empty()) return;
        const size_t n = entries.size();
        // ResourceGroup: 0x10 header + 0x10 sentinel record + n records.
        size_t total = 0x18 + n * 0x10;  // ResourceGroup.Size = n*0x10 + 0x18
        wr32(out, at, uint32_t(total));
        wr32(out, at + 4, uint32_t(n));

        // ids, and a balanced insertion order (median first) so the tree stays shallow
        std::vector<uint16_t> ids(n);
        for (size_t i = 0; i < n; ++i) ids[i] = makeId(entries[i].name);
        // ResourceGroup._first is itself a ResourceEntry (0x18 header = totalSize|numEntries|entry),
        // so the record at group + 0x18 is entry 1 and BrawlLib's enumerator steps from there.
        std::vector<size_t> order(n);
        for (size_t i = 0; i < n; ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            if (ids[a] != ids[b]) return ids[a] < ids[b];
            return entries[a].name < entries[b].name;
        });

        // entry records live at at + 0x10 + i * 0x10; index 0 is the sentinel
        // ResourceEntry records are laid out at group+0x08 + i*0x10: i=0 is ResourceGroup._first
        // (the sentinel), so the first resource is record 1 at group+0x18.
        auto rec = [&](size_t idx) { return at + 0x08 + idx * 0x10; };  // rec(0)=sentinel, rec(1)=first resource
        std::vector<uint16_t> left(n + 1, 0), right(n + 1, 0);
        for (size_t i = 0; i < n; ++i) {
            wr16(out, rec(i + 1), ids[i]);                                   // id
            wr16(out, rec(i + 1) + 2, 0);                                    // flag
            wr32(out, rec(i + 1) + 8, uint32_t(stringAt(entries[i].name)));  // stringOffset: absolute file offset
            wr32(out, rec(i + 1) + 12, uint32_t(entries[i].offset - at));    // dataOffset (group-relative)
        }
        // The tree links live in the ResourceEntry records, so a node's index here is its record
        // index: 1 is the first resource at group + 0x18, and 0 means "no child".
        // `order` is the in-order sequence of resource indices (0-based); the record that holds
        // order[mid] is record order[mid] + 1.
        // The arrays are indexed by RECORD (rec(0) is the sentinel, rec(1)..rec(n) the resources),
        // so node j is record j. order[] holds resource indices, and resource order[mid] is
        // record order[mid] + 1.
        std::function<size_t(size_t, size_t)> build = [&](size_t lo, size_t hi) -> size_t {
            if (lo >= hi) return 0;
            size_t mid = lo + (hi - lo) / 2;
            size_t node = order[mid] + 1;  // record index of this node
            left[node] = build(lo, mid);
            right[node] = build(mid + 1, hi);
            return node;
        };
        if (n) left[0] = build(0, n);  // the sentinel's left holds the root

        // left/right are indexed by record number, so write node j into rec(j) exactly as the
        // build above stored it - no shifting.
        for (size_t i = 1; i <= n; ++i) {
            if (left[i] > n || right[i] > n) {
                // A child index past the table would send BrawlLib off the end; fall back to a
                // flat list (no links) rather than write a broken tree.
                std::fill(left.begin(), left.end(), 0);
                std::fill(right.begin(), right.end(), 0);
                break;
            }
        }
        // ResourceGroup._first sits at group + 0x18 and holds the sentinel: id 0xFFFF, flag 0,
        // left = tree root, right = 0. The resources follow it from group + 0x28.
        // ResourceGroup._first (the sentinel) sits at group + 0x08; the resources start at +0x18.
        // Write the sentinel's fields individually, in this order: id, flag, left, right.
        wr16(out, rec(0), uint16_t(0xFFFF));
        wr16(out, rec(0) + 2, 0);
        // Links: rec(0) is the sentinel (its left is the tree root); rec(1)..rec(n) are the
        // resources, each holding its children's record numbers, 0 meaning "no child".
        for (size_t i = 0; i <= n; ++i) {
            wr16(out, rec(i) + 4, left[i]);
            wr16(out, rec(i) + 6, right[i]);
        }
        if (std::getenv("FV_DEBUG_GROUPS")) {
            std::printf("group @%zX n=%zu total=%zu first=%s\n", at, n, total, entries.empty() ? "-" : entries[0].name.c_str());
            for (size_t i = 0; i <= n; ++i) {
                size_t e = rec(i);
                std::printf("  [%zu] id=%04X flag=%04X l=%04X r=%04X str=%08X data=%08X\n", i,
                            rd16(out, e), rd16(out, e + 2), rd16(out, e + 4), rd16(out, e + 6),
                            rd32(out, e + 8), rd32(out, e + 12));
            }
        }
    };

    // ---- definitions ----
    if (defGroupLen) {
        std::vector<GroupEntry> ents;
        size_t d = offDefs + defGroupLen;
        if (!defsTree.empty()) {
            ents.push_back({"NodeTree", d, {}});
            d += defsTree.size();
        }
        if (!defsMix.empty()) {
            ents.push_back({"NodeMix", d, {}});
            d += defsMix.size();
        }
        if (!defsOpa.empty()) {
            ents.push_back({"DrawOpa", d, {}});
            d += defsOpa.size();
        }
        if (!defsXlu.empty()) {
            ents.push_back({"DrawXlu", d, {}});
            d += defsXlu.size();
        }
        writeGroup(offDefs, ents);
        std::memcpy(&out[offDefs + defGroupLen], defsTree.data(), defsTree.size());
        size_t o2 = offDefs + defGroupLen + defsTree.size();
        if (!defsMix.empty()) {
            std::memcpy(&out[o2], defsMix.data(), defsMix.size());
            o2 += defsMix.size();
        }
        if (!defsOpa.empty()) {
            std::memcpy(&out[o2], defsOpa.data(), defsOpa.size());
            o2 += defsOpa.size();
        }
        if (!defsXlu.empty()) std::memcpy(&out[o2], defsXlu.data(), defsXlu.size());
    }

    // ---- bones ----
    {
        std::vector<GroupEntry> ents;
        size_t d = offBones + groupLen(bones.size());
        for (size_t i = 0; i < bones.size(); ++i) {
            Bytes b = bones[i].data;
            wr32(b, 0x04, 0);  // mdl0Offset placeholder (patched below)
            wr32(b, 0x08, uint32_t(stringAt(bones[i].name) - d));  // relative to the bone
            std::memcpy(&out[d], b.data(), b.size());
            ents.push_back({bones[i].name, d, {}});
            d += b.size();
        }
        writeGroup(offBones, ents);
        // patch mdl0Offset = -d
        for (const GroupEntry& e : ents) wr32(out, e.offset + 4, uint32_t(0u - uint32_t(e.offset)));
        if (std::getenv("FV_DEBUG_GROUPS")) {
            std::printf("after bones write, group @%zX:\n", offBones);
            for (size_t off = 0; off < 0x38; ++off) {
                if (off % 0x10 == 0) std::printf("  +%02zX:", off);
                std::printf(" %02X", out[offBones + off]);
                if (off % 0x10 == 0xF) std::printf("\n");
            }
        }
    }

    // ---- vertex / normal assets ----
    auto writeVertexGroup = [&](size_t at, size_t assetStart, int headerSize, bool normals) {
        std::vector<GroupEntry> ents;
        size_t d = assetStart;
        int index = 0;
        for (size_t i = 0; i < meshAssets.size(); ++i) {
            const MeshAssets& a = meshAssets[i];
            const Bytes& src = normals ? a.normals : a.verts;
            if (src.empty()) continue;
            size_t len = alignUp(src.size(), 0x20) + size_t(headerSize);
            Bytes h(len, 0);
            // dataLen covers the node's own header plus its payload: BrawlLib's VertexCodec reads
            // from _dataOffset and expects the node's declared length to contain that data.
            wr32(h, 0, uint32_t(len));
            wr32(h, 4, uint32_t(0u - uint32_t(d)));  // mdl0Offset
            wr32(h, 8, uint32_t(headerSize));        // dataOffset
            wr32(h, 12, 0);                          // stringOffset (patched)
            wr32(h, 16, uint32_t(index));
            wr32(h, 20, 1);                          // isXYZ
            wr32(h, 24, WT_Direct);                  // type
            h[28] = 1;                               // divisor
            h[29] = uint8_t(normals ? 12 : 12);      // entryStride
            wr16(h, 30, uint16_t(src.size() / 12));  // numVertices: float32 xyz, stride 12
            if (!normals) {
                // extents from the vertex array
                Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
                for (int v = 0; v < a.vCount; ++v)
                    for (int k = 0; k < 3; ++k) {
                        float f = rdf(a.verts, size_t(v) * 12 + size_t(k) * 4);
                        mn[k] = std::min(mn[k], f);
                        mx[k] = std::max(mx[k], f);
                    }
                for (int k = 0; k < 3; ++k) putf(h, 0x20 + size_t(k) * 4, mn[k]);
                for (int k = 0; k < 3; ++k) putf(h, 0x2C + size_t(k) * 4, mx[k]);
            }
            std::memcpy(&h[headerSize], src.data(), src.size());
            std::memcpy(&out[d], h.data(), h.size());
            std::string nm = opt.name + "_" + objects[i].name;
            if (objects[i].material >= 0 && objects[i].material < int(mats.size()))
                nm += "_" + mats[size_t(objects[i].material)].name;
            ents.push_back({nm, d, {}});
            d += len;
            ++index;
        }
        writeGroup(at, ents);
        // string offsets
        for (const GroupEntry& e : ents) wr32(out, e.offset + 12, uint32_t(stringAt(e.name) - e.offset));
    };
    writeVertexGroup(offVerts, offVerts + groupLen(objects.size()), 0x40, false);
    writeVertexGroup(offNorms, offNorms + groupLen(objects.size()), 0x20, true);

    // Diagnostics: dump every vertex/normal asset header so a mismatch against a real file can be
    // seen at a glance (--debug-assets / FV_DEBUG_ASSETS=1).
    if (std::getenv("FV_DEBUG_ASSETS")) {
        std::printf("MDL0 vertex/normal assets (%zu objects):\n", objects.size());
        std::printf("  idx  obj  vCount  vertLen  vertStride  normLen  normStride\n");
        for (size_t i = 0; i < objects.size(); ++i) {
            const MeshAssets& a = meshAssets[i];
            std::printf("  %3zu  %-3s  %6d  %7zu  %10d  %7zu  %10d\n", i,
                        objects[i].name.c_str(), a.vCount, alignUp(a.verts.size(), 0x20) + 0x40,
                        12, alignUp(a.normals.size(), 0x20) + 0x20, 12);
        }
    }

    // ---- materials ----
    {
        std::vector<GroupEntry> ents;
        size_t d = offMats + groupLen(mats.size());
        for (size_t i = 0; i < mats.size(); ++i) {
            std::memcpy(&out[d], mats[i].data.data(), mats[i].data.size());
            ents.push_back({mats[i].name, d, {}});
            d += mats[i].data.size();
        }
        writeGroup(offMats, ents);
        for (const GroupEntry& e : ents) {
            wr32(out, e.offset + 4, uint32_t(0u - uint32_t(e.offset)));  // mdl0Offset
            wr32(out, e.offset + 8, uint32_t(stringAt(e.name) - e.offset));
        }
    }

    // ---- shaders ----
    {
        std::vector<GroupEntry> ents;
        size_t d = offShaders + groupLen(mats.size());
        for (size_t i = 0; i < mats.size(); ++i) {
            std::memcpy(&out[d], mats[i].shader.data(), mats[i].shader.size());
            ents.push_back({mats[i].name, d, {}});
            d += mats[i].shader.size();
        }
        writeGroup(offShaders, ents);
        for (size_t i = 0; i < ents.size(); ++i) {
            // shader offset in the material, relative to the material
            size_t matOff = 0;
            for (const GroupEntry& me : ents) (void)me;
            // find the material entry offset
            size_t mOff = offMats + groupLen(mats.size());
            for (size_t k = 0; k < i; ++k) mOff += mats[k].data.size();
            matOff = mOff;
            int32_t delta = int32_t(ents[i].offset) - int32_t(matOff);
            wr32(out, matOff + 0x28, uint32_t(delta));
        }
    }

    // ---- objects ----
    {
        std::vector<GroupEntry> ents;
        size_t d = offObjects + groupLen(objects.size());
        for (size_t i = 0; i < objects.size(); ++i) {
            ObjectBuild& ob = objects[i];
            size_t defSize = ob.defs.size();
            size_t primSize = ob.prims.size();
            size_t len = kObjectSize + defSize + primSize;
            Bytes h(len, 0);
            wr32(h, 0x00, uint32_t(len));
            wr32(h, 0x04, uint32_t(0u - uint32_t(d)));  // mdl0Offset
            wr32(h, 0x08, uint32_t(ob.bone));           // nodeId
            wr32(h, 0x0C, ob.cpLo);
            wr32(h, 0x10, ob.cpHi);
            wr32(h, 0x14, ob.specs);
            // PrimDataGroup definitions at 0x18
            wr32(h, 0x18, uint32_t(defSize));
            wr32(h, 0x1C, uint32_t(defSize));
            wr32(h, 0x20, uint32_t(kObjectSize - 0x18));
            // PrimDataGroup primitives at 0x24
            wr32(h, 0x24, uint32_t(primSize));
            wr32(h, 0x28, uint32_t(primSize));
            wr32(h, 0x2C, uint32_t(kObjectSize - 0x24 + defSize));
            wr32(h, 0x30, ob.arrayFlags);
            wr32(h, 0x34, 0);  // flag
            wr32(h, 0x38, 0);  // stringOffset (patched)
            wr32(h, 0x3C, uint32_t(i));
            wr32(h, 0x40, uint32_t(ob.numVerts));
            wr32(h, 0x44, uint32_t(ob.numFaces));
            wr16(h, 0x48, uint16_t(i));   // vertexId
            wr16(h, 0x4A, ob.hasNormals ? uint16_t(i) : uint16_t(0xFFFF));
            wr16(h, 0x4C, ob.hasColor ? uint16_t(0) : uint16_t(0xFFFF));
            wr16(h, 0x4E, 0xFFFF);
            for (int u = 0; u < 8; ++u) wr16(h, 0x50 + size_t(u) * 2, u < ob.uvCount ? uint16_t(u) : uint16_t(0xFFFF));
            std::memcpy(&h[kObjectSize], ob.defs.data(), defSize);
            std::memcpy(&h[kObjectSize + defSize], ob.prims.data(), primSize);
            std::memcpy(&out[d], h.data(), h.size());
            ents.push_back({ob.name, d, {}});
            d += len;
        }
        writeGroup(offObjects, ents);
        for (const GroupEntry& e : ents) wr32(out, e.offset + 0x38, uint32_t(stringAt(e.name) - e.offset));
    }

    // ---- textures ----
    {
        std::vector<GroupEntry> ents;
        size_t d = offTex + groupLen(texSlots.size());
        for (const TexSlot& t : texSlots) {
            Bytes b = t.tex0;
            wr32(b, 0x14, uint32_t(stringAt(t.name) - d));
            wr32(b, 12, uint32_t(0u - uint32_t(d)));  // bresOffset
            std::memcpy(&out[d], b.data(), b.size());
            ents.push_back({t.name, d, {}});
            d += b.size();
        }
        writeGroup(offTex, ents);
    }

    // texture names inside material texture references
    for (size_t i = 0; i < mats.size() && i < model.materials.size(); ++i) {
        const Material& m = model.materials[i];
        size_t matOff = offMats + groupLen(mats.size());
        for (size_t k = 0; k < i; ++k) matOff += mats[k].data.size();
        size_t refOff = matOff + kMatSize;
        for (size_t l = 0; l < m.layers.size() && l < 8; ++l) {
            auto it = imageToSlot.find(m.layers[l].image);
            if (it == imageToSlot.end()) continue;
            const std::string& tn = texSlots[size_t(it->second)].name;
            size_t ro = refOff + l * kTexRefSize;
            wr32(out, ro + 0x00, uint32_t(int32_t(stringAt(tn)) - int32_t(ro)));
            wr32(out, ro + 0x04, 0);
            wr32(out, ro + 0x10, uint32_t(l));
            wr32(out, ro + 0x14, uint32_t(l));
            wr32(out, ro + 0x18, uint32_t(m.layers[l].wrapS));
            wr32(out, ro + 0x1C, uint32_t(m.layers[l].wrapT));
            wr32(out, ro + 0x20, 5);  // min filter linear mipmap linear
            wr32(out, ro + 0x24, uint32_t(m.layers[l].magFilter));
            putf(out, ro + 0x28, 0.f);
            wr32(out, ro + 0x2C, 0);
            out[ro + 0x30] = 0;
            out[ro + 0x31] = 0;
            wr16(out, ro + 0x32, 0);
        }
    }

    return out;
}

// ---------------------------------------------------------------------------
Bytes writeMdl0Brres(const Model& model, const Mdl0Options& opt) {
    Mdl0Options o = opt;
    if (o.name.empty()) o.name = model.name.empty() ? "model" : model.name;
    Bytes mdl0 = writeMdl0(model, o);

    std::vector<BresGroup> groups;
    BresGroup root;
    root.name = "Root";
    root.entries.push_back({sanitize(o.name), mdl0});
    groups.push_back(root);

    BresGroup tex;
    tex.name = "Tex";
    for (const Image& img : model.images) {
        if (img.rgba.empty() || img.width <= 0 || img.height <= 0) continue;
        std::string nm;
        int fmt = o.texFormat;
        if (o.texPaletted && fmt < 0 && img.width * img.height <= 256 * 256) fmt = gx::C8;
        Bytes t = buildTex0(img, o, nm, fmt);
        if (t.empty()) continue;
        // Patch the TEX0 string offset later; writeBrres does not know resource
        // internals, so the name is written into the resource here.
        wr32(t, 0x14, 0);
        tex.entries.push_back({nm, t});
    }
    if (!tex.entries.empty()) groups.push_back(tex);

    Bytes brres = writeBrres(groups, 0x0100);
    if (std::getenv("FV_DEBUG_GROUPS")) {
        std::printf("writeMdl0Brres: groups=%zu out=%zu\n", groups.size(), brres.size());
        for (const BresGroup& g : groups) {
            std::printf("  group %s:", g.name.c_str());
            for (const BresEntry& e : g.entries) std::printf(" %s(%zu)", e.name.c_str(), e.data.size());
            std::printf("\n");
        }
    }
    return brres;
}

}  // namespace fv
