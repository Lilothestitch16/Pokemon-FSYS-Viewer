// BRRES writer for Super Smash Bros. Brawl (MDL0 v9, TEX0 v1, PLT0 v1,
// CHR0 v4, PAT0 v3). Layouts follow BrawlLib (BrawlCrate) and the NW4R
// runtime conventions; register encodings are the GameCube/Wii GX ones.
#include "brres.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <stdexcept>

#include "formats/gxtexture.h"
#include "scene/tev.h"
#include "util/binary.h"

namespace fv {

namespace {

constexpr float kRad2Deg = 57.29577951308232f;

// ================================================================ buffer
struct Buf {
    Bytes d;
    size_t pos() const { return d.size(); }
    void u8(uint32_t v) { d.push_back(uint8_t(v)); }
    void u16(uint32_t v) { u8(v >> 8); u8(v); }
    void u24(uint32_t v) { u8(v >> 16); u8(v >> 8); u8(v); }
    void u32(uint32_t v) { u16(v >> 16); u16(v); }
    void i32(int32_t v) { u32(uint32_t(v)); }
    void f32(float f) { uint32_t v; std::memcpy(&v, &f, 4); u32(v); }
    void zeros(size_t n) { d.insert(d.end(), n, 0); }
    void align(size_t a) { while (d.size() % a) d.push_back(0); }
    void tag(const char* t) { for (int i = 0; i < 4; ++i) u8(uint8_t(t[i])); }
    void put32(size_t at, uint32_t v) { wr32(d, at, v); }
    void put16(size_t at, uint32_t v) { wr16(d, at, uint16_t(v)); }
    void putf(size_t at, float f) { wrf(d, at, f); }
    // GX BP command: 0x61, register, 24-bit value
    void bp(uint8_t reg, uint32_t v) { u8(0x61); u8(reg); u24(v & 0xFFFFFF); }
    // GX XF single-register load
    void xf(uint16_t addr, uint32_t v) { u8(0x10); u16(0); u16(addr); u32(v); }
};

// string references resolved once the string table is written
struct StrFix { size_t pos; size_t base; std::string s; };

// ======================================================= resource groups
uint8_t charAt(const std::string& s, int i) { return i >= 0 && size_t(i) < s.size() ? uint8_t(s[i]) : 0; }
int compareBits(int b1, int b2) {
    for (int i = 8, b = 0x80; i-- != 0; b >>= 1)
        if ((b1 & b) != (b2 & b)) return i;
    return 0;
}
struct GEntry { uint16_t id = 0xFFFF, left = 0, right = 0; std::string name; bool root = false; };

// Port of BrawlLib ResourceEntry.Build (NW4R patricia tree over names).
void buildEntry(std::vector<GEntry>& list, int index) {
    GEntry& entry = list[index];
    int prev = 0;
    int current = list[0].left;
    bool isRight = false;
    const std::string& name = entry.name;
    int strLen = int(name.size());
    int eIndex = strLen - 1, eBits = compareBits(charAt(name, eIndex), 0), val;
    entry.id = uint16_t((eIndex << 3) | eBits);
    entry.left = entry.right = uint16_t(index);
    while (entry.id <= list[current].id && list[prev].id > list[current].id) {
        if (entry.id == list[current].id) {
            const std::string& s = list[current].name;
            for (eIndex = strLen; eIndex-- > 0 && charAt(name, eIndex) == charAt(s, eIndex);) {}
            eBits = compareBits(charAt(name, eIndex), charAt(s, eIndex));
            entry.id = uint16_t((eIndex << 3) | eBits);
            if ((charAt(s, eIndex) >> eBits) & 1) { entry.left = uint16_t(index); entry.right = uint16_t(current); }
            else { entry.left = uint16_t(current); entry.right = uint16_t(index); }
        }
        val = list[current].id >> 3;
        isRight = val < strLen && ((charAt(name, val) >> (list[current].id & 7)) & 1) != 0;
        prev = current;
        current = isRight ? list[current].right : list[current].left;
    }
    const GEntry& cur = list[current];
    int curLen = cur.root ? 0 : int(cur.name.size());
    if (curLen == strLen && !cur.root && ((charAt(cur.name, eIndex) >> eBits) & 1)) entry.right = uint16_t(current);
    else entry.left = uint16_t(current);
    if (isRight) list[prev].right = uint16_t(index);
    else list[prev].left = uint16_t(index);
}

struct Group {
    size_t at = 0;  // absolute position of the group in the buffer
    std::vector<std::string> names;
    size_t dataPos(size_t i) const { return at + 8 + (i + 1) * 0x10 + 0x0C; }
};

// Writes a resource group; data offsets are patched later with setData.
Group writeGroup(Buf& b, std::vector<StrFix>& fx, const std::vector<std::string>& names) {
    Group g;
    g.at = b.pos();
    g.names = names;
    std::vector<GEntry> list(names.size() + 1);
    list[0].root = true;
    for (size_t i = 0; i < names.size(); ++i) list[i + 1].name = names[i];
    for (size_t i = 1; i < list.size(); ++i) buildEntry(list, int(i));
    b.u32(uint32_t(0x18 + names.size() * 0x10));
    b.u32(uint32_t(names.size()));
    for (size_t i = 0; i < list.size(); ++i) {
        b.u16(list[i].id); b.u16(0); b.u16(list[i].left); b.u16(list[i].right);
        if (i == 0) { b.u32(0); b.u32(0); }
        else {
            fx.push_back({b.pos(), g.at, names[i - 1]});
            b.u32(0);
            b.u32(0);  // data offset, patched
        }
    }
    return g;
}
void setData(Buf& b, const Group& g, size_t i, size_t target) { b.put32(g.dataPos(i), uint32_t(int32_t(target - g.at))); }

// ============================================================== math helpers
void toEulerDeg(const Mat4& Min, Vec3& s, Vec3& rDeg, Vec3& t) {
    Vec3 r;
    decomposeEuler(Min, s, r, t);
    rDeg = {r.x * kRad2Deg, r.y * kRad2Deg, r.z * kRad2Deg};
}
float nearestAngle(float a, float ref) {
    while (a - ref > 180.f) a -= 360.f;
    while (a - ref < -180.f) a += 360.f;
    return a;
}
float clean(float v) { return std::fabs(v) < 1e-6f ? 0.f : v; }

std::string sanitize(std::string s, const std::string& fallback) {
    std::string o;
    for (char c : s) o += (std::isalnum(uint8_t(c)) || c == '_' || c == '-' || c == '.') ? c : '_';
    return o.empty() ? fallback : o;
}
std::string uniqueName(std::set<std::string>& used, std::string n) {
    std::string base = n;
    for (int i = 1; used.count(n); ++i) n = base + "_" + std::to_string(i);
    used.insert(n);
    return n;
}

// ======================================================== converted model
struct Influence { std::vector<std::pair<int, float>> w; };

struct OutVertex {
    Vec3 pos, nrm;
    Vec4 color;
    int node = -1;  // matrix node (bone node or influence node)
};

struct OutObject {
    std::string name;
    int material = -1, srcMesh = -1;
    int singleNode = -1;  // >=0: single bound
    std::vector<OutVertex> v;
    std::vector<std::vector<Vec2>> uvSets;  // baked per texgen layer, then the mesh's other UV layers
    int texUvArrays = 0;                     // arrays used by the material's texture references
    std::vector<std::array<int, 2>> uvWrap;  // per UV array: wrap S/T of its texture layer (-1: fold never)
    std::vector<uint32_t> tri;
    bool hasColor = false;
    bool texMtx = false;  // per-vertex env texture matrices
    std::vector<int> envGens;  // texgen indices that need texture matrices
    int visBone = 0;
    bool xlu = false;
    // morph (shape) targets, converted exactly like the base vertices
    std::vector<std::vector<Vec3>> morphPos, morphNrm;
    std::string vtxName, nrmName;  // array names (SHP0 refers to them)
};

struct OutLayer { int srcLayer; int image; bool env; int uvSlot; };  // uvSlot: index into object's uvSets
struct OutMaterial {
    std::string name;
    int src = -1;
    tev::Program prog;
    std::vector<OutLayer> layers;     // brawl texture refs in order
    std::map<int, int> layerToRef;    // program layer -> ref index
    std::vector<int> uvOnlyLayers;    // plain materials: the game's other UV-mapped layers (UV arrays, no texture ref)
    int cull = 2;
    bool xlu = false;
};

// GX stage compile result
struct HwStage {
    int texmap = 7, texcoord = 7, chan = 7;
    bool texEnable = false;
    uint32_t colorEnv = 0, alphaEnv = 0;
    int kcsel = 0x0C, kasel = 0x1C;
};
struct ConstLoc { int kreg = -1, kch = -1; bool krgb = false; int creg = -1; bool cregSplat = false; };
struct HwShader {
    std::vector<HwStage> stages;
    std::vector<ConstLoc> loc;    // where each program constant lives (for CLR0)
    float konst[4][4] = {};       // K0..K3 RGBA
    float cregs[3][4] = {};       // C0..C2 preloaded constants
    bool ok = true;
    std::string error;
};

// Compile a decompiled TEV program to GX stages with register allocation.
HwShader compileTev(const tev::Program& p, const Material* mat, const std::map<int, int>& layerToRef) {
    HwShader hw;
    // ---- constants -> konst channels
    struct Slot { int reg = -1, ch = -1; bool rgb = false; bool creg = false; int cr = -1; bool splat = false; };
    std::vector<Slot> cslot(p.consts.size());
    bool kUsed[4][4] = {};
    for (size_t i = 0; i < p.consts.size(); ++i) {
        if (p.consts[i].scalar) continue;
        for (int r = 0; r < 4; ++r)
            if (!kUsed[r][0] && !kUsed[r][1] && !kUsed[r][2]) {
                kUsed[r][0] = kUsed[r][1] = kUsed[r][2] = true;
                cslot[i] = {r, 0, true, false};
                break;
            }
        if (cslot[i].reg < 0) { hw.ok = false; hw.error = "too many colour constants"; return hw; }
    }
    for (size_t i = 0; i < p.consts.size(); ++i) {
        if (!p.consts[i].scalar) continue;
        bool done = false;
        for (int ch : {3, 0, 1, 2}) {
            for (int r = 0; r < 4 && !done; ++r)
                if (!kUsed[r][ch]) { kUsed[r][ch] = true; cslot[i] = {r, ch, false, false}; done = true; }
            if (done) break;
        }
        if (!done) { hw.ok = false; hw.error = "too many scalar constants"; return hw; }
    }
    for (size_t i = 0; i < p.consts.size(); ++i) {
        Vec4 v = mat ? tev::constValue(p.consts[i], *mat, nullptr) : Vec4(0.8f, 0.8f, 0.8f, 1);
        if (cslot[i].rgb) { hw.konst[cslot[i].reg][0] = v.x; hw.konst[cslot[i].reg][1] = v.y; hw.konst[cslot[i].reg][2] = v.z; }
        else hw.konst[cslot[i].reg][cslot[i].ch] = v.x;
    }
    auto kcselOf = [&](int c, bool scalar) { const Slot& s = cslot[c]; return scalar ? 0x10 + s.reg + 4 * s.ch : 0x0C + s.reg; };

    // ---- live ranges
    std::map<int, int> pos;
    for (size_t i = 0; i < p.order.size(); ++i) pos[p.order[i]] = int(i);
    std::map<int, int> lastUse;
    for (size_t i = 0; i < p.order.size(); ++i) {
        const tev::Stage& st = p.stages[p.order[i]];
        for (const tev::In& in : st.c) if (in.src == tev::Src::Node) lastUse[in.idx] = int(i);
        for (const tev::In& in : st.a) if (in.src == tev::Src::Node) lastUse[in.idx] = int(i);
    }
    int regOwner[4] = {-1, -1, -1, -1};  // PREV, REG0, REG1, REG2 (= C0..C2)
    bool regReserved[4] = {};
    std::map<int, int> regOf;
    int preloadNext = 3;  // reserve C2, then C1 for conflicting constants

    for (size_t i = 0; i < p.order.size(); ++i) {
        int sid = p.order[i];
        const tev::Stage& st = p.stages[sid];
        HwStage h;
        if (st.tex >= 0) {
            auto it = layerToRef.find(st.tex);
            if (it != layerToRef.end()) { h.texmap = it->second; h.texcoord = it->second; h.texEnable = true; }
        }
        bool usesRas = false;
        for (const tev::In& in : st.c) usesRas |= in.src == tev::Src::Ras;
        for (const tev::In& in : st.a) usesRas |= in.src == tev::Src::Ras;
        if (usesRas) h.chan = st.ras == 1 ? 1 : 0;
        int kc = -1, ka = -1;  // konst selection chosen for this stage
        auto colorIn = [&](const tev::In& in) -> int {
            switch (in.sel) {
                case tev::Sel::Zero: return 15;
                case tev::Sel::One: return 12;
                case tev::Sel::Half: return 13;
                default: break;
            }
            bool a = in.sel == tev::Sel::A;
            switch (in.src) {
                case tev::Src::Tex: return a ? 9 : 8;
                case tev::Src::Ras: return a ? 11 : 10;
                case tev::Src::Node: { int r = regOf.count(in.idx) ? regOf[in.idx] : 0; return r * 2 + (a ? 1 : 0); }
                case tev::Src::Const: {
                    int want = kcselOf(in.idx, in.sel == tev::Sel::X);
                    if (kc < 0 || kc == want) { kc = want; return 14; }
                    // conflict: place this constant in a preloaded colour register
                    if (!cslot[in.idx].creg) {
                        while (preloadNext >= 1 && (regReserved[preloadNext] || regOwner[preloadNext] >= 0)) --preloadNext;
                        if (preloadNext < 1) { hw.ok = false; hw.error = "constant register pressure"; return 15; }
                        regReserved[preloadNext] = true;
                        Vec4 v = mat ? tev::constValue(p.consts[in.idx], *mat, nullptr) : Vec4();
                        float* c = hw.cregs[preloadNext - 1];
                        bool splat = in.sel == tev::Sel::X;
                        if (splat) c[0] = c[1] = c[2] = c[3] = v.x;
                        else { c[0] = v.x; c[1] = v.y; c[2] = v.z; c[3] = v.w; }
                        cslot[in.idx].creg = true;
                        cslot[in.idx].cr = preloadNext;
                        cslot[in.idx].splat = splat;
                    }
                    return cslot[in.idx].cr * 2;
                }
                default: return 15;
            }
        };
        auto alphaIn = [&](const tev::In& in) -> int {
            switch (in.sel) {
                case tev::Sel::Zero: return 7;
                case tev::Sel::One: if (ka < 0 || ka == 0x00) { ka = 0x00; return 6; } return 7;
                case tev::Sel::Half: if (ka < 0 || ka == 0x04) { ka = 0x04; return 6; } return 7;
                default: break;
            }
            switch (in.src) {
                case tev::Src::Tex: return 4;
                case tev::Src::Ras: return 5;
                case tev::Src::Node: { int r = regOf.count(in.idx) ? regOf[in.idx] : 0; return r; }
                case tev::Src::Const: {
                    if (cslot[in.idx].creg) return cslot[in.idx].cr;
                    int want = kcselOf(in.idx, true);
                    if (ka < 0 || ka == want) { ka = want; return 6; }
                    hw.ok = false; hw.error = "alpha konst conflict"; return 7;
                }
                default: return 7;
            }
        };
        int c[4] = {15, 15, 15, 15}, a[4] = {7, 7, 7, 7};
        if (st.colorSet) for (int k = 0; k < 4; ++k) c[k] = colorIn(st.c[k]);
        else c[3] = 0;  // pass PREV-ish (overwritten value unused)
        if (st.alphaSet) for (int k = 0; k < 4; ++k) a[k] = alphaIn(st.a[k]);
        // destination register
        for (int r = 0; r < 4; ++r)
            if (regOwner[r] >= 0 && lastUse.count(regOwner[r]) && lastUse[regOwner[r]] <= int(i)) regOwner[r] = -1;
        int dest = -1;
        if (sid == p.root) dest = 0;
        else
            for (int r : {0, 1, 2, 3})
                if (regOwner[r] < 0 && !regReserved[r]) { dest = r; break; }
        if (dest < 0) { hw.ok = false; hw.error = "out of TEV registers"; return hw; }
        regOwner[dest] = sid;
        regOf[sid] = dest;
        auto env = [](int op, int bias, int scale, bool clamp, int& sub, int& b, int& sc) {
            if (op >= 8) { b = 3; sub = op & 1; sc = (op - 8) >> 1; }
            else { b = bias; sub = op == 1; sc = scale; }
            (void)clamp;
        };
        int sub, bias, scale;
        env(st.colorSet ? st.cop : 0, st.cbias, st.cscale, st.cclamp, sub, bias, scale);
        h.colorEnv = uint32_t(c[3]) | uint32_t(c[2]) << 4 | uint32_t(c[1]) << 8 | uint32_t(c[0]) << 12 |
                     uint32_t(bias) << 16 | uint32_t(sub) << 18 | uint32_t(st.colorSet ? st.cclamp : 1) << 19 |
                     uint32_t(scale) << 20 | uint32_t(dest) << 22;
        env(st.alphaSet ? st.aop : 0, st.abias, st.ascale, st.aclamp, sub, bias, scale);
        h.alphaEnv = uint32_t(a[3]) << 4 | uint32_t(a[2]) << 7 | uint32_t(a[1]) << 10 | uint32_t(a[0]) << 13 |
                     uint32_t(bias) << 16 | uint32_t(sub) << 18 | uint32_t(st.alphaSet ? st.aclamp : 1) << 19 |
                     uint32_t(scale) << 20 | uint32_t(dest) << 22;
        if (kc >= 0) h.kcsel = kc;
        if (ka >= 0) h.kasel = ka;
        hw.stages.push_back(h);
    }
    if (hw.stages.size() > 16) { hw.ok = false; hw.error = "more than 16 TEV stages"; }
    for (const Slot& sl : cslot) hw.loc.push_back({sl.reg, sl.ch, sl.rgb, sl.creg ? sl.cr - 1 : -1, sl.splat});
    return hw;
}

uint32_t konstLo(const float* c) {
    auto q = [](float v) { return uint32_t(std::clamp(int(std::lround(v * 255.f)), 0, 255)); };
    return 0x800000u | q(c[3]) << 12 | q(c[0]);
}
uint32_t konstHi(const float* c) {
    auto q = [](float v) { return uint32_t(std::clamp(int(std::lround(v * 255.f)), 0, 255)); };
    return 0x800000u | q(c[1]) << 12 | q(c[2]);
}
uint32_t cregLo(const float* c) {
    auto q = [](float v) { return uint32_t(std::clamp(int(std::lround(v * 255.f)), -1024, 1023)) & 0x7FF; };
    return q(c[3]) << 12 | q(c[0]);
}
uint32_t cregHi(const float* c) {
    auto q = [](float v) { return uint32_t(std::clamp(int(std::lround(v * 255.f)), -1024, 1023)) & 0x7FF; };
    return q(c[1]) << 12 | q(c[2]);
}

// light channel control register
uint32_t chanCtrl(bool lighting, bool matVtx, bool ambVtx, int diffFn, int attn /*0 none 1 spec 2 spot*/) {
    uint32_t v = 0;
    if (matVtx) v |= 1;
    if (lighting) v |= 2 | 4;  // enabled, light 0 (the light set can replace the mask)
    if (ambVtx) v |= 1 << 6;
    v |= uint32_t(diffFn & 3) << 7;
    if (attn) { v |= 1 << 9; if (attn == 2) v |= 1 << 10; }
    return v;
}

int gxDepth(int f) { return std::clamp(f, 0, 7); }

// Per-frame samples -> Hermite keys (frame, value, slope) within a tolerance,
// written as an I12 block: u16 count, u16 pad, f32 frame scale, then the keys.
// recip < 0: NW4R frame scale (1 - eps) / (last - first key); otherwise given.
void writeKeys(Buf& b, const std::vector<float>& y, float tol, float recip = -1.f) {
    int frames = int(y.size());
    std::vector<float> tg(frames, 0.f);
    for (int f = 0; f < frames && frames > 1; ++f) {
        float prev = y[std::max(0, f - 1)], next = y[std::min(frames - 1, f + 1)];
        tg[f] = (f == 0 || f == frames - 1) ? (next - prev) : (next - prev) * 0.5f;
    }
    auto herm = [&](int a, int z, float f) {
        float span = float(z - a), t = (f - a) / span, t2 = t * t, t3 = t2 * t;
        return (2 * t3 - 3 * t2 + 1) * y[a] + (t3 - 2 * t2 + t) * tg[a] * span + (-2 * t3 + 3 * t2) * y[z] + (t3 - t2) * tg[z] * span;
    };
    std::vector<int> keys = {0};
    int a = 0;
    while (a < frames - 1) {
        int z = a + 1;
        while (z + 1 < frames) {
            int cand = z + 1;
            bool ok = true;
            for (int f = a + 1; f < cand && ok; ++f) ok = std::fabs(herm(a, cand, float(f)) - y[f]) <= tol;
            if (!ok) break;
            z = cand;
        }
        keys.push_back(z);
        a = z;
    }
    float range = float(keys.back() - keys.front());
    float oneMinusEps;
    uint32_t bits = 0x3F7FFFFF;
    std::memcpy(&oneMinusEps, &bits, 4);
    b.u16(uint32_t(keys.size())); b.u16(0);
    b.f32(recip >= 0 ? recip : range > 0 ? oneMinusEps / range : 0);
    for (int f : keys) { b.f32(float(f)); b.f32(y[f]); b.f32(tg[f]); }
}

bool constantTrack(const std::vector<float>& y, float eps) {
    for (float v : y) if (std::fabs(v - y[0]) > eps) return false;
    return true;
}

// ---------------------------------------------------------- triangle strips
// GX strips: triangle k is (s[k], s[k+1], s[k+2]) for even k and
// (s[k+1], s[k], s[k+2]) for odd k, so every strip triangle keeps the facing
// (cyclic vertex order) of the original triangle it replaces. Greedy builder:
// start at the triangle with the fewest free neighbours, try its three
// rotations, keep the longest strip. Single triangles stay a triangle list.
struct Stripped { std::vector<std::vector<uint32_t>> strips; std::vector<uint32_t> tris; };
Stripped stripify(const std::vector<uint32_t>& tri) {
    Stripped out;
    size_t nt = tri.size() / 3;
    std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> edge;  // directed edge -> triangles
    for (uint32_t t = 0; t < nt; ++t)
        for (int e = 0; e < 3; ++e) edge[{tri[3 * t + e], tri[3 * t + (e + 1) % 3]}].push_back(t);
    std::vector<char> used(nt, 0);
    auto third = [&](uint32_t t, uint32_t p, uint32_t q) {  // vertex after directed edge p->q in t
        for (int e = 0; e < 3; ++e)
            if (tri[3 * t + e] == p && tri[3 * t + (e + 1) % 3] == q) return int64_t(tri[3 * t + (e + 2) % 3]);
        return int64_t(-1);
    };
    auto findTri = [&](uint32_t p, uint32_t q, const std::vector<char>& mark) -> int64_t {
        auto it = edge.find({p, q});
        if (it == edge.end()) return -1;
        for (uint32_t t : it->second) if (!used[t] && !mark[t]) return t;
        return -1;
    };
    auto freeNeighbours = [&](uint32_t t) {
        int n = 0;
        for (int e = 0; e < 3; ++e) {
            auto it = edge.find({tri[3 * t + (e + 1) % 3], tri[3 * t + e]});
            if (it != edge.end()) for (uint32_t u : it->second) if (!used[u] && u != t) { ++n; break; }
        }
        return n;
    };
    std::vector<char> mark(nt, 0);
    auto grow = [&](uint32_t t, int rot, std::vector<uint32_t>& s, std::vector<uint32_t>& ts) {
        s = {tri[3 * t + rot], tri[3 * t + (rot + 1) % 3], tri[3 * t + (rot + 2) % 3]};
        ts = {t};
        mark[t] = 1;
        while (s.size() < 65535) {
            size_t k = s.size() - 2;  // index of the next triangle
            uint32_t a = s[k], b = s[k + 1];
            int64_t n = (k % 2 == 0) ? findTri(a, b, mark) : findTri(b, a, mark);
            if (n < 0) break;
            int64_t x = (k % 2 == 0) ? third(uint32_t(n), a, b) : third(uint32_t(n), b, a);
            if (x < 0) break;
            s.push_back(uint32_t(x));
            ts.push_back(uint32_t(n));
            mark[n] = 1;
        }
        for (uint32_t u : ts) mark[u] = 0;
    };
    for (;;) {
        int64_t start = -1;
        int best = 4;
        for (uint32_t t = 0; t < nt; ++t)
            if (!used[t]) { int f = freeNeighbours(t); if (f < best) { best = f; start = t; if (f == 0) break; } }
        if (start < 0) break;
        std::vector<uint32_t> bs, bt, s, ts;
        for (int r = 0; r < 3; ++r) {
            grow(uint32_t(start), r, s, ts);
            if (s.size() > bs.size()) { bs = s; bt = ts; }
        }
        for (uint32_t u : bt) used[u] = 1;
        if (bs.size() == 3) out.tris.insert(out.tris.end(), bs.begin(), bs.end());
        else out.strips.push_back(std::move(bs));
    }
    return out;
}

// Reference evaluation of a decompiled program (same semantics as Program::glsl)
struct EvalIn { std::map<int, Vec4> tex; Vec4 ras0, ras1; };
Vec4 evalProgram(const tev::Program& p, const Material* mat, const EvalIn& in, const MaterialState* mst = nullptr) {
    std::map<int, Vec4> node;
    auto fetch = [&](const tev::Stage& st, const tev::In& x, bool alpha) -> Vec4 {
        switch (x.sel) {
            case tev::Sel::Zero: return Vec4(0, 0, 0, 0);
            case tev::Sel::One: return Vec4(1, 1, 1, 1);
            case tev::Sel::Half: return Vec4(0.5f, 0.5f, 0.5f, 0.5f);
            default: break;
        }
        Vec4 v;
        switch (x.src) {
            case tev::Src::Tex: v = st.tex >= 0 && in.tex.count(st.tex) ? in.tex.at(st.tex) : Vec4(1, 1, 1, 1); break;
            case tev::Src::Ras: v = st.ras == 1 ? in.ras1 : in.ras0; break;
            case tev::Src::Node: v = node[x.idx]; break;
            case tev::Src::Const: v = mat ? tev::constValue(p.consts[x.idx], *mat, mst) : Vec4(0.8f, 0.8f, 0.8f, 1); break;
            default: return Vec4(0, 0, 0, 0);
        }
        float s = x.sel == tev::Sel::X ? v.x : x.sel == tev::Sel::A ? v.w : alpha ? v.x : -1e30f;
        if (s != -1e30f) return Vec4(s, s, s, s);
        return v;
    };
    auto comb = [](float a, float b, float c, float d, float a0, float b0, int op, int bias, int scale, bool clamp, bool rgbCmp) {
        (void)rgbCmp;
        float r;
        switch (op) {
            case 0: r = d + a * (1 - c) + b * c; break;
            case 1: r = d - (a * (1 - c) + b * c); break;
            case 8: case 14: r = d + ((op == 8 ? a0 > b0 : a > b) ? c : 0); break;
            case 9: case 15: r = d + ((op == 9 ? std::fabs(a0 - b0) < 0.002f : std::fabs(a - b) < 0.002f) ? c : 0); break;
            default: r = d; break;
        }
        if (op == 0 || op == 1) {
            if (bias == 1) r += 0.5f;
            if (bias == 2) r -= 0.5f;
            r *= scale == 1 ? 2.f : scale == 2 ? 4.f : scale == 3 ? 0.5f : 1.f;
        }
        return clamp ? std::clamp(r, 0.f, 1.f) : r;
    };
    for (int sid : p.order) {
        const tev::Stage& st = p.stages[sid];
        Vec4 out(0, 0, 0, 0);
        if (st.colorSet) {
            Vec4 A = fetch(st, st.c[0], false), B = fetch(st, st.c[1], false), C = fetch(st, st.c[2], false), D = fetch(st, st.c[3], false);
            for (int k = 0; k < 3; ++k) out[k] = comb(A[k], B[k], C[k], D[k], A[0], B[0], st.cop, st.cbias, st.cscale, st.cclamp, true);
        }
        if (st.alphaSet) {
            float A = fetch(st, st.a[0], true).w, B = fetch(st, st.a[1], true).w, C = fetch(st, st.a[2], true).w, D = fetch(st, st.a[3], true).w;
            out.w = comb(A, B, C, D, A, B, st.aop, st.abias, st.ascale, st.aclamp, false);
        }
        node[sid] = out;
    }
    return node[p.root];
}

// ========================================================================
// Texture optimisation for Brawl: power-of-two size within the limit, the smallest
// GX format that keeps the image (grey -> I4 / I8 / IA8, colour with no or 1-bit
// alpha -> CMPR, colour with soft alpha -> RGB5A3), and a full mip chain.
struct TexOptimized { Bytes data; int format = 0, width = 0, height = 0, levels = 1; };

static int pow2Near(int v, int maxSize) {
    int p = 1;
    while (p * 2 <= v) p *= 2;
    if (p < v && v - p > p * 2 - v) p *= 2;  // nearer power of two
    return std::clamp(p, 4, std::max(4, maxSize));
}

static int bitsPerPixel(int f) {
    switch (f) {
        case gx::I4: case gx::C4: case gx::CMPR: return 4;
        case gx::I8: case gx::IA4: case gx::C8: return 8;
        case gx::RGBA8: return 32;
        default: return 16;
    }
}

// Size, format and mip count the optimiser picks, without encoding.
TexOptimized planTexture(const std::vector<uint8_t>& rgba, int w, int h, int gameLevels, const BrresOptions& opt, std::vector<uint8_t>* resized) {
    TexOptimized r;
    int maxSize = std::max(8, opt.maxTextureSize);
    r.width = pow2Near(w, maxSize);
    r.height = pow2Near(h, maxSize);
    std::vector<uint8_t> img = (r.width == w && r.height == h) ? rgba : gx::resize(rgba, w, h, r.width, r.height);
    bool grey = true, opaque = true, binaryAlpha = true, i4Exact = true, alphaIsI = true;
    for (size_t i = 0; i + 3 < img.size(); i += 4) {
        int R = img[i], G = img[i + 1], B = img[i + 2], A = img[i + 3];
        if (std::abs(R - G) > 2 || std::abs(G - B) > 2 || std::abs(R - B) > 2) grey = false;
        if (A != 255) opaque = false;
        if (A != 0 && A != 255) binaryAlpha = false;
        if (R % 17) i4Exact = false;  // I4 holds 16 grey levels: 0, 17, 34, ... 255
        if (std::abs(A - R) > 2) alphaIsI = false;  // I4 / I8 give alpha = intensity
    }
    bool fitsI4 = i4Exact;
    if (grey && (opaque || alphaIsI)) r.format = fitsI4 ? gx::I4 : gx::I8;
    else if (grey) r.format = gx::IA8;
    else if (opaque || binaryAlpha) r.format = gx::CMPR;
    else r.format = gx::RGB5A3;
    if (opt.textureFormat >= 0) r.format = opt.textureFormat;  // forced
    // mip levels: the requested count (0 = full chain down to 8 px, -1 = as in the game)
    int want = opt.textureMips < 0 ? gameLevels : opt.textureMips;
    int maxLevels = 1;
    for (int a = r.width, b = r.height; std::min(a, b) > 8; a /= 2, b /= 2) ++maxLevels;
    r.levels = want == 0 ? maxLevels : std::clamp(want, 1, maxLevels);
    if (resized) *resized = std::move(img);
    return r;
}

TexOptimized optimizeTexture(const std::vector<uint8_t>& rgba, int w, int h, int gameLevels, const BrresOptions& opt) {
    std::vector<uint8_t> img;
    TexOptimized r = planTexture(rgba, w, h, gameLevels, opt, &img);
    int cw = r.width, ch = r.height;
    for (int l = 0; l < r.levels; ++l) {
        Bytes lv = gx::encode(r.format, img, cw, ch);
        r.data.insert(r.data.end(), lv.begin(), lv.end());
        if (l + 1 < r.levels) {
            img = gx::halfSize(img, cw, ch);
            cw = std::max(1, cw / 2); ch = std::max(1, ch / 2);
        }
    }
    return r;
}

// ========================================================================
// One subfile (MDL0, TEX0, CHR0, ...) cut out of a finished BRRES, with its
// name strings still unresolved, so several exports can be put in one file.
struct SubFile {
    std::string folder, name;
    Bytes data;                         // +0x0C (offset to the BRRES header) is set when written
    std::vector<StrFix> fx;             // positions relative to the subfile start
};
struct Parts {
    std::string modelName;
    std::vector<SubFile> files;
    std::map<std::string, std::vector<int>> texImages;  // TEX0 name -> model images it holds
};

BrresReport exportBrresImpl(const Model& m, const Bytes& src, const std::string& path, const BrresOptions& opt, Parts* parts);

}  // namespace

BrresReport exportBrres(const Model& m, const Bytes& src, const std::string& path, const BrresOptions& opt) {
    return exportBrresImpl(m, src, path, opt, nullptr);
}

namespace {

BrresReport exportBrresImpl(const Model& m, const Bytes& src, const std::string& path, const BrresOptions& opt, Parts* parts) {
    BrresReport rep;
    std::string modelName = sanitize(opt.modelName.empty() ? m.name : opt.modelName, "model");
    // optional name prefixes (bones: MDL0, CHR0, VIS0; materials: MDL0, shaders, SRT0, PAT0, CLR0)
    std::string bonePrefix = opt.bonePrefix.empty() ? "" : sanitize(opt.bonePrefix, "");
    std::string matPrefix = opt.materialPrefix.empty() ? "" : sanitize(opt.materialPrefix, "");
    // optional MDL0 array name prefixes (vertex, normal and colour sets; SHP0 uses the vertex names)
    auto pre = [&](const std::string& p) { return p.empty() ? std::string() : sanitize(p, ""); };
    std::string vtxPrefix = pre(opt.vertexPrefix), nrmPrefix = pre(opt.normalPrefix), clrPrefix = pre(opt.colorPrefix);

    // ---------------------------------------------------------- skeleton
    Pose rest;
    if (opt.tPose) tPose(m, rest);
    else restPose(m, rest);
    size_t nb = m.bones.size();
    std::vector<std::string> boneNames(nb);
    {
        std::set<std::string> used;
        for (size_t i = 0; i < nb; ++i) boneNames[i] = uniqueName(used, bonePrefix + sanitize(m.bones[i].name, "bone" + std::to_string(i)));
    }
    bool noBones = nb == 0;

    if (noBones) { nb = 1; boneNames = {bonePrefix + "TopN"}; }

    // ---------------------------------------------------------- textures
    struct OutTex {
        std::string name;
        int image;
        bool palette;
        // optimised (re-encoded) texture; empty data: the game's own data is written
        Bytes data;
        int format = 0, width = 0, height = 0, levels = 1;
    };
    std::vector<OutTex> texs;
    std::map<int, int> imageTex;
    {
        std::set<std::string> used;
        // Identical images (same format, size, pixel data incl. mip levels and
        // palette) become one TEX0/PLT0; every material and PAT0 key that used a
        // duplicate points at the first copy.
        std::map<std::string, int> byContent;
        for (size_t i = 0; i < m.images.size(); ++i) {
            const Image& im = m.images[i];
            if (!gx::isKnownFormat(im.format) || !inRange(src, im.dataOffset, gx::imageSize(im.format, im.width, im.height))) continue;
            bool pal = gx::isPaletted(im.format) && im.palOffset != 0;
            size_t len = 0;
            int w = im.width, h = im.height;
            for (int l = 0; l < std::max(1, im.mipLevels); ++l) {
                size_t sz = gx::imageSize(im.format, w, h);
                if (l > 0 && (len + sz > im.dataCapacity || !inRange(src, im.dataOffset, len + sz))) break;
                len += sz;
                w = std::max(1, w / 2); h = std::max(1, h / 2);
            }
            std::string key = std::to_string(im.format) + "/" + std::to_string(im.width) + "x" + std::to_string(im.height) + "/" +
                              std::to_string(len) + "|";
            key.append(reinterpret_cast<const char*>(src.data() + im.dataOffset), len);
            if (pal) {
                key += "|" + std::to_string(im.palFormat) + "|";
                size_t pb = size_t(im.palCount) * 2;
                if (inRange(src, im.palOffset, pb)) key.append(reinterpret_cast<const char*>(src.data() + im.palOffset), pb);
            }
            auto it = byContent.find(key);
            if (opt.mergeDuplicateTextures && it != byContent.end()) { imageTex[int(i)] = it->second; ++rep.duplicateTextures; continue; }
            byContent[key] = int(texs.size());
            imageTex[int(i)] = int(texs.size());
            texs.push_back({uniqueName(used, sanitize(im.name, "tex")), int(i), pal});
        }
    }
    if (opt.optimizeTextures)
        for (OutTex& t : texs) {
            const Image& im = m.images[size_t(t.image)];
            if (im.rgba.empty()) continue;
            // Already as small as the optimiser would make it (same size and mips, no more
            // bits per pixel than its choice, e.g. CMPR or C4): keep the game's data, so
            // nothing is lost to a second lossy encode.
            TexOptimized plan = planTexture(im.rgba, im.width, im.height, std::max(1, im.mipLevels), opt, nullptr);
            if (opt.textureFormat < 0 && plan.width == im.width && plan.height == im.height && plan.levels == std::max(1, im.mipLevels) &&
                bitsPerPixel(im.format) <= bitsPerPixel(plan.format)) {
                ++rep.texturesKept;
                continue;
            }
            TexOptimized o = optimizeTexture(im.rgba, im.width, im.height, std::max(1, im.mipLevels), opt);
            t.data = std::move(o.data);
            t.format = o.format; t.width = o.width; t.height = o.height; t.levels = o.levels;
            t.palette = false;
            size_t before = 0;
            {
                int w = im.width, h = im.height;
                for (int l = 0; l < std::max(1, im.mipLevels); ++l) { before += gx::imageSize(im.format, w, h); w = std::max(1, w / 2); h = std::max(1, h / 2); }
                if (gx::isPaletted(im.format)) before += size_t(im.palCount) * 2;
            }
            rep.textureBytesBefore += before;
            rep.textureBytesAfter += t.data.size();
            ++rep.optimizedTextures;
        }

    // ---------------------------------------------------------- materials
    std::vector<OutMaterial> mats;
    std::map<int, int> matIndex;  // model material -> out material
    {
        std::set<std::string> used;
        for (size_t i = 0; i < m.materials.size(); ++i) {
            OutMaterial om;
            om.src = int(i);
            om.name = uniqueName(used, matPrefix + sanitize(m.materials[i].name, "mat" + std::to_string(i)));
            om.prog = tev::build(m, &m.materials[i]);
            // Plain materials: only the base texture (the first UV-mapped layer,
            // or the first layer when every layer is a reflection map).
            int baseLayer = -1;
            if (!opt.gameShaders) {
                for (const tev::TexGen& g : om.prog.texgens)
                    if (imageTex.count(m.materials[i].layers[g.layer].image) && g.kind != tev::CoordKind::Reflection &&
                        g.kind != tev::CoordKind::Highlight) { baseLayer = g.layer; break; }
                if (baseLayer < 0)
                    for (const tev::TexGen& g : om.prog.texgens)
                        if (imageTex.count(m.materials[i].layers[g.layer].image)) { baseLayer = g.layer; break; }
            }
            for (const tev::TexGen& g : om.prog.texgens) {
                const TexLayer& L = m.materials[i].layers[g.layer];
                if (!imageTex.count(L.image)) continue;
                if (!opt.gameShaders && g.layer != baseLayer) {
                    // keep the layer's UV array, as the game-shader export has it
                    bool env = g.kind == tev::CoordKind::Reflection || g.kind == tev::CoordKind::Highlight;
                    if (!env && om.uvOnlyLayers.size() < 7) om.uvOnlyLayers.push_back(g.layer);
                    continue;
                }
                om.layerToRef[g.layer] = int(om.layers.size());
                om.layers.push_back({g.layer, L.image, g.kind == tev::CoordKind::Reflection || g.kind == tev::CoordKind::Highlight, -1});
                if (om.layers.size() >= 8) break;
            }
            matIndex[int(i)] = int(mats.size());
            mats.push_back(std::move(om));
        }
        OutMaterial def;
        def.name = uniqueName(used, matPrefix + "default_mat");
        def.prog = tev::buildDefault();
        mats.push_back(std::move(def));
    }
    int defaultMat = int(mats.size()) - 1;

    // texture layers with UV animation (their coordinates must keep the game's values)
    std::set<std::pair<int, int>> animatedLayers;
    for (const Animation& A : m.anims)
        for (auto& t : A.texs)
            for (auto& [ch, c] : t.curves)
                if (ch >= TC_TRAU && ch <= TC_ROTZ && !c.keys.empty()) animatedLayers.insert({t.material, t.layer});

    // ---------------------------------------------------------- objects
    std::vector<Influence> influences;
    std::map<std::vector<std::pair<int, int>>, int> inflIndex;  // quantised weights -> influence
    std::vector<OutObject> objs;
    std::vector<bool> boneHasGeometry(nb, false), boneWeighted(nb, false);
    {
        // meshes whose envelope matrix (owner joint relative to its skeleton) changes in an animation
        std::set<int> movingPre;
        if (opt.animations) {
            std::vector<int> withPre;
            for (size_t mi = 0; mi < m.meshes.size(); ++mi) if (m.meshes[mi].preBone >= 0) withPre.push_back(int(mi));
            if (!withPre.empty()) {
                std::vector<Mat4> base;
                for (int mi : withPre) base.push_back(meshPreMatrix(m, m.meshes[mi], rest));
                Pose ap;
                for (const Animation& A : m.anims)
                    for (float f = 0; f < A.frameCount; f += 4) {
                        evaluatePose(m, &A, f, ap);
                        for (size_t k = 0; k < withPre.size(); ++k) {
                            if (movingPre.count(withPre[k])) continue;
                            Mat4 q = meshPreMatrix(m, m.meshes[withPre[k]], ap);
                            for (int e = 0; e < 16; ++e)
                                if (std::fabs(q.m[e] - base[k].m[e]) > 1e-3f) { movingPre.insert(withPre[k]); break; }
                        }
                    }
            }
        }
        std::set<std::string> used;
        for (size_t mi = 0; mi < m.meshes.size(); ++mi) {
            const Mesh& me = m.meshes[mi];
            if (me.indices.empty()) continue;
            if (opt.skipHidden && me.ownerBone >= 0 && m.bones[me.ownerBone].hidden) continue;
            OutObject o;
            o.srcMesh = int(mi);
            o.name = "polygon" + std::to_string(objs.size());  // BrawlCrate / Nintendo naming
            o.material = me.material >= 0 ? matIndex[me.material] : defaultMat;
            o.hasColor = me.hasColor;
            o.visBone = me.ownerBone >= 0 ? me.ownerBone : 0;
            // envelope meshes enter the skeleton's space through this matrix (sysdolphin);
            // NW4R has no such per-mesh matrix, so it is baked at the exported pose
            Mat4 pre = me.preBone >= 0 ? meshPreMatrix(m, me, rest) : Mat4();
            if (me.preBone >= 0 && movingPre.count(int(mi)))
                rep.warnings.push_back("mesh " + me.name + ": its owner joint moves during animations (NW4R has no per-mesh matrix); baked at the exported pose");
            std::vector<Mat4> mv(me.verts.size());  // source vertex -> exported array space
            for (size_t vi = 0; vi < me.verts.size(); ++vi) {
                const Vertex& v = me.verts[vi];
                OutVertex ov;
                ov.color = v.color;
                Mat4 M = pre;
                if (noBones) ov.node = 0;
                else if (v.nInf <= 1 || v.rigid) {
                    int b = v.nInf >= 1 ? v.bone[0] : std::max(0, me.ownerBone);
                    b = std::clamp(b, 0, int(nb) - 1);
                    if (v.nInf == 0) M = rest.world[b].inverse() * pre;                    // unskinned: model space
                    else if (!v.rigid) M = rest.world[b].inverse() * rest.skin[b] * pre;   // bind space -> bone local
                    ov.node = b;
                    boneHasGeometry[b] = true;
                } else {
                    std::vector<std::pair<int, int>> key;
                    Influence inf;
                    float tw = 0;
                    for (int k = 0; k < v.nInf; ++k) if (v.weight[k] > 1e-4f) tw += v.weight[k];
                    for (int k = 0; k < v.nInf; ++k) {
                        if (v.weight[k] <= 1e-4f) continue;
                        int b = std::clamp(v.bone[k], 0, int(nb) - 1);
                        float w = v.weight[k] / (tw > 0 ? tw : 1);
                        key.push_back({b, int(std::lround(w * 10000))});
                        inf.w.push_back({b, w});
                    }
                    std::sort(key.begin(), key.end());
                    if (key.size() == 1) {  // degenerate: behaves like a single bone
                        int b = key[0].first;
                        Mat4 S = Mat4::zero();  // the model's skinning matrix for this vertex
                        for (int k = 0; k < v.nInf; ++k)
                            if (size_t(v.bone[k]) < nb) S = S + rest.skin[v.bone[k]] * v.weight[k];
                        M = rest.world[b].inverse() * S * pre;
                        ov.node = b;
                        boneHasGeometry[b] = true;
                    } else {
                        auto it = inflIndex.find(key);
                        int idx;
                        if (it == inflIndex.end()) { idx = int(influences.size()); influences.push_back(inf); inflIndex[key] = idx; }
                        else idx = it->second;
                        for (auto& [b, w] : inf.w) boneWeighted[b] = true;
                        // NW4R skins with world * stored inverse bind matrix. With a T-posed
                        // MDL0 the stored binds are the T-pose itself, so the vertex is its
                        // skinned T-pose position; otherwise the game's bind space is kept.
                        if (opt.tPose) {
                            Mat4 S = Mat4::zero();
                            for (int k = 0; k < v.nInf; ++k)
                                if (size_t(v.bone[k]) < nb) S = S + rest.skin[v.bone[k]] * v.weight[k];
                            M = S * pre;
                        }
                        ov.node = int(nb) + idx;
                    }
                }
                ov.pos = M.point(v.pos);
                ov.nrm = normalize(M.dir(v.nrm));
                mv[vi] = M;
                o.v.push_back(ov);
            }
            if (opt.shp0)
                for (const MorphTarget& mt : me.morphs) {
                    if (mt.pos.size() != me.verts.size()) continue;
                    std::vector<Vec3> P(mt.pos.size()), N(mt.pos.size());
                    for (size_t vi = 0; vi < P.size(); ++vi) {
                        P[vi] = mv[vi].point(mt.pos[vi]);
                        N[vi] = normalize(mv[vi].dir(vi < mt.nrm.size() ? mt.nrm[vi] : me.verts[vi].nrm));
                    }
                    o.morphPos.push_back(std::move(P));
                    o.morphNrm.push_back(std::move(N));
                }
            o.tri = me.indices;
            // single bind?
            int first = o.v.empty() ? 0 : o.v[0].node;
            bool single = true;
            for (auto& v : o.v) if (v.node != first) { single = false; break; }
            if (single && first < int(nb)) o.singleNode = first;
            // UV sets baked per texture layer
            OutMaterial& om = mats[o.material];
            const Material* sm = om.src >= 0 ? &m.materials[om.src] : nullptr;
            for (size_t r = 0; r < om.layers.size(); ++r) {
                if (om.layers[r].env) {
                    o.uvSets.push_back({});  // placeholder (no coordinates needed)
                    o.uvWrap.push_back({-1, -1});
                    if (o.singleNode < 0) { o.texMtx = true; o.envGens.push_back(int(r)); }
                    continue;
                }
                const TexLayer& L = sm->layers[om.layers[r].srcLayer];
                tev::TexGen g;
                g.layer = om.layers[r].srcLayer;
                Mat4 tm = tev::texGenMatrix(om.prog, g, *sm, nullptr, Vec3(0, 0, 1));
                std::vector<Vec2> uv(me.verts.size());
                int set = std::clamp(L.uvSet, 0, 3);
                for (size_t vi = 0; vi < me.verts.size(); ++vi) {
                    Vec2 s = me.verts[vi].uv[set];
                    uv[vi] = {tm.at(0, 0) * s.x + tm.at(0, 1) * s.y + tm.at(0, 2) + tm.at(0, 3),
                              tm.at(1, 0) * s.x + tm.at(1, 1) * s.y + tm.at(1, 2) + tm.at(1, 3)};
                }
                o.uvSets.push_back(uv);
                bool anim = animatedLayers.count({om.src, om.layers[r].srcLayer}) > 0;
                o.uvWrap.push_back({anim ? -1 : L.wrapS, anim ? -1 : L.wrapT});
            }
            // Plain materials: the UV arrays of the game's other texture layers, after the
            // base texture's (same coordinates as with the game shaders, texture matrix applied).
            for (int layer : om.uvOnlyLayers) {
                const TexLayer& L = sm->layers[layer];
                tev::TexGen g;
                g.layer = layer;
                Mat4 tm = tev::texGenMatrix(om.prog, g, *sm, nullptr, Vec3(0, 0, 1));
                std::vector<Vec2> uv(me.verts.size());
                int set = std::clamp(L.uvSet, 0, 3);
                for (size_t vi = 0; vi < me.verts.size(); ++vi) {
                    Vec2 s2 = me.verts[vi].uv[set];
                    uv[vi] = {tm.at(0, 0) * s2.x + tm.at(0, 1) * s2.y + tm.at(0, 2) + tm.at(0, 3),
                              tm.at(1, 0) * s2.x + tm.at(1, 1) * s2.y + tm.at(1, 2) + tm.at(1, 3)};
                }
                o.uvSets.push_back(std::move(uv));
                bool anim = animatedLayers.count({om.src, layer}) > 0;
                o.uvWrap.push_back({anim ? -1 : L.wrapS, anim ? -1 : L.wrapT});
            }
            // The mesh's own UV layers. Arrays the texture references use come first (so
            // every object of a material numbers its texgen sources the same way); then
            // each UV layer of the mesh that is not already one of them, as is, so all of
            // the model's UV layers are in the MDL0 (GX allows 8 per object).
            o.texUvArrays = 0;
            for (auto& set : o.uvSets) o.texUvArrays += !set.empty();
            if (opt.allUvLayers) {
                int nRaw = std::clamp(me.uvCount, 0, 4);
                for (int u = 0; u < nRaw; ++u) {
                    int used = 0;
                    for (auto& set : o.uvSets) used += !set.empty();
                    if (used >= 8) { rep.warnings.push_back("mesh " + me.name + ": more than 8 UV arrays, UV layer " + std::to_string(u) + " left out"); break; }
                    std::vector<Vec2> raw(me.verts.size());
                    for (size_t vi = 0; vi < me.verts.size(); ++vi) raw[vi] = me.verts[vi].uv[u];
                    bool have = false;
                    for (auto& set : o.uvSets) {
                        if (set.size() != raw.size()) continue;
                        bool same = true;
                        for (size_t vi = 0; vi < raw.size() && same; ++vi) same = set[vi].x == raw[vi].x && set[vi].y == raw[vi].y;
                        if (same) { have = true; break; }
                    }
                    if (have) continue;
                    o.uvSets.push_back(std::move(raw));
                    o.uvWrap.push_back({-1, -1});
                    ++rep.extraUvLayers;
                }
            }
            // Fold UVs into 0..1. Repeat and mirror wrapping only need the coordinates
            // modulo one period (repeat) or two (mirror), so a triangle lying inside one
            // period [k, k+1] can be moved to [0, 1] exactly: shifted by k, and also
            // reflected when k is odd under mirroring. Then the texture shows the same with
            // any wrap mode, so materials edited or rebuilt in BrawlBox / BrawlCrate (which
            // often reset wrapping to repeat or clamp) still map correctly. Corners shared
            // by triangles in different periods are split. Layers with texture SRT animation
            // and triangles across a period boundary are left as they are.
            if (opt.foldUvs) {
                size_t nArr = o.uvSets.size();
                auto foldOf = [](float lo, float hi) -> int {  // period index, or INT_MIN if across a boundary
                    float k = std::floor(lo + 1e-5f);
                    if (hi > k + 1 + 1e-5f) return INT_MIN;
                    return int(k);
                };
                std::map<std::pair<uint32_t, std::vector<int>>, uint32_t> remapV;
                std::vector<OutVertex> nv;
                std::vector<std::vector<Vec2>> nuv(nArr);
                std::vector<std::vector<Vec3>> nmp(o.morphPos.size()), nmn(o.morphNrm.size());
                std::vector<uint32_t> ntri;
                bool changed = false;
                for (size_t t = 0; t + 2 < o.tri.size(); t += 3) {
                    std::vector<int> key(nArr * 2, 0);
                    for (size_t a = 0; a < nArr; ++a) {
                        if (o.uvSets[a].empty()) continue;
                        for (int ax = 0; ax < 2; ++ax) {
                            int w = o.uvWrap[a][size_t(ax)];
                            if (w != 1 && w != 2) continue;
                            float lo = 1e30f, hi = -1e30f;
                            for (int k = 0; k < 3; ++k) {
                                const Vec2& q = o.uvSets[a][o.tri[t + size_t(k)]];
                                float x = ax ? q.y : q.x;
                                lo = std::min(lo, x); hi = std::max(hi, x);
                            }
                            int k = foldOf(lo, hi);
                            if (k == INT_MIN || k == 0) continue;
                            key[a * 2 + size_t(ax)] = (w == 2 && (k & 1)) ? k * 2 + 1 : k * 2;  // low bit: reflect
                            ++rep.foldedUvs;
                        }
                    }
                    for (int k = 0; k < 3; ++k) {
                        uint32_t vi = o.tri[t + size_t(k)];
                        auto it = remapV.find({vi, key});
                        if (it == remapV.end()) {
                            uint32_t ni = uint32_t(nv.size());
                            it = remapV.emplace(std::make_pair(vi, key), ni).first;
                            nv.push_back(o.v[vi]);
                            for (size_t a = 0; a < nArr; ++a) {
                                if (o.uvSets[a].empty()) continue;
                                Vec2 q = o.uvSets[a][vi];
                                for (int ax = 0; ax < 2; ++ax) {
                                    int code = key[a * 2 + size_t(ax)];
                                    if (!code) continue;
                                    int kk = code >> 1;  // arithmetic shift keeps the sign
                                    bool refl = code & 1;
                                    float& x = ax ? q.y : q.x;
                                    x = refl ? float(kk + 1) - x : x - float(kk);
                                    changed = true;
                                }
                                nuv[a].push_back(q);
                            }
                            for (size_t mt = 0; mt < nmp.size(); ++mt) nmp[mt].push_back(o.morphPos[mt][vi]);
                            for (size_t mt = 0; mt < nmn.size(); ++mt) nmn[mt].push_back(o.morphNrm[mt][vi]);
                        }
                        ntri.push_back(it->second);
                    }
                }
                if (changed) {
                    o.v = std::move(nv);
                    for (size_t a = 0; a < nArr; ++a) if (!o.uvSets[a].empty()) o.uvSets[a] = std::move(nuv[a]);
                    o.morphPos = std::move(nmp);
                    o.morphNrm = std::move(nmn);
                    o.tri = std::move(ntri);
                }
            }
            if (sm) {
                // material-level cull taken from the first mesh using it
                if (om.cull == 2 && me.cull != 1) om.cull = me.cull == 0 ? 0 : me.cull == 2 ? 1 : me.cull == 3 ? 3 : 2;
            }
            if (opt.triStrip) {
                // Identical vertices (position, normal, colour, UVs, morph targets and
                // bone all equal) are merged so strips can run across them; the arrays
                // keep one copy of each.
                std::map<std::vector<uint32_t>, uint32_t> seen;
                auto bitsOf = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; };
                std::vector<uint32_t> remap(o.v.size());
                std::vector<size_t> keep;
                for (size_t vi = 0; vi < o.v.size(); ++vi) {
                    const OutVertex& v = o.v[vi];
                    std::vector<uint32_t> k = {uint32_t(v.node)};
                    for (int c = 0; c < 3; ++c) { k.push_back(bitsOf(v.pos[c])); k.push_back(bitsOf(v.nrm[c])); }
                    if (o.hasColor) for (int c = 0; c < 4; ++c) k.push_back(bitsOf(v.color[c]));
                    for (auto& set : o.uvSets) if (!set.empty()) { k.push_back(bitsOf(set[vi].x)); k.push_back(bitsOf(set[vi].y)); }
                    for (size_t t = 0; t < o.morphPos.size(); ++t)
                        for (int c = 0; c < 3; ++c) { k.push_back(bitsOf(o.morphPos[t][vi][c])); k.push_back(bitsOf(o.morphNrm[t][vi][c])); }
                    auto [it, fresh] = seen.emplace(k, uint32_t(keep.size()));
                    if (fresh) keep.push_back(vi);
                    remap[vi] = it->second;
                }
                if (keep.size() < o.v.size()) {
                    rep.weldedVertices += int(o.v.size() - keep.size());
                    auto pick = [&](auto& vec) { std::remove_reference_t<decltype(vec)> n; for (size_t vi : keep) n.push_back(vec[vi]); vec = std::move(n); };
                    pick(o.v);
                    for (auto& set : o.uvSets) if (!set.empty()) pick(set);
                    for (auto& mp : o.morphPos) pick(mp);
                    for (auto& mn : o.morphNrm) pick(mn);
                    for (auto& t : o.tri) t = remap[t];
                }
                // Triangles that can never cover a pixel: a repeated vertex, or zero area
                // with all three corners on the same matrix node and no morph targets
                // (they move rigidly together, so the area stays zero in every pose).
                std::vector<uint32_t> kept;
                for (size_t t = 0; t + 2 < o.tri.size(); t += 3) {
                    uint32_t a = o.tri[t], b2 = o.tri[t + 1], c = o.tri[t + 2];
                    bool degenerate = a == b2 || b2 == c || a == c;
                    auto together = [&](uint32_t u, uint32_t w) {  // same node and place, no morphs: never separate
                        return o.morphPos.empty() && o.v[u].node == o.v[w].node && o.v[u].pos.x == o.v[w].pos.x &&
                               o.v[u].pos.y == o.v[w].pos.y && o.v[u].pos.z == o.v[w].pos.z;
                    };
                    degenerate = degenerate || together(a, b2) || together(b2, c) || together(a, c);
                    if (!degenerate && o.morphPos.empty() && o.v[a].node == o.v[b2].node && o.v[b2].node == o.v[c].node) {
                        Vec3 n = cross(o.v[b2].pos - o.v[a].pos, o.v[c].pos - o.v[a].pos);
                        float scale = std::max({length(o.v[b2].pos - o.v[a].pos), length(o.v[c].pos - o.v[a].pos), 1e-6f});
                        degenerate = length(n) <= 1e-7f * scale * scale;
                    }
                    if (degenerate) { ++rep.degenerateRemoved; continue; }
                    kept.insert(kept.end(), {a, b2, c});
                }
                o.tri = std::move(kept);
            }
            if (o.tri.empty()) continue;
            objs.push_back(std::move(o));
        }
    }
    int numNodes = int(nb + influences.size());
    {  // the fallback material is only written when a mesh has no material
        bool used = false;
        for (auto& o : objs) used |= o.material == defaultMat;
        if (!used) mats.pop_back();
    }

    // XLU classification (same rules as the renderer's pixel engine)
    for (OutMaterial& om : mats) {
        if (om.src < 0) continue;
        const Material& mt = m.materials[om.src];
        if (mt.sdr.valid) { om.xlu = mt.xlu; continue; }
        om.xlu = mt.hasPE ? (mt.blendMode == 1 || mt.blendMode == 3) : (mt.renderFlags & (1u << 30)) != 0;
    }
    for (auto& o : objs) o.xlu = mats[o.material].xlu;

    // compile shaders
    std::vector<HwShader> shaders;
    for (OutMaterial& om : mats) {
        HwShader hs;
        if (opt.gameShaders) hs = compileTev(om.prog, om.src >= 0 ? &m.materials[om.src] : nullptr, om.layerToRef);
        else hs.ok = false;  // plain material: one stage, texture x lighting colour
        if (!hs.ok || hs.stages.empty()) {
            if (opt.gameShaders)
                rep.warnings.push_back("material " + om.name + ": " + (hs.error.empty() ? "empty shader" : hs.error) + ", using a simple shader");
            // fallback: tex0 * COLOR0
            hs = HwShader();
            HwStage h;
            h.chan = 0;
            if (!om.layers.empty()) { h.texmap = 0; h.texcoord = 0; h.texEnable = true;
                h.colorEnv = 15 | 8 << 4 | 10 << 8 | 15 << 12 | 1 << 19;
                h.alphaEnv = 7 << 4 | 4 << 7 | 5 << 10 | 7 << 13 | 1 << 19; }
            else { h.colorEnv = 10 | 15 << 4 | 15 << 8 | 15 << 12 | 1 << 19; h.alphaEnv = 5 << 4 | 7 << 7 | 7 << 10 | 7 << 13 | 1 << 19; }
            hs.stages.push_back(h);
        }
        // Brighter lighting: Brawl's stage lights (and BrawlBox / BrawlCrate's preview
        // light) are much dimmer than the light the game models were made for, so the
        // lit colour comes out dark. The stage that multiplies by the lighting colour
        // (a = 0, d = 0, RASC as b or c) gets a TEV scale of x2 or x4; additive terms
        // (specular, emission) and alpha are left alone.
        bool litRas = om.prog.ras0 == tev::RasMode::Lit || om.prog.ras0 == tev::RasMode::VertexLit;
        int scaleCode = opt.lightScale >= 4 ? 2 : opt.lightScale >= 2 ? 1 : 0;
        if (litRas && scaleCode)
            for (HwStage& h : hs.stages) {
                if (h.chan != 0) continue;
                uint32_t e = h.colorEnv;
                uint32_t d = e & 15, c = (e >> 4) & 15, bb = (e >> 8) & 15, a = (e >> 12) & 15;
                uint32_t bias = (e >> 16) & 3, scale = (e >> 20) & 3;
                if (a == 15 && d == 15 && (bb == 10 || c == 10) && bias == 0 && scale == 0) {
                    h.colorEnv = (e & ~(3u << 20)) | uint32_t(scaleCode) << 20;
                    ++rep.brightenedStages;
                }
            }
        rep.maxStages = std::max(rep.maxStages, int(hs.stages.size()));
        shaders.push_back(hs);
    }

    // ---- debug TEV test vectors
    if (!opt.tevTestPath.empty()) {
        std::string js = "[";
        uint32_t seed = 12345;
        auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1 << 24); };
        for (size_t mi = 0; mi < mats.size(); ++mi) {
            const OutMaterial& om = mats[mi];
            if (mi) js += ",";
            js += "{\"name\":\"" + om.name + "\",\"cases\":[";
            for (int t = 0; t < 24; ++t) {
                EvalIn ei;
                std::string texs_ = "[";
                for (size_t r = 0; r < om.layers.size(); ++r) {
                    Vec4 v(rnd(), rnd(), rnd(), rnd());
                    ei.tex[om.layers[r].srcLayer] = v;
                    texs_ += (r ? "," : "") + ("[" + std::to_string(v.x) + "," + std::to_string(v.y) + "," + std::to_string(v.z) + "," + std::to_string(v.w) + "]");
                }
                texs_ += "]";
                ei.ras0 = Vec4(rnd(), rnd(), rnd(), rnd());
                ei.ras1 = Vec4(rnd(), rnd(), rnd(), rnd());
                Vec4 o = evalProgram(om.prog, om.src >= 0 ? &m.materials[om.src] : nullptr, ei);
                auto v4 = [](Vec4 v) { return "[" + std::to_string(v.x) + "," + std::to_string(v.y) + "," + std::to_string(v.z) + "," + std::to_string(v.w) + "]"; };
                js += std::string(t ? "," : "") + "{\"tex\":" + texs_ + ",\"ras0\":" + v4(ei.ras0) + ",\"ras1\":" + v4(ei.ras1) + ",\"out\":" + v4(o) + "}";
            }
            js += "]}";
        }
        js += "]";
        writeFile(opt.tevTestPath, Bytes(js.begin(), js.end()));
    }

    // ---- sample texture SRT, colour, visibility and shape animation data
    struct SrtTrack { int mat, ref; std::array<std::vector<float>, 5> v; };  // scale x/y, rotation, translation x/y
    struct ClrTrack { int mat, target; uint32_t mask; std::vector<uint32_t> col; bool constant; };
    struct VisTrack { int bone; std::vector<bool> on; };
    struct ShpTrack { int obj; std::vector<std::vector<float>> w; };  // weight per target, per frame
    struct AnimExtra { int anim = -1, frames = 0; std::vector<SrtTrack> srt; std::vector<ClrTrack> clr; std::vector<VisTrack> vis; std::vector<ShpTrack> shp; };
    std::vector<AnimExtra> extras;
    if (opt.animations && (opt.srt0 || opt.clr0 || opt.vis0 || opt.shp0)) {
        // 2x3 affine helpers for texture matrices acting on (s, t, 1)
        using Aff = std::array<float, 6>;
        auto aff = [](const Mat4& M) {
            return Aff{M.at(0, 0), M.at(0, 1), M.at(0, 2) + M.at(0, 3), M.at(1, 0), M.at(1, 1), M.at(1, 2) + M.at(1, 3)};
        };
        auto affInv = [](const Aff& a) {
            float d = a[0] * a[4] - a[1] * a[3];
            if (std::fabs(d) < 1e-12f) return Aff{1, 0, 0, 0, 1, 0};
            float i = 1 / d;
            return Aff{a[4] * i, -a[1] * i, (a[1] * a[5] - a[4] * a[2]) * i, -a[3] * i, a[0] * i, (a[3] * a[2] - a[0] * a[5]) * i};
        };
        auto affMul = [](const Aff& a, const Aff& c) {
            return Aff{a[0] * c[0] + a[1] * c[3], a[0] * c[1] + a[1] * c[4], a[0] * c[2] + a[1] * c[5] + a[2],
                       a[3] * c[0] + a[4] * c[3], a[3] * c[1] + a[4] * c[4], a[3] * c[2] + a[4] * c[5] + a[5]};
        };
        // inverse of NW4R's Maya texture matrix (BrawlLib Matrix34.MayaMtxSRT)
        auto mayaSrt = [](const Aff& a, float out[5]) {
            float sx = std::hypot(a[0], a[1]);
            float r = std::atan2(a[1], a[0]);
            float c = std::cos(r), sn = std::sin(r);
            float sy = a[4] * c - a[3] * sn;
            out[0] = sx; out[1] = sy; out[2] = r * kRad2Deg;
            out[3] = sx != 0 ? 0.5f - 0.5f * c - 0.5f * sn - a[2] / sx : 0;
            out[4] = sy != 0 ? (a[5] - 1) / sy + 0.5f + 0.5f * c - 0.5f * sn : 0;
        };
        auto byte = [](float v) { return uint32_t(std::clamp(int(std::lround(v * 255.f)), 0, 255)); };
        auto pack = [&](const float* c) { return byte(c[0]) << 24 | byte(c[1]) << 16 | byte(c[2]) << 8 | byte(c[3]); };
        // register image a material's constants produce: [0] ambient 0, [1..3] C0..C2, [4..7] K0..K3
        auto regImage = [&](size_t mo, const MaterialState* st, float R[8][4]) {
            const OutMaterial& om = mats[mo];
            const HwShader& hs = shaders[mo];
            const Material& mt = m.materials[om.src];
            Vec4 amb = st ? st->ambient : mt.ambient;
            R[0][0] = amb.x; R[0][1] = amb.y; R[0][2] = amb.z; R[0][3] = 1;
            for (int i = 0; i < 3; ++i) for (int k = 0; k < 4; ++k) R[1 + i][k] = hs.cregs[i][k];
            for (int i = 0; i < 4; ++i) for (int k = 0; k < 4; ++k) R[4 + i][k] = hs.konst[i][k];
            for (size_t ci = 0; ci < om.prog.consts.size() && ci < hs.loc.size(); ++ci) {
                const ConstLoc& L = hs.loc[ci];
                Vec4 v = tev::constValue(om.prog.consts[ci], mt, st);
                if (L.kreg >= 0) {
                    if (L.krgb) { R[4 + L.kreg][0] = v.x; R[4 + L.kreg][1] = v.y; R[4 + L.kreg][2] = v.z; }
                    else R[4 + L.kreg][L.kch] = v.x;
                }
                if (L.creg >= 0) {
                    if (L.cregSplat) for (int k = 0; k < 4; ++k) R[1 + L.creg][k] = v.x;
                    else { R[1 + L.creg][0] = v.x; R[1 + L.creg][1] = v.y; R[1 + L.creg][2] = v.z; R[1 + L.creg][3] = v.w; }
                }
            }
        };
        static const int clrTarget[8] = {2, 4, 5, 6, 7, 8, 9, 10};  // CLR0 targets: Amb0, TevReg0-2, Konst0-3
        Pose p;
        for (size_t ai = 0; ai < m.anims.size(); ++ai) {
            const Animation& A = m.anims[ai];
            bool texAnim = false;
            for (auto& t : A.texs) for (auto& [ch, c] : t.curves) texAnim |= ch != TC_TIMG && !c.keys.empty();
            bool matAnim = !A.mats.empty();
            bool wantSrt = opt.srt0 && texAnim, wantClr = opt.clr0 && opt.gameShaders && (matAnim || texAnim);  // CLR0 drives shader constants
            bool wantVis = opt.vis0 && !A.bones.empty() && !noBones, wantShp = opt.shp0 && !A.morphs.empty();
            if (!wantSrt && !wantClr && !wantVis && !wantShp) continue;
            AnimExtra X;
            X.anim = int(ai);
            X.frames = std::max(1, int(std::ceil(A.frameCount - 0.01f)));
            int F = X.frames;
            // candidate SRT layers (UV-mapped references whose layer has a UV curve)
            struct SrtCand { size_t mo; int ref; tev::TexGen g; Aff inv0; };
            std::vector<SrtCand> srtC;
            if (wantSrt)
                for (size_t mo = 0; mo < mats.size(); ++mo) {
                    const OutMaterial& om = mats[mo];
                    if (om.src < 0) continue;
                    for (size_t r = 0; r < om.layers.size(); ++r) {
                        if (om.layers[r].env) continue;
                        bool has = false;
                        for (auto& t : A.texs)
                            if (t.material == om.src && t.layer == om.layers[r].srcLayer)
                                for (auto& [ch, c] : t.curves) has |= ch >= TC_TRAU && ch <= TC_ROTZ;
                        if (!has) continue;
                        tev::TexGen g; g.layer = om.layers[r].srcLayer;
                        Aff a0 = aff(tev::texGenMatrix(om.prog, g, m.materials[om.src], nullptr, Vec3(0, 0, 1)));
                        srtC.push_back({mo, int(r), g, affInv(a0)});
                    }
                }
            std::vector<SrtTrack> srt(srtC.size());
            for (size_t i = 0; i < srtC.size(); ++i) { srt[i].mat = int(srtC[i].mo); srt[i].ref = srtC[i].ref; for (auto& v : srt[i].v) v.resize(F); }
            // colour: static register images
            std::vector<size_t> clrMats;
            std::vector<std::vector<std::array<uint32_t, 8>>> clrFrames;  // per material, per frame, packed registers
            std::vector<std::array<uint32_t, 8>> clrStatic;
            if (wantClr)
                for (size_t mo = 0; mo < mats.size(); ++mo) {
                    if (mats[mo].src < 0) continue;
                    float R[8][4];
                    regImage(mo, nullptr, R);
                    std::array<uint32_t, 8> st{};
                    for (int i = 0; i < 8; ++i) st[i] = pack(R[i]);
                    clrMats.push_back(mo); clrStatic.push_back(st); clrFrames.emplace_back();
                }
            // visibility bones and rest determinants
            std::vector<int> visBones;
            if (wantVis) { std::set<int> vb; for (auto& o : objs) vb.insert(o.visBone); visBones.assign(vb.begin(), vb.end()); }
            auto det3 = [](const Mat4& M) {
                return M.at(0, 0) * (M.at(1, 1) * M.at(2, 2) - M.at(1, 2) * M.at(2, 1)) - M.at(0, 1) * (M.at(1, 0) * M.at(2, 2) - M.at(1, 2) * M.at(2, 0)) +
                       M.at(0, 2) * (M.at(1, 0) * M.at(2, 1) - M.at(1, 1) * M.at(2, 0));
            };
            std::vector<VisTrack> vis(visBones.size());
            for (size_t i = 0; i < visBones.size(); ++i) { vis[i].bone = visBones[i]; vis[i].on.resize(F); }
            std::vector<ShpTrack> shp;
            if (wantShp)
                for (size_t oi = 0; oi < objs.size(); ++oi) {
                    if (objs[oi].morphPos.empty()) continue;
                    bool tracked = false;
                    for (auto& mt : A.morphs) tracked |= mt.mesh == objs[oi].srcMesh;
                    if (!tracked) continue;
                    ShpTrack t; t.obj = int(oi);
                    t.w.assign(objs[oi].morphPos.size(), std::vector<float>(F, 0.f));
                    shp.push_back(std::move(t));
                }
            for (int f = 0; f < F; ++f) {
                evaluatePose(m, &A, float(f), p);
                for (size_t i = 0; i < srtC.size(); ++i) {
                    const SrtCand& c = srtC[i];
                    const OutMaterial& om = mats[c.mo];
                    Aff a = affMul(aff(tev::texGenMatrix(om.prog, c.g, m.materials[om.src], &p.mats[om.src], Vec3(0, 0, 1))), c.inv0);
                    float v[5];
                    mayaSrt(a, v);
                    if (f > 0) v[2] = nearestAngle(v[2], srt[i].v[2][f - 1]);
                    for (int k = 0; k < 5; ++k) srt[i].v[k][f] = v[k];
                }
                for (size_t i = 0; i < clrMats.size(); ++i) {
                    float R[8][4];
                    regImage(clrMats[i], &p.mats[mats[clrMats[i]].src], R);
                    std::array<uint32_t, 8> fr{};
                    for (int r = 0; r < 8; ++r) fr[r] = pack(R[r]);
                    clrFrames[i].push_back(fr);
                }
                for (auto& vt : vis) {
                    float d0 = std::fabs(det3(rest.world[vt.bone])), d = std::fabs(det3(p.world[vt.bone]));
                    vt.on[f] = d > std::max(1e-12f, 1e-6f * d0);
                }
                for (auto& t : shp) {
                    const Mesh& me = m.meshes[objs[t.obj].srcMesh];
                    float v = me.morphs.size() > 1 ? std::clamp(p.morph[objs[t.obj].srcMesh], 0.f, float(me.morphs.size() - 1)) : 0.f;
                    for (size_t k = 0; k < t.w.size(); ++k) t.w[k][f] = std::max(0.f, 1.f - std::fabs(v - float(k)));
                }
            }
            for (auto& t : srt) {
                bool identity = true;
                for (int f = 0; f < F && identity; ++f)
                    identity = std::fabs(t.v[0][f] - 1) < 1e-5f && std::fabs(t.v[1][f] - 1) < 1e-5f && std::fabs(t.v[2][f]) < 1e-3f &&
                               std::fabs(t.v[3][f]) < 1e-6f && std::fabs(t.v[4][f]) < 1e-6f;
                if (!identity) X.srt.push_back(std::move(t));
            }
            for (size_t i = 0; i < clrMats.size(); ++i)
                for (int r = 0; r < 8; ++r) {
                    uint32_t varyMask = 0;  // channel bytes that differ from the static material at some frame
                    for (auto& fr : clrFrames[i]) varyMask |= fr[r] ^ clrStatic[i][r];
                    if (!varyMask) continue;
                    uint32_t chMask = 0;
                    for (int k = 0; k < 4; ++k) if ((varyMask >> (8 * k)) & 0xFF) chMask |= 0xFFu << (8 * k);
                    ClrTrack t;
                    t.mat = int(clrMats[i]); t.target = clrTarget[r];
                    t.mask = ~chMask;  // kept from the material
                    t.constant = true;
                    for (auto& fr : clrFrames[i]) { t.col.push_back(fr[r] & chMask); t.constant &= (fr[r] & chMask) == t.col[0]; }
                    X.clr.push_back(std::move(t));
                }
            for (auto& vt : vis) {
                bool all = true;
                for (bool o : vt.on) all &= o;
                if (!all) X.vis.push_back(std::move(vt));
            }
            X.shp = std::move(shp);
            if (!X.srt.empty() || !X.clr.empty() || !X.vis.empty() || !X.shp.empty()) extras.push_back(std::move(X));
        }
    }
    bool anySrt = false, anyClr = false, anyVis = false, anyShp = false;
    for (auto& X : extras) { anySrt |= !X.srt.empty(); anyClr |= !X.clr.empty(); anyVis |= !X.vis.empty(); anyShp |= !X.shp.empty(); }

    // ================================================================ write
    Buf b;
    std::vector<StrFix> fx;
    // which BRES folders exist
    std::vector<std::string> folders = {"3DModels(NW4R)"};
    if (!texs.empty()) folders.push_back("Textures(NW4R)");
    bool anyPalette = false;
    for (auto& t : texs) anyPalette |= t.palette;
    if (anyPalette) folders.push_back("Palettes(NW4R)");
    // animations to export
    std::vector<int> animList;
    if (opt.animations && opt.chr0)
        for (size_t a = 0; a < m.anims.size(); ++a)
            if (!m.anims[a].bones.empty() && !noBones) animList.push_back(int(a));
    std::vector<int> patList;
    if (opt.animations && opt.texturePatterns)
        for (size_t a = 0; a < m.anims.size(); ++a) {
            bool has = false;
            for (auto& t : m.anims[a].texs)
                for (auto& [ch, c] : t.curves) has |= ch == TC_TIMG && !t.images.empty();
            if (has) patList.push_back(int(a));
        }
    if (!animList.empty()) folders.push_back("AnmChr(NW4R)");
    if (anyClr) folders.push_back("AnmClr(NW4R)");
    if (anySrt) folders.push_back("AnmTexSrt(NW4R)");
    if (!patList.empty()) folders.push_back("AnmTexPat(NW4R)");
    if (anyShp) folders.push_back("AnmShp(NW4R)");
    if (anyVis) folders.push_back("AnmVis(NW4R)");
    std::vector<std::string> animNames(m.anims.size());
    {
        std::set<std::string> used;
        for (size_t a = 0; a < m.anims.size(); ++a)
            animNames[a] = uniqueName(used, sanitize(modelName + "_" + m.anims[a].name, "anim" + std::to_string(a)));
    }

    // ---- debug: expected values for animated texture matrices and shaders
    if (!opt.tevTestPath.empty()) {
        std::string js = "[";
        uint32_t seed = 777;
        auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1 << 24); };
        auto num = [](float v) { char t[32]; std::snprintf(t, sizeof t, "%.7g", v); return std::string(t); };
        auto v4 = [&](Vec4 v) { return "[" + num(v.x) + "," + num(v.y) + "," + num(v.z) + "," + num(v.w) + "]"; };
        bool firstA = true;
        Pose p;
        for (const auto& X : extras) {
            for (int f : {0, X.frames / 3, (2 * X.frames) / 3, X.frames - 1}) {
                evaluatePose(m, &m.anims[X.anim], float(f), p);
                js += std::string(firstA ? "" : ",") + "{\"anim\":\"" + animNames[X.anim] + "\",\"frame\":" + std::to_string(f) + ",\"srt\":[";
                firstA = false;
                bool first = true;
                for (auto& t : X.srt) {
                    const OutMaterial& om = mats[t.mat];
                    tev::TexGen g; g.layer = om.layers[t.ref].srcLayer;
                    Mat4 M = tev::texGenMatrix(om.prog, g, m.materials[om.src], &p.mats[om.src], Vec3(0, 0, 1));
                    Mat4 M0 = tev::texGenMatrix(om.prog, g, m.materials[om.src], nullptr, Vec3(0, 0, 1));
                    auto a6 = [&](const Mat4& Q) { return "[" + num(Q.at(0, 0)) + "," + num(Q.at(0, 1)) + "," + num(Q.at(0, 2) + Q.at(0, 3)) + "," +
                                                         num(Q.at(1, 0)) + "," + num(Q.at(1, 1)) + "," + num(Q.at(1, 2) + Q.at(1, 3)) + "]"; };
                    js += std::string(first ? "" : ",") + "{\"mat\":\"" + om.name + "\",\"ref\":" + std::to_string(t.ref) + ",\"M\":" + a6(M) + ",\"M0\":" + a6(M0) + "}";
                    first = false;
                }
                js += "],\"clr\":[";
                first = true;
                for (size_t mo = 0; mo < mats.size(); ++mo) {
                    const OutMaterial& om = mats[mo];
                    if (om.src < 0) continue;
                    js += std::string(first ? "" : ",") + "{\"name\":\"" + om.name + "\",\"cases\":[";
                    first = false;
                    for (int c = 0; c < 6; ++c) {
                        EvalIn ei;
                        std::string tx = "[";
                        for (size_t r = 0; r < om.layers.size(); ++r) {
                            Vec4 v(rnd(), rnd(), rnd(), rnd());
                            ei.tex[om.layers[r].srcLayer] = v;
                            tx += (r ? "," : "") + v4(v);
                        }
                        tx += "]";
                        ei.ras0 = Vec4(rnd(), rnd(), rnd(), rnd());
                        ei.ras1 = Vec4(rnd(), rnd(), rnd(), rnd());
                        Vec4 o = evalProgram(om.prog, &m.materials[om.src], ei, &p.mats[om.src]);
                        js += std::string(c ? "," : "") + "{\"tex\":" + tx + ",\"ras0\":" + v4(ei.ras0) + ",\"ras1\":" + v4(ei.ras1) + ",\"out\":" + v4(o) + "}";
                    }
                    js += "]}";
                }
                js += "]}";
            }
        }
        js += "]";
        writeFile(opt.tevTestPath + ".anim.json", Bytes(js.begin(), js.end()));
    }
    // ---- BRES header + root
    b.tag("bres"); b.u16(0xFEFF); b.u16(0); b.u32(0 /*size*/); b.u16(0x10); b.u16(0 /*sections*/);
    size_t rootAt = b.pos();
    b.tag("root"); b.u32(0);
    Group master = writeGroup(b, fx, folders);
    std::map<std::string, Group> folderGroup;
    std::vector<std::string> texNames, pltNames;
    for (auto& t : texs) { texNames.push_back(t.name); if (t.palette) pltNames.push_back(t.name); }
    std::vector<std::string> chrNames, patNames;
    for (int a : animList) chrNames.push_back(animNames[a]);
    for (int a : patList) patNames.push_back(animNames[a] + (std::find(animList.begin(), animList.end(), a) != animList.end() ? "" : ""));
    for (size_t f = 0; f < folders.size(); ++f) {
        setData(b, master, f, b.pos());
        const std::string& fn = folders[f];
        if (fn == "3DModels(NW4R)") folderGroup[fn] = writeGroup(b, fx, {modelName});
        else if (fn == "Textures(NW4R)") folderGroup[fn] = writeGroup(b, fx, texNames);
        else if (fn == "Palettes(NW4R)") folderGroup[fn] = writeGroup(b, fx, pltNames);
        else if (fn == "AnmChr(NW4R)") folderGroup[fn] = writeGroup(b, fx, chrNames);
        else if (fn == "AnmTexPat(NW4R)") folderGroup[fn] = writeGroup(b, fx, patNames);
        else {
            std::vector<std::string> n;
            for (auto& X : extras)
                if ((fn == "AnmClr(NW4R)" && !X.clr.empty()) || (fn == "AnmTexSrt(NW4R)" && !X.srt.empty()) ||
                    (fn == "AnmShp(NW4R)" && !X.shp.empty()) || (fn == "AnmVis(NW4R)" && !X.vis.empty()))
                    n.push_back(animNames[X.anim]);
            folderGroup[fn] = writeGroup(b, fx, n);
        }
    }
    b.put32(rootAt + 4, uint32_t(b.pos() - rootAt));
    int sections = 1;

    // ======================================================== MDL0
    b.align(0x20);
    size_t mdl = b.pos();
    setData(b, folderGroup["3DModels(NW4R)"], 0, mdl);
    ++sections;
    b.tag("MDL0"); b.u32(0); b.u32(9); b.i32(-int32_t(mdl));
    size_t secTab = b.pos();
    b.zeros(11 * 4);
    fx.push_back({b.pos(), mdl, modelName});
    b.u32(0);  // name
    // properties
    size_t propsAt = b.pos();
    size_t facepoints = 0, tris = 0;
    for (auto& o : objs) { tris += o.tri.size() / 3; facepoints += o.tri.size(); }  // patched after the objects are written
    bool anyWeighted = false, anyTexMtx = false;
    for (auto& o : objs) { anyWeighted |= o.singleNode < 0; anyTexMtx |= o.texMtx; }
    Vec3 bbMin = m.bboxMin, bbMax = m.bboxMax;
    b.u32(0x40); b.i32(-0x40); b.u32(0 /*scaling rule: standard*/); b.u32(0 /*tex mtx mode: maya*/);
    b.u32(uint32_t(facepoints)); b.u32(uint32_t(tris)); b.u32(0); b.u32(uint32_t(numNodes));
    b.u8(anyWeighted ? 1 : 0); b.u8(anyTexMtx ? 1 : 0); b.u8(0); b.u8(0);
    b.u32(0x40);
    b.f32(bbMin.x); b.f32(bbMin.y); b.f32(bbMin.z); b.f32(bbMax.x); b.f32(bbMax.y); b.f32(bbMax.z);
    while (b.pos() < propsAt + 0x40) b.u8(0);
    // node table
    b.u32(uint32_t(numNodes));
    for (int n = 0; n < numNodes; ++n) b.i32(n < int(nb) ? n : -1);

    auto setSection = [&](int idx, const Group& g) { b.put32(secTab + idx * 4, uint32_t(g.at - mdl)); };

    // ---- groups
    std::vector<std::string> defNames = {"NodeTree"};
    if (!influences.empty()) defNames.push_back("NodeMix");
    bool anyOpa = false, anyXlu = false;
    for (auto& o : objs) (o.xlu ? anyXlu : anyOpa) = true;
    if (anyOpa) defNames.push_back("DrawOpa");
    if (anyXlu) defNames.push_back("DrawXlu");
    Group gDefs = writeGroup(b, fx, defNames);
    setSection(0, gDefs);
    Group gBones = writeGroup(b, fx, boneNames);
    setSection(1, gBones);
    std::vector<std::string> vtxNames, nrmNames, clrNames, uvNames, objNames, matNames, shdNames;
    struct ObjArrays { int vtx = -1, nrm = -1, clr = -1; std::vector<int> uv; };
    std::vector<ObjArrays> oa(objs.size());
    // Objects are "polygon0", "polygon1", ...; their position, normal and colour
    // arrays are named after the source mesh (unique per group), UV sets are
    // "#0", "#1", ...; shape targets are "<array>_shape<k>".
    std::set<std::string> usedArr;
    std::vector<std::string> arrBase(objs.size());  // array names before the optional prefixes
    for (size_t i = 0; i < objs.size(); ++i) {
        const std::string& mn = m.meshes[objs[i].srcMesh].name;
        std::string an = uniqueName(usedArr, sanitize(mn, "mesh" + std::to_string(objs[i].srcMesh)));
        if (an.rfind("polygon", 0) == 0) an = uniqueName(usedArr, "mesh_" + an);  // never look like an object name
        arrBase[i] = an;
        objs[i].vtxName = vtxPrefix + an;
        objs[i].nrmName = nrmPrefix + an;
        oa[i].vtx = int(vtxNames.size()); vtxNames.push_back(vtxPrefix + an);
        oa[i].nrm = int(nrmNames.size()); nrmNames.push_back(nrmPrefix + an);
        if (objs[i].hasColor) { oa[i].clr = int(clrNames.size()); clrNames.push_back(clrPrefix + an); }
        for (size_t u = 0; u < objs[i].uvSets.size(); ++u) {
            if (objs[i].uvSets[u].empty()) { oa[i].uv.push_back(-1); continue; }
            oa[i].uv.push_back(int(uvNames.size()));
            uvNames.push_back("#" + std::to_string(uvNames.size()));
        }
        objNames.push_back(objs[i].name);
    }
    std::vector<std::vector<int>> morphVtx(objs.size()), morphNrm(objs.size());  // array indices of shape targets
    for (size_t i = 0; i < objs.size(); ++i)
        for (size_t k = 0; k < objs[i].morphPos.size(); ++k) {
            std::string n = uniqueName(usedArr, arrBase[i] + "_shape" + std::to_string(k));
            morphVtx[i].push_back(int(vtxNames.size())); vtxNames.push_back(vtxPrefix + n);
            morphNrm[i].push_back(int(nrmNames.size())); nrmNames.push_back(nrmPrefix + n);
        }
    for (auto& om : mats) { matNames.push_back(om.name); shdNames.push_back(om.name + "_shd"); }
    Group gVtx = writeGroup(b, fx, vtxNames); setSection(2, gVtx);
    Group gNrm = writeGroup(b, fx, nrmNames); setSection(3, gNrm);
    Group gClr; bool hasClr = !clrNames.empty();
    if (hasClr) { gClr = writeGroup(b, fx, clrNames); setSection(4, gClr); }
    Group gUv; bool hasUv = !uvNames.empty();
    if (hasUv) { gUv = writeGroup(b, fx, uvNames); setSection(5, gUv); }
    Group gMat = writeGroup(b, fx, matNames); setSection(6, gMat);
    Group gShd = writeGroup(b, fx, shdNames); setSection(7, gShd);
    Group gObj = writeGroup(b, fx, objNames); setSection(8, gObj);
    // texture / palette link groups
    std::map<std::string, std::vector<std::pair<int, int>>> texUsers, pltUsers;  // name -> (material, ref)
    for (size_t mi = 0; mi < mats.size(); ++mi)
        for (size_t r = 0; r < mats[mi].layers.size(); ++r) {
            const OutTex& t = texs[imageTex[mats[mi].layers[r].image]];
            texUsers[t.name].push_back({int(mi), int(r)});
            if (t.palette) pltUsers[t.name].push_back({int(mi), int(r)});
        }
    std::vector<std::string> tlNames, plNames;
    for (auto& [n, u] : texUsers) tlNames.push_back(n);
    for (auto& [n, u] : pltUsers) plNames.push_back(n);
    Group gTexL, gPltL;
    if (!tlNames.empty()) { gTexL = writeGroup(b, fx, tlNames); setSection(9, gTexL); }
    if (!plNames.empty()) { gPltL = writeGroup(b, fx, plNames); setSection(10, gPltL); }

    // ---- definitions
    {
        setData(b, gDefs, 0, b.pos());
        for (size_t i = 0; i < nb; ++i) {
            int parent = noBones ? -1 : m.bones[i].parent;
            b.u8(2); b.u16(uint32_t(i)); b.u16(uint32_t(parent >= 0 ? parent : 0));
        }
        b.u8(1);
        size_t di = 1;
        if (!influences.empty()) {
            setData(b, gDefs, di++, b.pos());
            for (size_t i = 0; i < nb; ++i)
                if (boneWeighted[i]) { b.u8(5); b.u16(uint32_t(i)); b.u16(uint32_t(i)); }
            for (size_t i = 0; i < influences.size(); ++i) {
                b.u8(3); b.u16(uint32_t(nb + i)); b.u8(uint32_t(influences[i].w.size()));
                for (auto& [bn, w] : influences[i].w) { b.u16(uint32_t(bn)); b.f32(w); }
            }
            b.u8(1);
        }
        for (int pass = 0; pass < 2; ++pass) {
            bool x = pass == 1;
            if ((x && !anyXlu) || (!x && !anyOpa)) continue;
            setData(b, gDefs, di++, b.pos());
            for (size_t i = 0; i < objs.size(); ++i) {
                if (objs[i].xlu != x) continue;
                b.u8(4); b.u16(uint32_t(objs[i].material)); b.u16(uint32_t(i)); b.u16(uint32_t(objs[i].visBone)); b.u8(0);
            }
            b.u8(1);
        }
        b.align(4);
    }

    // ---- bones
    {
        std::vector<size_t> boneAt(nb);
        std::vector<Vec3> S(nb), R(nb), T(nb);
        for (size_t i = 0; i < nb; ++i) {
            if (noBones) { S[i] = {1, 1, 1}; continue; }
            toEulerDeg(rest.local[i], S[i], R[i], T[i]);
        }
        for (size_t i = 0; i < nb; ++i) {
            boneAt[i] = b.pos();
            setData(b, gBones, i, b.pos());
            // bind matrices: the model's inverse bind matrix when it has one (the
            // bind pose can differ from the rest pose), identity for envelope
            // bones without one (their skin matrix is the plain world matrix)
            Mat4 Wi;
            if (noBones) Wi = Mat4();
            else if (opt.tPose) Wi = rest.world[i].inverse();  // T-posed MDL0: SRT, bind and inverse bind agree
            else if (m.bones[i].hasInvBind) Wi = m.bones[i].invBind;
            else if (boneWeighted[i]) Wi = Mat4();
            else Wi = rest.world[i].inverse();
            Mat4 W = Wi.inverse();
            uint32_t flags = 0x100;  // visible
            bool tz = std::fabs(T[i].x) < 1e-6f && std::fabs(T[i].y) < 1e-6f && std::fabs(T[i].z) < 1e-6f;
            bool rz = std::fabs(R[i].x) < 1e-5f && std::fabs(R[i].y) < 1e-5f && std::fabs(R[i].z) < 1e-5f;
            bool s1 = std::fabs(S[i].x - 1) < 1e-6f && std::fabs(S[i].y - 1) < 1e-6f && std::fabs(S[i].z - 1) < 1e-6f;
            bool seq = std::fabs(S[i].x - S[i].y) < 1e-6f && std::fabs(S[i].x - S[i].z) < 1e-6f;
            if (tz) flags |= 0x2;
            if (rz) flags |= 0x4;
            if (s1) flags |= 0x8;
            if (seq) flags |= 0x10;
            if (tz && rz && s1) flags |= 0x1;
            if (boneHasGeometry[i] || boneWeighted[i]) flags |= 0x200;
            for (auto& o : objs) if (o.singleNode == int(i)) flags |= 0x200;
            size_t at = b.pos();
            b.u32(0xD0); b.i32(-int32_t(at - mdl));
            fx.push_back({b.pos(), at, boneNames[i]}); b.u32(0);
            b.u32(uint32_t(i)); b.u32(uint32_t(i)); b.u32(flags); b.u32(0); b.u32(0);
            b.f32(S[i].x); b.f32(S[i].y); b.f32(S[i].z);
            b.f32(clean(R[i].x)); b.f32(clean(R[i].y)); b.f32(clean(R[i].z));
            b.f32(T[i].x); b.f32(T[i].y); b.f32(T[i].z);
            b.zeros(24);  // extents
            b.zeros(20);  // parent/child/next/prev offsets, user data (patched)
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) b.f32(W.at(r, c));
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) b.f32(Wi.at(r, c));
        }
        // hierarchy links (relative to the bone itself)
        for (size_t i = 0; i < nb && !noBones; ++i) {
            const Bone& bn = m.bones[i];
            size_t at = boneAt[i];
            if (bn.parent >= 0) b.put32(at + 0x5C, uint32_t(int32_t(boneAt[bn.parent] - at)));
            if (!bn.children.empty()) b.put32(at + 0x60, uint32_t(int32_t(boneAt[bn.children.front()] - at)));
            // siblings
            const std::vector<int>* sib = nullptr;
            std::vector<int> roots;
            if (bn.parent >= 0) sib = &m.bones[bn.parent].children;
            else { for (size_t k = 0; k < nb; ++k) if (m.bones[k].parent < 0) roots.push_back(int(k)); sib = &roots; }
            auto it = std::find(sib->begin(), sib->end(), int(i));
            if (it != sib->end()) {
                if (it + 1 != sib->end()) b.put32(at + 0x64, uint32_t(int32_t(boneAt[*(it + 1)] - at)));
                if (it != sib->begin()) b.put32(at + 0x68, uint32_t(int32_t(boneAt[*(it - 1)] - at)));
            }
        }
    }

    // ---- materials
    std::vector<size_t> matAt(mats.size()), refAt;  // refAt: per material first ref position
    std::vector<std::vector<size_t>> matRefPos(mats.size());
    for (size_t mi = 0; mi < mats.size(); ++mi) {
        b.align(0x20);
        size_t at = b.pos();
        matAt[mi] = at;
        setData(b, gMat, mi, at);
        const OutMaterial& om = mats[mi];
        const Material* sm = om.src >= 0 ? &m.materials[om.src] : nullptr;
        const HwShader& hs = shaders[mi];
        size_t nref = om.layers.size();
        size_t dlRel = alignUp(0x414 + nref * 0x34, 0x20);
        size_t total = dlRel + 0x180;
        bool chan2 = opt.gameShaders && om.prog.usesRas1;
        b.u32(uint32_t(total)); b.i32(-int32_t(at - mdl));
        fx.push_back({b.pos(), at, om.name}); b.u32(0);
        b.u32(uint32_t(mi));
        b.u32(om.xlu ? 0x80000000u : 0);
        b.u8(uint32_t(nref)); b.u8(chan2 ? 2 : 1); b.u8(uint32_t(hs.stages.size())); b.u8(0);
        b.u32(uint32_t(om.cull));
        b.u8(0); b.u8(20 /*light set*/); b.u8(4 /*fog*/); b.u8(0);
        b.zeros(4);                       // indirect methods
        b.u8(0xFF); b.u8(0xFF); b.u8(0xFF); b.u8(0xFF);  // normal map ref lights
        b.u32(0);                         // shader offset (patched)
        b.u32(uint32_t(nref));
        b.u32(nref ? 0x414 : 0);
        b.u32(0);                         // user data
        b.u32(uint32_t(dlRel));           // display list
        while (b.pos() < at + 0x1A4) b.u8(0);  // texture/tlut runtime objects
        // texture SRT data
        uint32_t layerFlags = 0;
        for (int i = int(nref) - 1; i >= 0; --i) layerFlags = (layerFlags << 4) | 0xF;
        b.u32(layerFlags); b.u32(0);
        for (int i = 0; i < 8; ++i) { b.f32(1); b.f32(1); b.f32(0); b.f32(0); b.f32(0); }
        for (int i = 0; i < 8; ++i) {
            bool env = size_t(i) < nref && om.layers[i].env;
            b.u8(0xFF); b.u8(0xFF); b.u8(env ? 1 : 0); b.u8(1);
            const float id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            for (float f : id) b.f32(f);
        }
        // lighting channels
        tev::RasMode ras = om.prog.ras0;
        bool lit = ras == tev::RasMode::Lit || ras == tev::RasMode::VertexLit;
        bool vtx = ras == tev::RasMode::Vertex || ras == tev::RasMode::VertexLit;
        b.u32(63);
        if (opt.gameShaders || !sm) {
            b.u32(0xFFFFFFFF);  // material colour (lit modes: diffuse lights * 1.0, as in the decompiled program)
        } else {
            // Plain material: the colour the game multiplies the texture with is the
            // material colour (HSD diffuse; Battle Revolution materials carry their
            // colour in the shader, so white), its alpha the material alpha.
            Vec4 c = sm->sdr.valid ? Vec4(1, 1, 1, 1) : sm->diffuse;
            auto by = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.f, 1.f) * 255)); };
            b.u8(by(c.x)); b.u8(by(c.y)); b.u8(by(c.z)); b.u8(by(sm->alpha));
        }
        Vec4 amb = sm ? sm->ambient : Vec4(0.5f, 0.5f, 0.5f, 1);
        b.u8(uint32_t(std::lround(std::clamp(amb.x, 0.f, 1.f) * 255))); b.u8(uint32_t(std::lround(std::clamp(amb.y, 0.f, 1.f) * 255)));
        b.u8(uint32_t(std::lround(std::clamp(amb.z, 0.f, 1.f) * 255))); b.u8(0xFF);
        b.u32(chanCtrl(lit, vtx, false, 2, 2));
        b.u32(chanCtrl(false, om.prog.ras0VertexAlpha || vtx, false, 0, 0));
        b.u32(chan2 ? 63 : 15);
        b.u32(0xFFFFFFFF); b.u32(0x000000FF);
        b.u32(chan2 ? chanCtrl(true, false, false, 0, 1) : 0);
        b.u32(chan2 ? chanCtrl(false, false, false, 0, 1) : 0);
        // texture references
        matRefPos[mi].clear();
        for (size_t r = 0; r < nref; ++r) {
            size_t ra = b.pos();
            matRefPos[mi].push_back(ra);
            const OutLayer& L = om.layers[r];
            const OutTex& t = texs[imageTex[L.image]];
            const TexLayer& sl = sm->layers[L.srcLayer];
            const Image& im = m.images[L.image];
            fx.push_back({b.pos(), ra, t.name}); b.u32(0);
            if (t.palette) fx.push_back({b.pos(), ra, t.name});
            b.u32(0);
            b.u32(0); b.u32(0);
            b.u32(uint32_t(r)); b.u32(uint32_t(r));
            b.u32(uint32_t(std::clamp(sl.wrapS, 0, 2))); b.u32(uint32_t(std::clamp(sl.wrapT, 0, 2)));
            b.u32(im.mipLevels > 1 ? 5 : 1);  // min filter
            b.u32(sl.magFilter == 0 && !sm->sdr.valid ? 0 : 1);
            b.f32(0); b.u32(0); b.u8(0); b.u8(0); b.u16(0);
        }
        while (b.pos() < at + dlRel) b.u8(0);
        // ---- display lists
        size_t dl = b.pos();
        // pixel mode block (32 bytes)
        int comp0 = 7, comp1 = 7, aop = 0, ref0 = 0, ref1 = 0;
        int zEnable = 1, zFunc = 3, zUpdate = 1;
        int blendOn = 0, src = 4, dst = 5, subtract = 0;
        if (sm && sm->sdr.valid && sm->xlu) {
            blendOn = 1;
            zUpdate = sm->alpha >= 0.999f && sm->alphaCutout ? 1 : 0;
            comp0 = comp1 = 4;  // alpha test GREATER 0
            aop = 0;
        } else if (sm && !sm->sdr.valid) {
            if (sm->hasPE) {
                comp0 = sm->alphaComp0; comp1 = sm->alphaComp1; aop = sm->alphaOp; ref0 = sm->alphaRef0; ref1 = sm->alphaRef1;
                zEnable = (sm->peFlags & 0x10) ? 1 : 0; zFunc = gxDepth(sm->depthFunc); zUpdate = (sm->peFlags & 0x20) ? 1 : 0;
                blendOn = sm->blendMode == 1 || sm->blendMode == 3; subtract = sm->blendMode == 3;
                src = sm->srcFactor; dst = sm->dstFactor;
            } else {
                bool xlu = sm->renderFlags & (1u << 30), noZ = sm->renderFlags & (1u << 29);
                blendOn = xlu;
                zFunc = (sm->renderFlags & (1u << 27)) ? 7 : 3;
                zUpdate = !noZ;
                if (!noZ && xlu) { comp0 = comp1 = 4; aop = 0; }
            }
        }
        b.bp(0xF3, uint32_t(aop & 3) << 22 | uint32_t(comp1 & 7) << 19 | uint32_t(comp0 & 7) << 16 | uint32_t(ref1 & 0xFF) << 8 | uint32_t(ref0 & 0xFF));
        b.bp(0x40, uint32_t(zEnable) | uint32_t(zFunc) << 1 | uint32_t(zUpdate) << 4);
        b.u8(0x61); b.u8(0xFE); b.u8(0x00); b.u8(0xFF); b.u8(0xE3);
        b.bp(0x41, uint32_t(blendOn) | 0x8 | 0x10 | uint32_t(dst & 7) << 5 | uint32_t(src & 7) << 8 | uint32_t(subtract) << 11 | 3u << 12);
        b.bp(0x42, 0);
        b.zeros(7);
        // TEV colour registers C0..C2 (hi written three times, as the hardware requires)
        for (int r = 0; r < 3; ++r) {
            b.bp(uint8_t(0xE2 + r * 2), cregLo(hs.cregs[r]));
            for (int k = 0; k < 3; ++k) b.bp(uint8_t(0xE3 + r * 2), cregHi(hs.cregs[r]));
        }
        b.zeros(4);
        // TEV konst colours K0..K3
        for (int r = 0; r < 4; ++r) {
            b.bp(uint8_t(0xE0 + r * 2), konstLo(hs.konst[r]));
            b.bp(uint8_t(0xE1 + r * 2), konstHi(hs.konst[r]));
        }
        b.zeros(24);
        // indirect matrices (unused)
        b.zeros(0x40);
        // texture coordinate generators (XF)
        for (size_t r = 0; r < nref; ++r) {
            bool env = om.layers[r].env;
            uint32_t info;
            if (env) info = 1u << 1 | 1u << 2 | 0u << 4 | 1u << 7 | 5u << 12;  // STQ, ABC1, regular, normals
            else {
                int slot = 0;
                // UV arrays are emitted per texgen in order; tex coord index = order among UV layers
                for (size_t q = 0; q < r; ++q) if (!om.layers[q].env) ++slot;
                info = 0u << 1 | 0u << 2 | 0u << 4 | uint32_t(5 + slot) << 7 | 5u << 12;
            }
            b.xf(uint16_t(0x1040 + r), info);
            b.xf(uint16_t(0x1050 + r), uint32_t((env ? 1 : 0) << 8) | uint32_t(3 * r));
        }
        while (b.pos() < dl + 0x180) b.u8(0);
    }

    // ---- shaders (one per material)
    for (size_t mi = 0; mi < mats.size(); ++mi) {
        b.align(0x20);
        size_t at = b.pos();
        setData(b, gShd, mi, at);
        b.put32(matAt[mi] + 0x28, uint32_t(int32_t(at - matAt[mi])));
        const HwShader& hs = shaders[mi];
        size_t nref = mats[mi].layers.size();
        b.u32(512); b.i32(-int32_t(at - mdl)); b.u32(uint32_t(mi));
        b.u8(uint32_t(hs.stages.size())); b.u8(0); b.u8(0); b.u8(0);
        for (int i = 0; i < 8; ++i) b.u8(size_t(i) < nref ? uint32_t(i) : 0xFF);
        b.u32(0); b.u32(0);
        // swap tables + IREF
        static const uint8_t swapReg[8] = {0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD};
        static const uint32_t swapVal[8] = {0x4, 0xE, 0x0, 0xC, 0x5, 0xD, 0xA, 0xE};
        for (int i = 0; i < 8; ++i) { b.bp(0xFE, 0xF); b.bp(swapReg[i], swapVal[i]); }
        b.bp(0x27, 0xFFFFFF);
        while (b.pos() < at + 0x80) b.u8(0);
        for (size_t g = 0; g < 8; ++g) {
            size_t ga = b.pos();
            size_t e = g * 2, o = e + 1;
            if (e < hs.stages.size()) {
                const HwStage& se = hs.stages[e];
                const HwStage* so = o < hs.stages.size() ? &hs.stages[o] : nullptr;
                b.bp(0xFE, 0xFFFFF0);
                uint32_t ksel = uint32_t(se.kcsel) << 4 | uint32_t(se.kasel) << 9;
                if (so) ksel |= uint32_t(so->kcsel) << 14 | uint32_t(so->kasel) << 19;
                b.bp(uint8_t(0xF6 + g), ksel);
                uint32_t tref = uint32_t(se.texmap & 7) | uint32_t(se.texcoord & 7) << 3 | uint32_t(se.texEnable) << 6 | uint32_t(se.chan & 7) << 7;
                if (so) tref |= uint32_t(so->texmap & 7) << 12 | uint32_t(so->texcoord & 7) << 15 | uint32_t(so->texEnable) << 18 | uint32_t(so->chan & 7) << 19;
                else tref |= 7u << 12 | 7u << 15 | 7u << 19;
                b.bp(uint8_t(0x28 + g), tref);
                b.bp(uint8_t(0xC0 + e * 2), se.colorEnv);
                if (so) b.bp(uint8_t(0xC0 + o * 2), so->colorEnv); else b.zeros(5);
                b.bp(uint8_t(0xC1 + e * 2), se.alphaEnv);
                if (so) b.bp(uint8_t(0xC1 + o * 2), so->alphaEnv); else b.zeros(5);
                b.bp(uint8_t(0x10 + e), 0);
                if (so) b.bp(uint8_t(0x10 + o), 0); else b.zeros(5);
            }
            while (b.pos() < ga + 0x30) b.u8(0);
        }
        ++rep.shaders;
    }

    // ---- per-attribute arrays without repeated entries
    // Every array holds each value once, with its own index per facepoint (as Nintendo's
    // and BrawlBox's own models do). BrawlBox / BrawlCrate pick a rebuilt object's index
    // size (8 or 16 bit) from the number of distinct values; with repeated entries a UV
    // array of 476 entries but < 256 distinct values was rewritten with 8-bit indices
    // that still pointed past 255, scrambling the UVs (Palkia's fins after an edit).
    struct Packed {
        std::vector<uint32_t> pos, nrm, clr;
        std::vector<std::vector<uint32_t>> uv;    // per UV set (empty set: none)
        std::vector<Vec3> P, N;
        std::vector<std::vector<Vec3>> MP, MN;    // morph targets, parallel to P / N
        std::vector<Vec4> C;
        std::vector<std::vector<Vec2>> UV;
    };
    std::vector<Packed> packed(objs.size());
    for (size_t oi = 0; oi < objs.size(); ++oi) {
        const OutObject& o = objs[oi];
        Packed& k = packed[oi];
        auto bitsOf = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; };
        size_t n = o.v.size();
        k.MP.resize(o.morphPos.size());
        k.MN.resize(o.morphNrm.size());
        if (opt.packArrays) {
            std::map<std::vector<uint32_t>, uint32_t> sp, sn, sc;
            for (size_t vi = 0; vi < n; ++vi) {
                std::vector<uint32_t> key;
                for (int c = 0; c < 3; ++c) key.push_back(bitsOf(o.v[vi].pos[c]));
                for (auto& mp : o.morphPos) for (int c = 0; c < 3; ++c) key.push_back(bitsOf(mp[vi][c]));
                auto [it, fresh] = sp.emplace(key, uint32_t(k.P.size()));
                if (fresh) { k.P.push_back(o.v[vi].pos); for (size_t t = 0; t < o.morphPos.size(); ++t) k.MP[t].push_back(o.morphPos[t][vi]); }
                k.pos.push_back(it->second);
                key.clear();
                for (int c = 0; c < 3; ++c) key.push_back(bitsOf(o.v[vi].nrm[c]));
                for (auto& mn : o.morphNrm) for (int c = 0; c < 3; ++c) key.push_back(bitsOf(mn[vi][c]));
                auto [jt, fresh2] = sn.emplace(key, uint32_t(k.N.size()));
                if (fresh2) { k.N.push_back(o.v[vi].nrm); for (size_t t = 0; t < o.morphNrm.size(); ++t) k.MN[t].push_back(o.morphNrm[t][vi]); }
                k.nrm.push_back(jt->second);
                if (o.hasColor) {
                    key.clear();
                    for (int c = 0; c < 4; ++c) key.push_back(uint32_t(std::lround(std::clamp(o.v[vi].color[c], 0.f, 1.f) * 255)));
                    auto [ct, fresh3] = sc.emplace(key, uint32_t(k.C.size()));
                    if (fresh3) k.C.push_back(o.v[vi].color);
                    k.clr.push_back(ct->second);
                }
            }
            for (auto& set : o.uvSets) {
                k.uv.emplace_back();
                k.UV.emplace_back();
                if (set.empty()) continue;
                std::map<std::pair<uint32_t, uint32_t>, uint32_t> su;
                for (size_t vi = 0; vi < n; ++vi) {
                    auto [it, fresh] = su.emplace(std::make_pair(bitsOf(set[vi].x), bitsOf(set[vi].y)), uint32_t(k.UV.back().size()));
                    if (fresh) k.UV.back().push_back(set[vi]);
                    k.uv.back().push_back(it->second);
                }
            }
        } else {
            for (size_t vi = 0; vi < n; ++vi) {
                k.pos.push_back(uint32_t(vi)); k.nrm.push_back(uint32_t(vi)); k.P.push_back(o.v[vi].pos); k.N.push_back(o.v[vi].nrm);
                if (o.hasColor) { k.clr.push_back(uint32_t(vi)); k.C.push_back(o.v[vi].color); }
            }
            k.MP = o.morphPos;
            k.MN = o.morphNrm;
            for (auto& set : o.uvSets) {
                k.uv.emplace_back();
                k.UV.push_back(set);
                for (size_t vi = 0; vi < set.size(); ++vi) k.uv.back().push_back(uint32_t(vi));
            }
        }
    }

    // ---- objects
    for (size_t oi = 0; oi < objs.size(); ++oi) {
        const OutObject& o = objs[oi];
        const Packed& pk = packed[oi];
        b.align(0x20);
        size_t at = b.pos();
        setData(b, gObj, oi, at);
        bool weighted = o.singleNode < 0;
        // matrix groups (<= 10 nodes per primitive group)
        struct PGroup { std::vector<int> nodes; std::vector<uint32_t> tri; };
        std::vector<PGroup> groups;
        if (weighted) {
            PGroup cur;
            for (size_t t = 0; t + 2 < o.tri.size(); t += 3) {
                std::vector<int> need;
                for (int k = 0; k < 3; ++k) {
                    int n = o.v[o.tri[t + k]].node;
                    if (std::find(cur.nodes.begin(), cur.nodes.end(), n) == cur.nodes.end() &&
                        std::find(need.begin(), need.end(), n) == need.end()) need.push_back(n);
                }
                if (cur.nodes.size() + need.size() > 10) { groups.push_back(cur); cur = PGroup(); need.clear();
                    for (int k = 0; k < 3; ++k) { int n = o.v[o.tri[t + k]].node;
                        if (std::find(need.begin(), need.end(), n) == need.end()) need.push_back(n); } }
                cur.nodes.insert(cur.nodes.end(), need.begin(), need.end());
                cur.tri.insert(cur.tri.end(), {o.tri[t], o.tri[t + 1], o.tri[t + 2]});
            }
            if (!cur.tri.empty()) groups.push_back(cur);
        } else {
            groups.push_back({{}, o.tri});
        }
        std::set<int> usedNodes;
        for (auto& g : groups) usedNodes.insert(g.nodes.begin(), g.nodes.end());
        // attribute layout
        int nUv = 0;
        for (auto& s : o.uvSets) if (!s.empty()) ++nUv;
        uint32_t vcdLo = (weighted ? 1u : 0u);
        if (o.texMtx) for (int g : o.envGens) vcdLo |= 1u << (1 + g);
        vcdLo |= 3u << 9 | 3u << 11;           // pos, nrm index16
        if (o.hasColor) vcdLo |= 3u << 13;
        uint32_t vcdHi = 0;
        for (int u = 0; u < nUv; ++u) vcdHi |= 3u << (u * 2);
        uint32_t specs = (o.hasColor ? 1u : 0u) | 1u << 2 | uint32_t(nUv) << 4;
        // VAT: pos xyz f32, nrm xyz f32, clr rgba8, tex st f32
        uint32_t vatA = 1u | 4u << 1 | 0u << 9 | 4u << 10 | 1u << 13 | 5u << 14 | 1u << 17 | 5u << 18 | 1u << 21 | 4u << 22 | 1u << 30;
        uint32_t vatB = 1u | 4u << 1 | 1u << 9 | 4u << 10 | 1u << 18 | 4u << 19 | 1u << 27 | 4u << 28 | 1u << 31;
        uint32_t vatC = 1u << 5 | 4u << 6 | 1u << 14 | 4u << 15 | 1u << 23 | 4u << 24;
        // header + weight table
        size_t tableSize = 0x64 + 4 + usedNodes.size() * 2;
        size_t tableLen = (alignUp(tableSize, 0x10) + 0xE0) % 0x20 == 0 ? alignUp(tableSize, 0x10) : alignUp(tableSize, 0x20);
        // primitives
        Buf pb;
        size_t facepoints = 0;
        for (auto& g : groups) {
            if (weighted) {
                for (size_t i = 0; i < g.nodes.size() && o.texMtx; ++i) { pb.u8(0x30); pb.u16(uint32_t(g.nodes[i])); pb.u8(0xB0); pb.u8(uint32_t(0x78 + 12 * i)); }
                for (size_t i = 0; i < g.nodes.size(); ++i) { pb.u8(0x20); pb.u16(uint32_t(g.nodes[i])); pb.u8(0xB0); pb.u8(uint32_t(12 * i)); }
                for (size_t i = 0; i < g.nodes.size(); ++i) { pb.u8(0x28); pb.u16(uint32_t(g.nodes[i])); pb.u8(0x84); pb.u8(uint32_t(9 * i)); }
            }
            auto vert = [&](uint32_t vi) {
                if (weighted) {
                    auto it = std::find(g.nodes.begin(), g.nodes.end(), o.v[vi].node);
                    int slot = int(it - g.nodes.begin());
                    pb.u8(uint32_t(slot * 3));
                    if (o.texMtx) for (size_t e = 0; e < o.envGens.size(); ++e) pb.u8(uint32_t(30 + slot * 3));
                }
                pb.u16(pk.pos[vi]); pb.u16(pk.nrm[vi]);
                if (o.hasColor) pb.u16(pk.clr[vi]);
                for (size_t u = 0; u < pk.uv.size(); ++u)
                    if (!o.uvSets[u].empty()) pb.u16(pk.uv[u][vi]);
                ++facepoints;
            };
            // GX front faces are clockwise in both games: the original order is kept
            std::vector<uint32_t> list = g.tri;
            if (opt.triStrip) {
                Stripped st = stripify(g.tri);
                for (auto& strip : st.strips) {
                    pb.u8(0x98); pb.u16(uint32_t(strip.size()));
                    for (uint32_t vi : strip) vert(vi);
                    ++rep.strips;
                }
                list = std::move(st.tris);
            }
            for (size_t s = 0; s < list.size(); s += 3 * 21845) {
                size_t cnt = std::min<size_t>(list.size() - s, 3 * 21845);
                pb.u8(0x90); pb.u16(uint32_t(cnt));
                for (size_t k = 0; k < cnt; ++k) vert(list[s + k]);
            }
        }
        pb.align(0x20);
        b.u32(uint32_t(tableLen + 0xE0 + pb.d.size()));
        b.i32(-int32_t(at - mdl));
        b.i32(weighted ? -1 : o.singleNode);
        b.u32(vcdLo); b.u32(vcdHi); b.u32(specs);
        b.u32(0xE0); b.u32(0x80); b.u32(uint32_t(tableLen - 0x18));
        b.u32(uint32_t(pb.d.size())); b.u32(uint32_t(pb.d.size())); b.u32(uint32_t(tableLen + 0xBC));
        uint32_t arrayFlags = (weighted ? 1u : 0u) | 1u << 9 | 1u << 10 | (o.hasColor ? 1u << 11 : 0u);
        if (o.texMtx) for (int g : o.envGens) arrayFlags |= 1u << (1 + g);
        for (int u = 0; u < nUv; ++u) arrayFlags |= 1u << (13 + u);
        b.u32(arrayFlags);
        b.u32(0);  // flags
        fx.push_back({b.pos(), at, o.name}); b.u32(0);
        b.u32(uint32_t(oi));
        b.u32(uint32_t(facepoints)); b.u32(uint32_t(o.tri.size() / 3));
        rep.facepoints += int(facepoints);
        rep.triangles += int(o.tri.size() / 3);
        b.u16(uint32_t(oa[oi].vtx)); b.u16(uint32_t(oa[oi].nrm));
        b.u16(uint32_t(o.hasColor ? oa[oi].clr : 0xFFFF)); b.u16(0xFFFF);
        int uu = 0;
        for (int u : oa[oi].uv) if (u >= 0) { b.u16(uint32_t(u)); ++uu; }
        for (; uu < 8; ++uu) b.u16(0xFFFF);
        b.u32(0x64);  // node table offset
        b.u32(uint32_t(usedNodes.size()));
        for (int n : usedNodes) b.u16(uint32_t(n));
        while (b.pos() < at + tableLen) b.u8(0);
        // definitions (CP vertex format, XF specs, VAT)
        size_t defs = b.pos();
        b.zeros(10);
        b.u8(0x08); b.u8(0x50); b.u32(vcdLo);
        b.u8(0x08); b.u8(0x60); b.u32(vcdHi);
        b.u8(0x10); b.u16(0); b.u16(0x1008); b.u32(specs);
        b.u8(0);
        b.u8(0x08); b.u8(0x70); b.u32(vatA);
        b.u8(0x08); b.u8(0x80); b.u32(vatB);
        b.u8(0x08); b.u8(0x90); b.u32(vatC);
        while (b.pos() < defs + 0xE0) b.u8(0);
        b.d.insert(b.d.end(), pb.d.begin(), pb.d.end());
        ++rep.objects;
    }

    // MDL0 totals: the facepoints and triangles actually written (strips send fewer facepoints)
    b.put32(propsAt + 0x10, uint32_t(rep.facepoints));
    b.put32(propsAt + 0x14, uint32_t(rep.triangles));

    // ---- vertex arrays
    auto arrayHeader = [&](size_t at, size_t hdrLen, const std::string& name, int index) {
        (void)hdrLen;
        b.u32(0); b.i32(-int32_t(at - mdl)); b.u32(uint32_t(hdrLen));
        fx.push_back({b.pos(), at, name}); b.u32(0);
        b.u32(uint32_t(index));
    };
    auto posArray = [&](int idx, const std::vector<Vec3>& P) {
        b.align(0x20);
        size_t at = b.pos();
        setData(b, gVtx, idx, at);
        arrayHeader(at, 0x40, vtxNames[idx], idx);
        Vec3 mn{FLT_MAX, FLT_MAX, FLT_MAX}, mx{-FLT_MAX, -FLT_MAX, -FLT_MAX};
        for (auto& v : P) for (int k = 0; k < 3; ++k) { mn[k] = std::min(mn[k], v[k]); mx[k] = std::max(mx[k], v[k]); }
        b.u32(1); b.u32(4); b.u8(0); b.u8(12); b.u16(uint32_t(P.size()));
        b.f32(mn.x); b.f32(mn.y); b.f32(mn.z); b.f32(mx.x); b.f32(mx.y); b.f32(mx.z);
        while (b.pos() < at + 0x40) b.u8(0);
        for (auto& v : P) { b.f32(v.x); b.f32(v.y); b.f32(v.z); }
        b.align(0x20);
        b.put32(at, uint32_t(b.pos() - at));
    };
    auto nrmArray = [&](int idx, const std::vector<Vec3>& N) {
        size_t at = b.pos();
        setData(b, gNrm, idx, at);
        arrayHeader(at, 0x20, nrmNames[idx], idx);
        b.u32(0); b.u32(4); b.u8(0); b.u8(12); b.u16(uint32_t(N.size()));
        while (b.pos() < at + 0x20) b.u8(0);
        for (auto& v : N) { b.f32(v.x); b.f32(v.y); b.f32(v.z); }
        b.align(0x20);
        b.put32(at, uint32_t(b.pos() - at));
    };
    for (size_t oi = 0; oi < objs.size(); ++oi) {
        const OutObject& o = objs[oi];
        const Packed& pk = packed[oi];
        posArray(oa[oi].vtx, pk.P);
        nrmArray(oa[oi].nrm, pk.N);
        for (size_t k = 0; k < o.morphPos.size(); ++k) {
            posArray(morphVtx[oi][k], pk.MP[k]);
            nrmArray(morphNrm[oi][k], pk.MN[k]);
        }
        size_t at;
        // colours
        if (o.hasColor) {
            at = b.pos();
            setData(b, gClr, oa[oi].clr, at);
            arrayHeader(at, 0x20, clrNames[oa[oi].clr], oa[oi].clr);
            b.u32(1); b.u32(5); b.u8(4); b.u8(0); b.u16(uint32_t(pk.C.size()));
            while (b.pos() < at + 0x20) b.u8(0);
            for (auto& c : pk.C)
                for (int k = 0; k < 4; ++k) b.u8(uint32_t(std::lround(std::clamp(c[k], 0.f, 1.f) * 255)));
            b.align(0x20);
            b.put32(at, uint32_t(b.pos() - at));
        }
        // UVs
        for (size_t u = 0; u < o.uvSets.size(); ++u) {
            if (oa[oi].uv[u] < 0) continue;
            const auto& uv = pk.UV[u];
            at = b.pos();
            setData(b, gUv, oa[oi].uv[u], at);
            arrayHeader(at, 0x40, uvNames[oa[oi].uv[u]], oa[oi].uv[u]);
            Vec2 a{FLT_MAX, FLT_MAX}, c{-FLT_MAX, -FLT_MAX};
            for (auto& t : uv) { a.x = std::min(a.x, t.x); a.y = std::min(a.y, t.y); c.x = std::max(c.x, t.x); c.y = std::max(c.y, t.y); }
            b.u32(1); b.u32(4); b.u8(0); b.u8(8); b.u16(uint32_t(uv.size()));
            b.f32(a.x); b.f32(a.y); b.f32(c.x); b.f32(c.y);
            while (b.pos() < at + 0x40) b.u8(0);
            for (auto& t : uv) { b.f32(t.x); b.f32(t.y); }
            b.align(0x20);
            b.put32(at, uint32_t(b.pos() - at));
        }
    }

    // ---- texture / palette link tables
    auto linkTable = [&](const Group& g, const std::vector<std::string>& names,
                         std::map<std::string, std::vector<std::pair<int, int>>>& users) {
        for (size_t i = 0; i < names.size(); ++i) {
            size_t at = b.pos();
            setData(b, g, i, at);
            auto& u = users[names[i]];
            b.u32(uint32_t(u.size()));
            for (auto& [mi, r] : u) {
                b.i32(int32_t(matAt[mi]) - int32_t(at));
                b.i32(int32_t(matRefPos[mi][r]) - int32_t(at));
            }
        }
    };
    if (!tlNames.empty()) linkTable(gTexL, tlNames, texUsers);
    if (!plNames.empty()) linkTable(gPltL, plNames, pltUsers);
    b.align(4);
    b.put32(mdl + 4, uint32_t(b.pos() - mdl));
    rep.bones = int(nb);
    rep.materials = int(mats.size());

    // ======================================================== TEX0 / PLT0
    for (size_t ti = 0; ti < texs.size(); ++ti) {
        const OutTex& t = texs[ti];
        const Image& im = m.images[t.image];
        b.align(0x20);
        size_t at = b.pos();
        setData(b, folderGroup["Textures(NW4R)"], ti, at);
        ++sections;
        if (!t.data.empty()) {
            b.tag("TEX0"); b.u32(uint32_t(0x40 + t.data.size())); b.u32(1); b.i32(-int32_t(at));
            b.u32(0x40);
            fx.push_back({b.pos(), at, t.name}); b.u32(0);
            b.u32(0);
            b.u16(uint32_t(t.width)); b.u16(uint32_t(t.height));
            b.u32(uint32_t(t.format)); b.u32(uint32_t(t.levels)); b.f32(0); b.f32(float(t.levels - 1));
            b.u32(0);
            while (b.pos() < at + 0x40) b.u8(0);
            b.d.insert(b.d.end(), t.data.begin(), t.data.end());
            ++rep.textures;
            continue;
        }
        size_t dataLen = 0;
        int levels = 0, w = im.width, h = im.height;
        for (; levels < im.mipLevels; ++levels) {
            size_t s = gx::imageSize(im.format, w, h);
            if (dataLen + s > im.dataCapacity || !inRange(src, im.dataOffset, dataLen + s)) break;
            dataLen += s;
            w = std::max(1, w / 2); h = std::max(1, h / 2);
        }
        levels = std::max(levels, 1);
        if (dataLen == 0) dataLen = gx::imageSize(im.format, im.width, im.height);
        b.tag("TEX0"); b.u32(uint32_t(0x40 + dataLen)); b.u32(1); b.i32(-int32_t(at));
        b.u32(0x40);
        fx.push_back({b.pos(), at, t.name}); b.u32(0);
        b.u32(t.palette ? 1 : 0);
        b.u16(uint32_t(im.width)); b.u16(uint32_t(im.height));
        b.u32(uint32_t(im.format)); b.u32(uint32_t(levels)); b.f32(0); b.f32(float(levels - 1));
        b.u32(0);
        while (b.pos() < at + 0x40) b.u8(0);
        b.d.insert(b.d.end(), src.begin() + long(im.dataOffset), src.begin() + long(im.dataOffset + dataLen));
        ++rep.textures;
    }
    if (anyPalette) {
        size_t pi = 0;
        for (const OutTex& t : texs) {
            if (!t.palette) continue;
            const Image& im = m.images[t.image];
            b.align(0x20);
            size_t at = b.pos();
            setData(b, folderGroup["Palettes(NW4R)"], pi++, at);
            ++sections;
            size_t n = im.palCount;
            b.tag("PLT0"); b.u32(uint32_t(0x40 + n * 2)); b.u32(1); b.i32(-int32_t(at));
            b.u32(0x40);
            fx.push_back({b.pos(), at, t.name}); b.u32(0);
            b.u32(uint32_t(std::max(0, im.palFormat))); b.u16(uint32_t(n)); b.u16(0); b.u32(0);
            while (b.pos() < at + 0x40) b.u8(0);
            if (inRange(src, im.palOffset, n * 2)) b.d.insert(b.d.end(), src.begin() + long(im.palOffset), src.begin() + long(im.palOffset + n * 2));
            else b.zeros(n * 2);
            ++rep.palettes;
        }
    }

    // ======================================================== CHR0
    for (size_t ai = 0; ai < animList.size(); ++ai) {
        const Animation& A = m.anims[animList[ai]];
        int frames = std::max(1, int(std::ceil(A.frameCount - 0.01f)));
        // sample every bone with a track
        std::vector<int> bonesOut;
        std::set<int> animated;
        for (auto& t : A.bones) if (t.bone >= 0) animated.insert(t.bone);
        // with a T-posed MDL0, bones without tracks must still hold their rest pose
        if (opt.tPose) for (size_t q = 0; q < nb; ++q) animated.insert(int(q));
        for (int bi : animated) bonesOut.push_back(bi);
        std::vector<std::vector<std::array<float, 9>>> val(bonesOut.size(), std::vector<std::array<float, 9>>(frames));
        Pose p;
        for (int f = 0; f < frames; ++f) {
            evaluatePose(m, &A, float(f), p);
            for (size_t k = 0; k < bonesOut.size(); ++k) {
                Vec3 s, r, t;
                toEulerDeg(p.local[bonesOut[k]], s, r, t);
                if (f > 0) for (int c = 0; c < 3; ++c) r[c] = nearestAngle(r[c], val[k][f - 1][3 + c]);
                val[k][f] = {s.x, s.y, s.z, r.x, r.y, r.z, t.x, t.y, t.z};
            }
        }
        b.align(0x20);
        size_t at = b.pos();
        setData(b, folderGroup["AnmChr(NW4R)"], ai, at);
        ++sections;
        b.tag("CHR0"); b.u32(0); b.u32(4); b.i32(-int32_t(at));
        b.u32(0x28);
        fx.push_back({b.pos(), at, animNames[animList[ai]]}); b.u32(0);
        b.u32(0);
        b.u16(uint32_t(frames)); b.u16(uint32_t(bonesOut.size()));
        b.u32(A.loop ? 1 : 0); b.u32(0);
        std::vector<std::string> names;
        for (int bi : bonesOut) names.push_back(boneNames[bi]);
        Group g = writeGroup(b, fx, names);
        std::vector<size_t> entryAt;
        for (size_t k = 0; k < bonesOut.size(); ++k) {
            size_t e = b.pos();
            entryAt.push_back(e);
            setData(b, g, k, e);
            fx.push_back({b.pos(), e, names[k]}); b.u32(0);
            b.u32(0);  // code, patched
            b.zeros(9 * 4);
        }
        for (size_t k = 0; k < bonesOut.size(); ++k) {
            size_t e = entryAt[k];
            uint32_t code = 1u | 1u << 22 | 1u << 23 | 1u << 24 | 3u << 25 | 3u << 27 | 3u << 30;
            for (int c = 0; c < 9; ++c) {
                float v0 = val[k][0][c];
                bool fixed = true;
                for (int f = 1; f < frames; ++f) if (std::fabs(val[k][f][c] - v0) > 1e-5f) { fixed = false; break; }
                size_t slot = e + 8 + size_t(c) * 4;
                if (fixed) {
                    code |= 1u << (13 + c);
                    b.putf(slot, c >= 3 && c < 6 ? clean(v0) : v0);
                } else {
                    b.align(4);
                    size_t d = b.pos();
                    b.put32(slot, uint32_t(d - e));
                    std::vector<float> y(frames);
                    for (int f = 0; f < frames; ++f) y[f] = val[k][f][c];
                    writeKeys(b, y, c < 3 ? 1e-4f : c < 6 ? 0.01f : std::max(2e-5f, 1e-4f * length(m.bboxMax - m.bboxMin)));
                }
            }
            b.put32(e + 4, code);
        }
        b.align(4);
        b.put32(at + 4, uint32_t(b.pos() - at));
        ++rep.chr0;
    }

    // ======================================================== PAT0 (texture swaps)
    for (size_t pi = 0; pi < patList.size(); ++pi) {
        const Animation& A = m.anims[patList[pi]];
        int frames = std::max(1, int(std::ceil(A.frameCount - 0.01f)));
        // material -> list of (ref index, keys)
        struct PKey { float frame; int tex, plt; };
        struct Track { int ref; bool palette = false; std::vector<PKey> keys; };
        std::map<int, std::vector<Track>> perMat;
        std::vector<std::string> texFiles, pltFiles;
        auto pltFileIndex = [&](int image) {
            if (!imageTex.count(image) || !texs[imageTex[image]].palette) return -1;
            const std::string& n = texs[imageTex[image]].name;
            auto it = std::find(pltFiles.begin(), pltFiles.end(), n);
            if (it != pltFiles.end()) return int(it - pltFiles.begin());
            pltFiles.push_back(n);
            return int(pltFiles.size()) - 1;
        };
        auto texFileIndex = [&](int image) {
            if (!imageTex.count(image)) return -1;
            const std::string& n = texs[imageTex[image]].name;
            auto it = std::find(texFiles.begin(), texFiles.end(), n);
            if (it != texFiles.end()) return int(it - texFiles.begin());
            texFiles.push_back(n);
            return int(texFiles.size()) - 1;
        };
        for (auto& t : A.texs) {
            if (t.material < 0 || !matIndex.count(t.material)) continue;
            int mo = matIndex[t.material];
            auto lr = mats[mo].layerToRef.find(t.layer);
            if (lr == mats[mo].layerToRef.end()) continue;
            for (auto& [ch, c] : t.curves) {
                if (ch != TC_TIMG) continue;
                Track tr;
                tr.ref = lr->second;
                int last = -2;
                for (int f = 0; f < frames; ++f) {
                    int idx = int(std::floor(c.evaluate(float(f)) + 0.001f));
                    idx = std::clamp(idx, 0, int(t.images.size()) - 1);
                    int img = t.images[idx];
                    int tf = texFileIndex(img);
                    if (tf < 0) continue;
                    int pf = pltFileIndex(img);
                    if (pf >= 0) tr.palette = true;
                    if (tf != last) { tr.keys.push_back({float(f), tf, std::max(0, pf)}); last = tf; }
                }
                if (!tr.keys.empty()) perMat[mo].push_back(tr);
            }
        }
        b.align(0x20);
        size_t at = b.pos();
        setData(b, folderGroup["AnmTexPat(NW4R)"], pi, at);
        ++sections;
        b.tag("PAT0"); b.u32(0); b.u32(3); b.i32(-int32_t(at));
        b.u32(0x38); b.u32(0); b.u32(0); b.u32(0); b.u32(0);
        fx.push_back({b.pos(), at, patNames[pi]}); b.u32(0);
        b.u32(0);
        b.u16(uint32_t(frames)); b.u16(uint32_t(perMat.size())); b.u16(uint32_t(texFiles.size())); b.u16(uint32_t(pltFiles.size()));
        b.u32(A.loop ? 1 : 0);
        std::vector<std::string> names;
        for (auto& [mo, trs] : perMat) names.push_back(mats[mo].name);
        Group g = writeGroup(b, fx, names);
        std::vector<size_t> eAt;
        size_t k = 0;
        for (auto& [mo, trs] : perMat) {
            size_t e = b.pos();
            eAt.push_back(e);
            setData(b, g, k++, e);
            fx.push_back({b.pos(), e, mats[mo].name}); b.u32(0);
            uint32_t flags = 0;
            for (auto& tr : trs) flags |= (tr.palette ? 0xDu : 0x5u) << (tr.ref * 4);  // enabled | has texture | has palette
            b.u32(flags);
            for (size_t i = 0; i < trs.size(); ++i) b.u32(0);
        }
        k = 0;
        for (auto& [mo, trs] : perMat) {
            size_t e = eAt[k++];
            // offsets are stored in ascending texture-ref order
            std::vector<const Track*> sorted;
            for (auto& tr : trs) sorted.push_back(&tr);
            std::sort(sorted.begin(), sorted.end(), [](const Track* a, const Track* c) { return a->ref < c->ref; });
            for (size_t i = 0; i < sorted.size(); ++i) {
                size_t d = b.pos();
                b.put32(e + 8 + i * 4, uint32_t(d - e));
                const Track& tr = *sorted[i];
                b.u16(uint32_t(tr.keys.size())); b.u16(0);
                float lastKey = tr.keys.back().frame;
                b.f32(lastKey > 0 ? 1.f / lastKey : 0.f);
                for (auto& k2 : tr.keys) { b.f32(k2.frame); b.u16(uint32_t(k2.tex)); b.u16(uint32_t(k2.plt)); }
            }
        }
        // texture name table + runtime pointer table
        size_t texTable = b.pos();
        for (size_t i = 0; i < texFiles.size(); ++i) { fx.push_back({b.pos(), texTable, texFiles[i]}); b.u32(0); }
        size_t pltTable = b.pos();
        for (size_t i = 0; i < pltFiles.size(); ++i) { fx.push_back({b.pos(), pltTable, pltFiles[i]}); b.u32(0); }
        size_t texPtr = b.pos();
        for (size_t i = 0; i < texFiles.size(); ++i) b.u32(0);
        size_t pltPtr = b.pos();
        for (size_t i = 0; i < pltFiles.size(); ++i) b.u32(0);
        b.put32(at + 0x14, uint32_t(texTable - at));
        b.put32(at + 0x18, uint32_t(pltTable - at));
        b.put32(at + 0x1C, uint32_t(texPtr - at));
        b.put32(at + 0x20, uint32_t(pltPtr - at));
        b.put32(at + 4, uint32_t(b.pos() - at));
        ++rep.pat0;
    }

    // ======================================================== SRT0 / CLR0 / VIS0 / SHP0
    auto commonHeader = [&](const char* tag, int version, size_t at) { b.tag(tag); b.u32(0); b.u32(uint32_t(version)); b.i32(-int32_t(at)); };
    size_t srtIdx = 0, clrIdx = 0, visIdx = 0, shpIdx = 0;
    for (const AnimExtra& X : extras) {
        const Animation& A = m.anims[X.anim];
        int F = X.frames;
        const std::string& nm = animNames[X.anim];
        // ---------------------------------------------------- SRT0 v4
        if (!X.srt.empty()) {
            b.align(0x20);
            size_t at = b.pos();
            setData(b, folderGroup["AnmTexSrt(NW4R)"], srtIdx++, at);
            ++sections;
            std::map<int, std::vector<const SrtTrack*>> perMat;
            for (auto& t : X.srt) perMat[t.mat].push_back(&t);
            commonHeader("SRT0", 4, at);
            b.u32(0x28);
            fx.push_back({b.pos(), at, nm}); b.u32(0);
            b.u32(0);
            b.u16(uint32_t(F)); b.u16(uint32_t(perMat.size()));
            b.u32(0);  // matrix mode: Maya (the MDL0's texture matrix mode)
            b.u32(A.loop ? 1 : 0);
            std::vector<std::string> names;
            for (auto& [mo, v] : perMat) names.push_back(mats[mo].name);
            Group g = writeGroup(b, fx, names);
            size_t gi = 0;
            for (auto& [mo, tracks] : perMat) {
                std::sort(tracks.begin(), tracks.end(), [](const SrtTrack* a, const SrtTrack* c) { return a->ref < c->ref; });
                size_t e = b.pos();
                setData(b, g, gi++, e);
                fx.push_back({b.pos(), e, mats[mo].name}); b.u32(0);
                uint32_t bits = 0;
                for (auto* t : tracks) bits |= 1u << t->ref;
                b.u32(bits); b.u32(0);
                size_t offs = b.pos();
                b.zeros(4 * tracks.size());
                for (size_t ti = 0; ti < tracks.size(); ++ti) {
                    const SrtTrack& t = *tracks[ti];
                    size_t te = b.pos();
                    b.put32(offs + 4 * ti, uint32_t(te - e));
                    auto allEq = [&](int k, float v, float eps) { for (float x : t.v[k]) if (std::fabs(x - v) > eps) return false; return true; };
                    bool noScale = allEq(0, 1, 1e-5f) && allEq(1, 1, 1e-5f), noRot = allEq(2, 0, 1e-3f), noTrans = allEq(3, 0, 1e-6f) && allEq(4, 0, 1e-6f);
                    std::vector<int> comps;
                    if (!noScale) { comps.push_back(0); comps.push_back(1); }
                    if (!noRot) comps.push_back(2);
                    if (!noTrans) { comps.push_back(3); comps.push_back(4); }
                    uint32_t code = 1u | (noScale ? 2u : 0) | (noRot ? 4u : 0) | (noTrans ? 8u : 0);
                    b.u32(0);
                    size_t slots = b.pos();
                    b.zeros(4 * comps.size());
                    for (size_t ci = 0; ci < comps.size(); ++ci) {
                        int k = comps[ci];
                        size_t slot = slots + 4 * ci;
                        float eps = k == 2 ? 1e-3f : 1e-6f;
                        if (constantTrack(t.v[k], eps)) {
                            code |= 1u << (5 + k);
                            b.putf(slot, t.v[k][0]);
                        } else {
                            b.align(4);
                            b.put32(slot, uint32_t(b.pos() - slot));  // relative to the slot itself
                            writeKeys(b, t.v[k], k == 2 ? 0.01f : 1e-5f);
                        }
                    }
                    b.put32(te, code);
                }
            }
            b.align(4);
            b.put32(at + 4, uint32_t(b.pos() - at));
            ++rep.srt0;
        }
        // ---------------------------------------------------- CLR0 v3
        if (!X.clr.empty()) {
            b.align(0x20);
            size_t at = b.pos();
            setData(b, folderGroup["AnmClr(NW4R)"], clrIdx++, at);
            ++sections;
            std::map<int, std::vector<const ClrTrack*>> perMat;
            for (auto& t : X.clr) perMat[t.mat].push_back(&t);
            commonHeader("CLR0", 3, at);
            b.u32(0x24);
            fx.push_back({b.pos(), at, nm}); b.u32(0);
            b.u32(0);
            b.u16(uint32_t(F)); b.u16(uint32_t(perMat.size()));
            b.u32(A.loop ? 1 : 0);
            std::vector<std::string> names;
            for (auto& [mo, v] : perMat) names.push_back(mats[mo].name);
            Group g = writeGroup(b, fx, names);
            size_t gi = 0;
            std::vector<std::pair<size_t, const ClrTrack*>> arrays;  // (data field position, track)
            for (auto& [mo, tracks] : perMat) {
                std::sort(tracks.begin(), tracks.end(), [](const ClrTrack* a, const ClrTrack* c) { return a->target < c->target; });
                size_t e = b.pos();
                setData(b, g, gi++, e);
                fx.push_back({b.pos(), e, mats[mo].name}); b.u32(0);
                uint32_t flags = 0;
                for (auto* t : tracks) flags |= (t->constant ? 3u : 1u) << (2 * t->target);
                b.u32(flags);
                for (auto* t : tracks) {
                    b.u32(t->mask);
                    if (t->constant) b.u32(t->col[0]);
                    else { arrays.push_back({b.pos(), t}); b.u32(0); }
                }
            }
            for (auto& [field, t] : arrays) {
                b.put32(field, uint32_t(b.pos() - field));  // relative to the data field
                for (uint32_t c : t->col) b.u32(c);
            }
            b.align(4);
            b.put32(at + 4, uint32_t(b.pos() - at));
            ++rep.clr0;
        }
        // ---------------------------------------------------- VIS0 v3
        if (!X.vis.empty()) {
            b.align(0x20);
            size_t at = b.pos();
            setData(b, folderGroup["AnmVis(NW4R)"], visIdx++, at);
            ++sections;
            commonHeader("VIS0", 3, at);
            b.u32(0x24);
            fx.push_back({b.pos(), at, nm}); b.u32(0);
            b.u32(0);
            b.u16(uint32_t(F)); b.u16(uint32_t(X.vis.size()));
            b.u32(A.loop ? 1 : 0);
            std::vector<std::string> names;
            for (auto& t : X.vis) names.push_back(boneNames[t.bone]);
            Group g = writeGroup(b, fx, names);
            for (size_t i = 0; i < X.vis.size(); ++i) {
                const VisTrack& t = X.vis[i];
                size_t e = b.pos();
                setData(b, g, i, e);
                fx.push_back({b.pos(), e, names[i]}); b.u32(0);
                bool constant = true;
                for (bool o : t.on) constant &= o == t.on[0];
                if (constant) { b.u32(2u | (t.on[0] ? 1u : 0u)); continue; }
                b.u32(0);
                size_t bytes = alignUp(size_t(F), 32) / 8;
                std::vector<uint8_t> bits(bytes, 0);
                for (int f = 0; f < F; ++f) if (t.on[f]) bits[f >> 3] |= uint8_t(0x80 >> (f & 7));
                for (uint8_t v : bits) b.u8(v);
            }
            b.align(4);
            b.put32(at + 4, uint32_t(b.pos() - at));
            ++rep.vis0;
        }
        // ---------------------------------------------------- SHP0 v3
        if (!X.shp.empty()) {
            b.align(0x20);
            size_t at = b.pos();
            setData(b, folderGroup["AnmShp(NW4R)"], shpIdx++, at);
            ++sections;
            std::vector<std::string> strings;  // entry name, then its targets, per entry
            for (auto& t : X.shp) {
                strings.push_back(objs[t.obj].vtxName);
                for (size_t k = 0; k < t.w.size(); ++k) strings.push_back(vtxNames[morphVtx[t.obj][k]]);
            }
            commonHeader("SHP0", 3, at);
            b.u32(0x28);
            size_t listOff = b.pos(); b.u32(0);
            fx.push_back({b.pos(), at, nm}); b.u32(0);
            b.u32(0);
            b.u16(uint32_t(F)); b.u16(uint32_t(strings.size()));
            b.u32(A.loop ? 1 : 0);
            std::vector<std::string> names;
            for (auto& t : X.shp) names.push_back(objs[t.obj].vtxName);
            Group g = writeGroup(b, fx, names);
            float recip = 1.f / float(std::max(1, F + (A.loop ? 1 : 0) - 1));
            size_t si = 0;
            for (size_t i = 0; i < X.shp.size(); ++i) {
                const ShpTrack& t = X.shp[i];
                size_t n = t.w.size();
                size_t e = b.pos();
                setData(b, g, i, e);
                b.u32(objs[t.obj].morphNrm.empty() ? 3u : 7u);  // enabled, update vertices (+ normals)
                fx.push_back({b.pos(), e, names[i]}); b.u32(0);
                b.u16(uint32_t(si)); b.u16(uint32_t(n));
                size_t fixedAt = b.pos(); b.u32(0);
                b.u32(uint32_t(0x14 + 4 * n));
                size_t offs = b.pos();
                b.zeros(4 * n);
                for (size_t k = 0; k < n; ++k) b.u16(uint32_t(si + 1 + k));
                si += 1 + n;
                b.align(4);
                uint32_t fixedFlags = 0;
                for (size_t k = 0; k < n; ++k) {
                    size_t slot = offs + 4 * k;
                    if (constantTrack(t.w[k], 1e-6f)) { fixedFlags |= 1u << k; b.putf(slot, t.w[k][0]); continue; }
                    b.put32(slot, uint32_t(b.pos() - slot));  // relative to the slot
                    writeKeys(b, t.w[k], 1e-4f, recip);
                }
                b.put32(fixedAt, fixedFlags);
            }
            b.align(4);
            size_t list = b.pos();
            b.put32(listOff, uint32_t(list - at));
            for (auto& sname : strings) { fx.push_back({b.pos(), list, sname}); b.u32(0); }  // relative to the list
            b.put32(at + 4, uint32_t(b.pos() - at));
            ++rep.shp0;
        }
    }

    if (parts) {
        parts->modelName = modelName;
        for (auto& [img, ti] : imageTex) parts->texImages[texs[size_t(ti)].name].push_back(img);
        for (const std::string& fn : folders) {
            const Group& g = folderGroup[fn];
            for (size_t i = 0; i < g.names.size(); ++i) {
                size_t at = g.at + size_t(int32_t(rd32(b.d, g.dataPos(i))));
                size_t size = rd32(b.d, at + 4);
                SubFile sf;
                sf.folder = fn;
                sf.name = g.names[i];
                sf.data.assign(b.d.begin() + long(at), b.d.begin() + long(at + size));
                wr32(sf.data, 0x0C, 0);
                for (const StrFix& f : fx)
                    if (f.base >= at && f.base < at + size && f.pos >= at && f.pos < at + size) sf.fx.push_back({f.pos - at, f.base - at, f.s});
                parts->files.push_back(std::move(sf));
            }
        }
        return rep;
    }

    // ======================================================== strings
    b.align(4);
    std::map<std::string, size_t> strAt;
    std::set<std::string> all;
    for (auto& f : fx) all.insert(f.s);
    for (const std::string& s : all) {
        b.u32(uint32_t(s.size()));
        strAt[s] = b.pos();
        for (char c : s) b.u8(uint8_t(c));
        b.u8(0);
        b.align(4);
    }
    for (auto& f : fx) b.put32(f.pos, uint32_t(int32_t(strAt[f.s]) - int32_t(f.base)));
    b.align(0x20);
    b.put32(8, uint32_t(b.pos()));
    b.put16(14, uint32_t(sections));
    writeFile(path, b.d);
    return rep;
}

// Writes subfiles into one BRRES: root folders in the usual order, each folder's
// entries, the subfiles, then the shared string pool.
Bytes assembleBrres(const std::vector<SubFile>& files) {
    static const char* order[] = {"3DModels(NW4R)", "Textures(NW4R)", "Palettes(NW4R)", "AnmChr(NW4R)", "AnmClr(NW4R)",
                                  "AnmTexSrt(NW4R)", "AnmTexPat(NW4R)", "AnmShp(NW4R)", "AnmVis(NW4R)"};
    std::vector<std::string> folders;
    std::map<std::string, std::vector<size_t>> inFolder;
    for (size_t i = 0; i < files.size(); ++i) inFolder[files[i].folder].push_back(i);
    for (const char* f : order) if (inFolder.count(f)) folders.push_back(f);
    for (auto& [f, v] : inFolder) if (std::find(folders.begin(), folders.end(), f) == folders.end()) folders.push_back(f);
    Buf b;
    std::vector<StrFix> fx;
    b.tag("bres"); b.u16(0xFEFF); b.u16(0); b.u32(0); b.u16(0x10); b.u16(0);
    size_t rootAt = b.pos();
    b.tag("root"); b.u32(0);
    Group master = writeGroup(b, fx, folders);
    std::map<std::string, Group> groups;
    for (size_t f = 0; f < folders.size(); ++f) {
        setData(b, master, f, b.pos());
        std::vector<std::string> names;
        for (size_t i : inFolder[folders[f]]) names.push_back(files[i].name);
        groups[folders[f]] = writeGroup(b, fx, names);
    }
    b.put32(rootAt + 4, uint32_t(b.pos() - rootAt));
    int sections = 1;
    for (const std::string& fn : folders) {
        const auto& idx = inFolder[fn];
        for (size_t k = 0; k < idx.size(); ++k) {
            const SubFile& sf = files[idx[k]];
            b.align(0x20);
            size_t at = b.pos();
            setData(b, groups[fn], k, at);
            b.d.insert(b.d.end(), sf.data.begin(), sf.data.end());
            b.put32(at + 0x0C, uint32_t(-int32_t(at)));
            for (const StrFix& f : sf.fx) fx.push_back({f.pos + at, f.base + at, f.s});
            ++sections;
        }
    }
    b.align(4);
    std::map<std::string, size_t> strAt;
    std::set<std::string> all;
    for (auto& f : fx) all.insert(f.s);
    for (const std::string& str : all) {
        b.u32(uint32_t(str.size()));
        strAt[str] = b.pos();
        for (char c : str) b.u8(uint8_t(c));
        b.u8(0);
        b.align(4);
    }
    for (auto& f : fx) b.put32(f.pos, uint32_t(int32_t(strAt[f.s]) - int32_t(f.base)));
    b.align(0x20);
    b.put32(8, uint32_t(b.pos()));
    b.put16(14, uint32_t(sections));
    return b.d;
}

}  // namespace

std::vector<Tex0File> exportTex0Files(const Model& m, const Bytes& src, const BrresOptions& opt) {
    Parts P;
    BrresOptions o = opt;
    o.chr0 = o.srt0 = o.clr0 = o.vis0 = o.shp0 = o.texturePatterns = false;
    o.mergeDuplicateTextures = false;  // one file per image
    exportBrresImpl(m, src, "", o, &P);
    std::vector<Tex0File> out;
    for (const SubFile& f : P.files) {
        bool tex = f.folder == "Textures(NW4R)", pal = f.folder == "Palettes(NW4R)";
        if (!tex && !pal) continue;
        // A standalone NW4R subfile as BrawlBox / BrawlCrate export and import it: the
        // subfile (offset to the BRRES header 0), then its own string table (u32 length,
        // text, NUL, padded to 4) that the name offsets point into.
        Buf b;
        b.d = f.data;
        b.put32(0x0C, 0);
        b.align(4);
        std::map<std::string, size_t> at;
        for (const StrFix& x : f.fx)
            if (!at.count(x.s)) {
                b.u32(uint32_t(x.s.size()));
                at[x.s] = b.pos();
                for (char c : x.s) b.u8(uint8_t(c));
                b.u8(0);
                b.align(4);
            }
        for (const StrFix& x : f.fx) b.put32(x.pos, uint32_t(int32_t(at[x.s]) - int32_t(x.base)));
        Tex0File t;
        t.name = f.name;
        t.extension = tex ? ".tex0" : ".plt0";
        t.images = P.texImages.count(f.name) ? P.texImages[f.name] : std::vector<int>();
        t.data = std::move(b.d);
        out.push_back(std::move(t));
    }
    return out;
}

BrresReport exportBrresMulti(const std::vector<BrresModel>& models, const std::string& path, const BrresOptions& opt) {
    if (models.empty()) throw std::runtime_error("no models to export");
    BrresReport total;
    total.models = 0;
    std::vector<SubFile> out;
    std::set<std::string> names;  // folder + name in use
    // first model's textures / palettes by content, so a later model reuses identical ones
    std::map<Bytes, std::string> texByContent;
    std::vector<Parts> all(models.size());
    for (size_t mi = 0; mi < models.size(); ++mi) {
        BrresOptions o = opt;
        o.modelName = models[mi].name;
        BrresReport r = exportBrresImpl(*models[mi].model, *models[mi].src, path, o, &all[mi]);
        Parts& P = all[mi];
        // textures: content = TEX0 (+ PLT0 of the same name)
        std::map<std::string, Bytes> content;
        for (auto& f : P.files)
            if (f.folder == "Textures(NW4R)" || f.folder == "Palettes(NW4R)") {
                Bytes& c = content[f.name];
                c.insert(c.end(), f.data.begin(), f.data.end());
            }
        std::map<std::string, std::string> rename;  // this model's texture name -> name in the file
        std::set<std::string> dropTex;
        for (auto& [nm, c] : content) {
            auto it = texByContent.find(c);
            if (it != texByContent.end()) { rename[nm] = it->second; dropTex.insert(nm); continue; }
            std::string use = nm;
            for (int k = 1; names.count("Textures(NW4R)/" + use) || names.count("Palettes(NW4R)/" + use); ++k)
                use = nm + "_" + std::to_string(mi) + (k > 1 ? "_" + std::to_string(k) : "");
            if (use != nm) rename[nm] = use;
            texByContent[c] = use;
        }
        // animations: a later model's animation is kept only if it differs from the
        // first model's animation of the same name (the skeleton and material names are
        // shared, so the first model's animations already play on it)
        auto animKey = [&](const Parts& Q, const SubFile& f) {
            std::string n = f.name;
            if (n.compare(0, Q.modelName.size(), Q.modelName) == 0) n = n.substr(Q.modelName.size());
            return f.folder + "/" + n;
        };
        std::map<std::string, const SubFile*> firstAnims;
        if (mi > 0)
            for (auto& f : all[0].files)
                if (f.folder.rfind("Anm", 0) == 0) firstAnims[animKey(all[0], f)] = &f;
        for (auto& f : P.files) {
            bool isTex = f.folder == "Textures(NW4R)" || f.folder == "Palettes(NW4R)";
            if (isTex && dropTex.count(f.name)) continue;
            if (mi > 0 && f.folder.rfind("Anm", 0) == 0) {
                auto it = firstAnims.find(animKey(P, f));
                if (it != firstAnims.end() && it->second->data == f.data) continue;
            }
            SubFile g = f;
            for (StrFix& s : g.fx) {
                auto it = rename.find(s.s);
                if (it != rename.end()) s.s = it->second;
            }
            if (isTex && rename.count(g.name)) g.name = rename[g.name];
            if (!names.insert(g.folder + "/" + g.name).second) {
                std::string base = g.name;
                for (int k = 2; !names.insert(g.folder + "/" + g.name).second; ++k) g.name = base + "_" + std::to_string(k);
                for (StrFix& s : g.fx) if (s.s == base) s.s = g.name;
            }
            if (g.folder == "Textures(NW4R)") ++total.textures;
            else if (g.folder == "Palettes(NW4R)") ++total.palettes;
            else if (g.folder == "AnmChr(NW4R)") ++total.chr0;
            else if (g.folder == "AnmTexSrt(NW4R)") ++total.srt0;
            else if (g.folder == "AnmTexPat(NW4R)") ++total.pat0;
            else if (g.folder == "AnmClr(NW4R)") ++total.clr0;
            else if (g.folder == "AnmVis(NW4R)") ++total.vis0;
            else if (g.folder == "AnmShp(NW4R)") ++total.shp0;
            out.push_back(std::move(g));
        }
        total.bones = std::max(total.bones, r.bones);
        total.objects += r.objects;
        total.materials += r.materials;
        total.shaders += r.shaders;
        total.triangles += r.triangles;
        total.facepoints += r.facepoints;
        total.strips += r.strips;
        total.weldedVertices += r.weldedVertices;
        total.degenerateRemoved += r.degenerateRemoved;
        total.duplicateTextures += r.duplicateTextures;
        total.brightenedStages += r.brightenedStages;
        total.extraUvLayers += r.extraUvLayers;
        total.foldedUvs += r.foldedUvs;
        total.optimizedTextures += r.optimizedTextures;
        total.texturesKept += r.texturesKept;
        total.textureBytesBefore += r.textureBytesBefore;
        total.textureBytesAfter += r.textureBytesAfter;
        total.maxStages = std::max(total.maxStages, r.maxStages);
        for (auto& w : r.warnings) total.warnings.push_back(models[mi].name + ": " + w);
        ++total.models;  // starts at 0 below
    }
    writeFile(path, assembleBrres(out));
    return total;
}

}  // namespace fv
