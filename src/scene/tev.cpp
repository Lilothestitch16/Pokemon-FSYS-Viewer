#include "tev.h"

#include <algorithm>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <sstream>

namespace fv::tev {

namespace {

// sysdolphin render-mode bits (mobj.h)
constexpr uint32_t RENDER_CONSTANT = 1 << 0, RENDER_VERTEX = 1 << 1, RENDER_DIFFUSE = 1 << 2,
                   RENDER_SPECULAR = 1 << 3, RENDER_TOON = 1 << 12;
// TOBJ lightmap bits (tobj.h)
constexpr uint32_t LM_DIFFUSE = 1 << 4, LM_SPECULAR = 1 << 5, LM_AMBIENT = 1 << 6, LM_EXT = 1 << 7;
constexpr uint32_t TEV_ACTIVE_COLOR = 1u << 30, TEV_ACTIVE_ALPHA = 1u << 31;

enum { GX_TEV_ADD = 0, GX_TEV_SUB = 1 };

struct Builder {
    Program p;
    const Material& mat;
    std::map<std::pair<int, int>, int> constIdx;

    explicit Builder(const Material& m) : mat(m) {}

    int stage(const std::string& comment = {}) {
        Stage s;
        s.comment = comment;
        p.stages.push_back(s);
        return int(p.stages.size()) - 1;
    }
    int cnst(ConstId id, int layer = -1) {
        auto key = std::make_pair(int(id), layer);
        auto it = constIdx.find(key);
        if (it != constIdx.end()) return it->second;
        Const c;
        c.id = id;
        c.layer = layer;
        c.scalar = id == ConstId::MatAlpha || id == ConstId::LayerBlend || id == ConstId::KonstR ||
                   id == ConstId::KonstG || id == ConstId::KonstB || id == ConstId::KonstA ||
                   id == ConstId::Reg0A || id == ConstId::Reg1A || id == ConstId::One;
        p.consts.push_back(c);
        int idx = int(p.consts.size()) - 1;
        constIdx[key] = idx;
        return idx;
    }
    Stage& S(int i) { return p.stages[i]; }

    static In zero() { return {}; }
    static In one() { return {Sel::One, Src::Zero, -1}; }
    static In half() { return {Sel::Half, Src::Zero, -1}; }
    static In rgb(int node) { return {Sel::RGB, Src::Node, node}; }
    static In alpha(int node) { return {Sel::A, Src::Node, node}; }
    static In texc() { return {Sel::RGB, Src::Tex, -1}; }
    static In texa() { return {Sel::A, Src::Tex, -1}; }
    static In rasc() { return {Sel::RGB, Src::Ras, -1}; }
    static In rasa() { return {Sel::A, Src::Ras, -1}; }
    In crgb(int c) { return {Sel::RGB, Src::Const, c}; }
    In cx(int c) { return {Sel::X, Src::Const, c}; }

    void colorOp(int s, int op, int bias, int scale, bool clamp) {
        S(s).cop = op; S(s).cbias = bias; S(s).cscale = scale; S(s).cclamp = clamp; S(s).colorSet = true;
    }
    void colorIn(int s, In a, In b, In c, In d) {
        S(s).c[0] = a; S(s).c[1] = b; S(s).c[2] = c; S(s).c[3] = d; S(s).colorSet = true;
    }
    void alphaOp(int s, int op, int bias, int scale, bool clamp) {
        S(s).aop = op; S(s).abias = bias; S(s).ascale = scale; S(s).aclamp = clamp; S(s).alphaSet = true;
    }
    void alphaIn(int s, In a, In b, In c, In d) {
        S(s).a[0] = a; S(s).a[1] = b; S(s).a[2] = c; S(s).a[3] = d; S(s).alphaSet = true;
    }
    void addColor(int s, In a, In b, In c, In d) { colorOp(s, GX_TEV_ADD, 0, 0, true); colorIn(s, a, b, c, d); }
    void addAlpha(int s, In a, In b, In c, In d) { alphaOp(s, GX_TEV_ADD, 0, 0, true); alphaIn(s, a, b, c, d); }

    // ---- port of MakeColorGenTExp (tobj.c) ----
    void makeColorGen(int layer, In& cSrc, In& aSrc) {
        const TevStage& t = mat.layers[layer].tev;
        int e0 = stage("TOBJ TEV stage (layer " + std::to_string(layer) + ")");
        S(e0).tex = layer;
        if (t.active & TEV_ACTIVE_COLOR) {
            int codes[4] = {t.ca, t.cb, t.cc, t.cd};
            In in[4];
            for (int i = 0; i < 4; ++i) {
                switch (codes[i]) {
                    case 15: in[i] = zero(); break;                       // GX_CC_ZERO
                    case 12: in[i] = one(); break;                        // GX_CC_ONE
                    case 13: in[i] = half(); break;                       // GX_CC_HALF
                    case 8: in[i] = texc(); break;                        // GX_CC_TEXC
                    case 9: in[i] = texa(); break;                        // GX_CC_TEXA
                    case 0x80: in[i] = crgb(cnst(ConstId::Konst, layer)); break;
                    case 0x81: in[i] = cx(cnst(ConstId::KonstR, layer)); break;
                    case 0x82: in[i] = cx(cnst(ConstId::KonstG, layer)); break;
                    case 0x83: in[i] = cx(cnst(ConstId::KonstB, layer)); break;
                    case 0x84: in[i] = cx(cnst(ConstId::KonstA, layer)); break;
                    case 0x85: in[i] = crgb(cnst(ConstId::Reg0, layer)); break;
                    case 0x86: in[i] = cx(cnst(ConstId::Reg0A, layer)); break;
                    case 0x87: in[i] = crgb(cnst(ConstId::Reg1, layer)); break;
                    case 0x88: in[i] = cx(cnst(ConstId::Reg1A, layer)); break;
                    default: in[i] = zero(); p.notes.push_back("unknown TEV colour input"); break;
                }
            }
            colorOp(e0, t.colorOp, t.colorBias, t.colorScale, t.colorClamp != 0);
            colorIn(e0, in[0], in[1], in[2], in[3]);
            cSrc = rgb(e0);
        }
        if (t.active & TEV_ACTIVE_ALPHA) {
            int codes[4] = {t.aa, t.ab, t.ac, t.ad};
            In in[4];
            for (int i = 0; i < 4; ++i) {
                switch (codes[i]) {
                    case 7: in[i] = zero(); break;                        // GX_CA_ZERO
                    case 4: in[i] = texa(); break;                        // GX_CA_TEXA
                    case 0x40: in[i] = cx(cnst(ConstId::KonstR, layer)); break;
                    case 0x41: in[i] = cx(cnst(ConstId::KonstG, layer)); break;
                    case 0x42: in[i] = cx(cnst(ConstId::KonstB, layer)); break;
                    case 0x43: in[i] = cx(cnst(ConstId::KonstA, layer)); break;
                    case 0x44: in[i] = cx(cnst(ConstId::Reg0A, layer)); break;
                    case 0x45: in[i] = cx(cnst(ConstId::Reg1A, layer)); break;
                    default: in[i] = zero(); p.notes.push_back("unknown TEV alpha input"); break;
                }
            }
            alphaOp(e0, t.alphaOp, t.alphaBias, t.alphaScale, t.alphaClamp != 0);
            alphaIn(e0, in[0], in[1], in[2], in[3]);
            aSrc = alpha(e0);
        }
    }

    // ---- port of TObjMakeTExp (tobj.c) ----
    void makeTexp(int layer, uint32_t lightmap, uint32_t done, int& c, int& a) {
        const TexLayer& L = mat.layers[layer];
        bool repeat = (done & L.flags & (LM_DIFFUSE | LM_SPECULAR | LM_AMBIENT | LM_EXT)) != 0;
        In cSrc = texc(), aSrc = texa();
        static const char* lmName[] = {"", "DIFFUSE"};
        (void)lmName;
        std::string lm = lightmap & LM_SPECULAR ? "SPECULAR" : lightmap & LM_EXT ? "EXT" : "DIFFUSE|AMBIENT";
        static const char* cmName[] = {"NONE", "ALPHA_MASK", "RGB_MASK", "BLEND", "MODULATE", "REPLACE", "PASS", "ADD", "SUB"};
        static const char* amName[] = {"NONE", "ALPHA_MASK", "BLEND", "MODULATE", "REPLACE", "PASS", "ADD", "SUB"};
        int e0 = stage("layer " + std::to_string(layer) + " lightmap " + lm + ", colormap " +
                       (L.colorOp >= 0 && L.colorOp < 9 ? cmName[L.colorOp] : "?") +
                       (repeat ? "" : std::string(", alphamap ") + (L.alphaOp >= 0 && L.alphaOp < 8 ? amName[L.alphaOp] : "?")));
        if (L.hasTev && (L.tev.active & (TEV_ACTIVE_COLOR | TEV_ACTIVE_ALPHA))) makeColorGen(layer, cSrc, aSrc);
        S(e0).tex = layer;
        In cSel = cSrc;              // c_sel/c_src pair
        In aSel = aSrc;
        In aAsColor = aSrc;          // "a_sel, a_src" used in colour context
        switch (L.colorOp) {
            case COP_ALPHA_MASK: addColor(e0, rgb(c), cSel, aAsColor, zero()); break;
            case COP_RGB_MASK: addColor(e0, rgb(c), cSel, cSel, zero()); break;
            case COP_BLEND: addColor(e0, rgb(c), cSel, cx(cnst(ConstId::LayerBlend, layer)), zero()); break;
            case COP_MODULATE: addColor(e0, zero(), rgb(c), cSel, zero()); break;
            case COP_REPLACE: addColor(e0, zero(), zero(), zero(), cSel); break;
            case COP_ADD: addColor(e0, cSel, zero(), zero(), rgb(c)); break;
            case COP_SUB: colorOp(e0, GX_TEV_SUB, 0, 0, true); colorIn(e0, cSel, zero(), zero(), rgb(c)); break;
            case COP_NONE: case COP_PASS: default: addColor(e0, zero(), zero(), zero(), rgb(c)); break;
        }
        c = e0;
        if (!repeat) {
            switch (L.alphaOp) {
                case AOP_ALPHA_MASK: addAlpha(e0, alpha(a), aSel, aSel, zero()); break;
                case AOP_BLEND: addAlpha(e0, alpha(a), aSel, cx(cnst(ConstId::LayerBlend, layer)), zero()); break;
                case AOP_MODULATE: addAlpha(e0, zero(), alpha(a), aSel, zero()); break;
                case AOP_REPLACE: addAlpha(e0, zero(), zero(), zero(), aSel); break;
                case AOP_ADD: addAlpha(e0, aSel, zero(), zero(), alpha(a)); break;
                case AOP_SUB: alphaOp(e0, GX_TEV_SUB, 0, 0, true); alphaIn(e0, aSel, zero(), zero(), alpha(a)); break;
                case AOP_NONE: case AOP_PASS: default: addAlpha(e0, zero(), zero(), zero(), alpha(a)); break;
            }
            a = e0;
        }
    }
};

bool layerUsable(const TexLayer& L) { return L.image >= 0 && L.texMapId != 0xFF; }

void finish(Program& p) {
    // dependency order of the stages reachable from the root
    std::vector<int> state(p.stages.size(), 0);
    std::function<void(int)> visit = [&](int s) {
        if (s < 0 || state[s]) return;
        state[s] = 1;
        for (const In& in : p.stages[s].c) if (in.src == Src::Node) visit(in.idx);
        for (const In& in : p.stages[s].a) if (in.src == Src::Node) visit(in.idx);
        p.order.push_back(s);
    };
    visit(p.root);
    // texgens for every sampled layer
    std::vector<int> seen;
    for (int s : p.order) {
        const Stage& st = p.stages[s];
        if (st.ras == 1) p.usesRas1 = true;
        bool usesTex = false;
        for (const In& in : st.c) usesTex |= in.src == Src::Tex;
        for (const In& in : st.a) usesTex |= in.src == Src::Tex;
        if (st.tex >= 0 && usesTex && std::find(seen.begin(), seen.end(), st.tex) == seen.end()) seen.push_back(st.tex);
    }
    for (auto& g : p.texgens)
        if (std::find(seen.begin(), seen.end(), g.layer) == seen.end()) g.layer = -1;
    p.texgens.erase(std::remove_if(p.texgens.begin(), p.texgens.end(), [](const TexGen& g) { return g.layer < 0; }), p.texgens.end());
}

}  // namespace

// ============================================================ HSD (sysdolphin)
Program buildHsd(const Model& m, const Material& mat) {
    Builder b(mat);
    Program& p = b.p;
    p.engine = "sysdolphin MObjMakeTExp (Colosseum / XD)";
    uint32_t rm = mat.renderFlags;
    int toon = -1;
    for (size_t l = 0; l < mat.layers.size(); ++l)
        if (layerUsable(mat.layers[l]) && mat.layers[l].coordType == COORD_TOON) toon = int(l);
    for (size_t l = 0; l < mat.layers.size(); ++l) {
        const TexLayer& L = mat.layers[l];
        if (!layerUsable(L)) continue;
        TexGen g;
        g.layer = int(l);
        g.uvSet = L.uvSet;
        g.kind = L.coordType == COORD_REFLECTION ? CoordKind::Reflection
               : L.coordType == COORD_HIGHLIGHT ? CoordKind::Highlight
               : L.coordType == COORD_TOON ? CoordKind::Toon : CoordKind::UV;
        p.texgens.push_back(g);
    }
    // rasterised colour channel COLOR0A0 (HSD_SetupChannelMode)
    if ((rm & RENDER_VERTEX) && (rm & RENDER_DIFFUSE)) p.ras0 = RasMode::VertexLit;
    else if (rm & RENDER_VERTEX) p.ras0 = RasMode::Vertex;
    else if (rm & RENDER_DIFFUSE) p.ras0 = RasMode::Lit;
    else p.ras0 = RasMode::White;
    int alphaMode = (rm >> 13) & 3;
    p.ras0VertexAlpha = alphaMode == 2 || alphaMode == 3;

    int diff, alpha;
    if (rm & RENDER_VERTEX) {
        int e = b.stage("base colour: vertex colour (RENDER_VERTEX)");
        b.S(e).ras = 0;
        b.addColor(e, b.zero(), b.zero(), b.zero(), b.rasc());
        b.addAlpha(e, b.zero(), b.zero(), b.zero(), b.rasa());
        diff = alpha = e;
    } else {
        int dc = b.cnst(ConstId::MatDiffuse), ac = b.cnst(ConstId::MatAlpha);
        int e = b.stage("base colour: material diffuse, material alpha");
        b.addColor(e, b.zero(), b.zero(), b.zero(), b.crgb(dc));
        b.addAlpha(e, b.zero(), b.zero(), b.zero(), b.cx(ac));
        diff = alpha = e;
    }
    uint32_t done = 0;
    for (size_t l = 0; l < mat.layers.size(); ++l)
        if ((mat.layers[l].flags & (LM_DIFFUSE | LM_AMBIENT)) && layerUsable(mat.layers[l]))
            b.makeTexp(int(l), LM_DIFFUSE | LM_AMBIENT, done, diff, alpha);
    done |= LM_DIFFUSE | LM_AMBIENT;

    if (rm & RENDER_DIFFUSE) {
        int e = b.stage(toon >= 0 ? "diffuse lighting through toon ramp" : "diffuse lighting: colour * COLOR0 (lit)");
        if (toon >= 0) {
            b.S(e).tex = toon;
            b.S(e).ras = 0;
            b.addColor(e, b.zero(), b.rgb(diff), b.texc(), b.zero());
        } else {
            b.S(e).ras = 0;
            b.addColor(e, b.zero(), b.rgb(diff), b.rasc(), b.zero());
        }
        diff = e;
        b.addAlpha(e, b.zero(), b.alpha(alpha), b.rasa(), b.zero());
        alpha = e;
    }
    if (rm & RENDER_SPECULAR) {
        int sc = b.cnst(ConstId::MatSpecular);
        int e = b.stage("specular colour");
        b.addColor(e, b.zero(), b.zero(), b.zero(), b.crgb(sc));
        int spec = e;
        for (size_t l = 0; l < mat.layers.size(); ++l)
            if ((mat.layers[l].flags & LM_SPECULAR) && layerUsable(mat.layers[l]))
                b.makeTexp(int(l), LM_SPECULAR, done, spec, alpha);
        done |= LM_SPECULAR;
        e = b.stage("specular lighting: spec * COLOR1");
        b.S(e).ras = 1;
        b.addColor(e, b.zero(), b.rgb(spec), b.rasc(), b.zero());
        spec = e;
        e = b.stage("diffuse + specular");
        b.addColor(e, b.rgb(spec), b.zero(), b.zero(), b.rgb(diff));
        diff = e;
    }
    int ext = diff;
    for (size_t l = 0; l < mat.layers.size(); ++l)
        if ((mat.layers[l].flags & LM_EXT) && layerUsable(mat.layers[l]))
            b.makeTexp(int(l), LM_EXT, done, ext, alpha);
    const Stage& es = p.stages[ext];
    if (ext != alpha || !es.alphaSet) {
        int e = b.stage("output: colour + alpha");
        b.addColor(e, b.zero(), b.zero(), b.zero(), b.rgb(ext));
        b.addAlpha(e, b.zero(), b.zero(), b.zero(), b.alpha(alpha));
        p.root = e;
    } else {
        p.root = ext;
    }
    if (rm & RENDER_TOON) p.notes.push_back("RENDER_TOON uses the scene's global toon texture (not in the model)");
    (void)m;
    finish(p);
    return p;
}

// ================================================================= PBR / SDR
Program buildSdr(const Model& m, const Material& mat) {
    Builder b(mat);
    Program& p = b.p;
    p.engine = "Genius Sonority SDR material (Battle Revolution, reconstructed from data)";
    p.ras0 = RasMode::Lit;
    const auto& sd = mat.sdr;
    for (size_t l = 0; l < mat.layers.size(); ++l) {
        TexGen g;
        g.layer = int(l);
        g.kind = mat.layers[l].coordType == COORD_REFLECTION ? CoordKind::Reflection : CoordKind::UV;
        p.texgens.push_back(g);
    }
    // Unlit materials (shading flag bit 0 clear): texture * material ambient
    // colour, alpha * material alpha; no lighting stage.
    if (sd.valid && !mat.lighting) {
        p.engine += ", unlit";
        int ac = b.cnst(ConstId::MatAmbient), al = b.cnst(ConstId::MatAlpha);
        int base = b.stage("unlit: slot 0 texture * material ambient colour, alpha * material alpha");
        if (!mat.layers.empty()) {
            b.S(base).tex = 0;
            b.addColor(base, b.zero(), b.texc(), b.crgb(ac), b.zero());
            b.addAlpha(base, b.zero(), b.texa(), b.cx(al), b.zero());
        } else {
            b.addColor(base, b.zero(), b.zero(), b.zero(), b.crgb(ac));
            b.addAlpha(base, b.zero(), b.zero(), b.zero(), b.cx(al));
        }
        p.ras0 = RasMode::White;
        p.root = base;
        p.usesRas1 = false;
        p.notes.push_back("Unlit SDR material (shading flags bit 0 clear): ambient colour only, blended by its alpha.");
        (void)m;
        finish(p);
        return p;
    }
    int dc = b.cnst(ConstId::MatDiffuse);
    // stage 0: base texture * material diffuse
    int base = b.stage("base: slot 0 texture * material diffuse");
    if (!mat.layers.empty()) {
        b.S(base).tex = 0;
        b.addColor(base, b.zero(), b.texc(), b.crgb(dc), b.zero());
        b.addAlpha(base, b.zero(), b.zero(), b.zero(), b.texa());
    } else {
        b.addColor(base, b.zero(), b.zero(), b.zero(), b.crgb(dc));
        b.addAlpha(base, b.zero(), b.zero(), b.zero(), b.one());
    }
    // stage 1: diffuse lighting (ambient folded into COLOR0)
    int lit = b.stage("lighting: base * COLOR0 (material ambient + lights)");
    b.S(lit).ras = 0;
    b.addColor(lit, b.zero(), b.rgb(base), b.rasc(), b.zero());
    if (sd.valid && mat.alpha < 0.999f) b.addAlpha(lit, b.zero(), b.alpha(base), b.cx(b.cnst(ConstId::MatAlpha)), b.zero());
    else b.addAlpha(lit, b.zero(), b.zero(), b.zero(), b.alpha(base));
    int cur = lit;
    // specular layer: colour * mask(slot A alpha) * env(slot B) or * COLOR1
    if (sd.valid && (mat.specular.x + mat.specular.y + mat.specular.z) > 0.f) {
        int sc = b.cnst(ConstId::MatSpecular);
        int s = b.stage("specular colour");
        b.addColor(s, b.zero(), b.zero(), b.zero(), b.crgb(sc));
        if (sd.specMask >= 0) {
            int k = b.stage("specular mask (slot " + std::to_string(sd.specMask) + " alpha)");
            b.S(k).tex = sd.specMask;
            b.addColor(k, b.zero(), b.rgb(s), b.texa(), b.zero());
            s = k;
        }
        int k = b.stage(sd.specMap >= 0 ? "specular env map (slot " + std::to_string(sd.specMap) + ", NRM sphere map)"
                                        : "specular highlight: * COLOR1");
        if (sd.specMap >= 0) {
            b.S(k).tex = sd.specMap;
            b.addColor(k, b.zero(), b.rgb(s), b.texc(), b.zero());
        } else {
            b.S(k).ras = 1;
            b.addColor(k, b.zero(), b.rgb(s), b.rasc(), b.zero());
        }
        int add = b.stage("add specular");
        b.addColor(add, b.rgb(k), b.zero(), b.zero(), b.rgb(cur));
        b.addAlpha(add, b.zero(), b.zero(), b.zero(), b.alpha(cur));
        cur = add;
    }
    // emission layer: colour * mask(slot A alpha) * map(slot B)
    if (sd.valid && (sd.emisMask >= 0 || sd.emisMap >= 0)) {
        int ec = b.cnst(ConstId::SdrEmission);
        int s = b.stage("emission colour");
        b.addColor(s, b.zero(), b.zero(), b.zero(), b.crgb(ec));
        if (sd.emisMask >= 0) {
            int k = b.stage("emission mask (slot " + std::to_string(sd.emisMask) + " alpha)");
            b.S(k).tex = sd.emisMask;
            b.addColor(k, b.zero(), b.rgb(s), b.texa(), b.zero());
            s = k;
        }
        if (sd.emisMap >= 0) {
            int k = b.stage("emission map (slot " + std::to_string(sd.emisMap) + ")");
            b.S(k).tex = sd.emisMap;
            b.addColor(k, b.zero(), b.rgb(s), b.texc(), b.zero());
            s = k;
        }
        int add = b.stage("add emission");
        b.addColor(add, b.rgb(s), b.zero(), b.zero(), b.rgb(cur));
        b.addAlpha(add, b.zero(), b.zero(), b.zero(), b.alpha(cur));
        cur = add;
    }
    p.root = cur;
    p.usesRas1 = false;
    p.notes.push_back("Reconstructed from the SDR material blocks; the PBR executable was not available to decompile.");
    (void)m;
    finish(p);
    return p;
}

Program buildDefault() {
    static Material def;
    def.renderFlags = RENDER_CONSTANT | RENDER_DIFFUSE;
    def.diffuse = {0.8f, 0.8f, 0.8f, 1};
    def.ambient = {0.4f, 0.4f, 0.4f, 1};
    Model empty;
    return buildHsd(empty, def);
}

Program build(const Model& m, const Material* mat) {
    if (!mat) return buildDefault();
    if (m.game == Game::PBR || mat->sdr.valid) return buildSdr(m, *mat);
    return buildHsd(m, *mat);
}

// ================================================================== values
Vec4 constValue(const Const& c, const Material& mat, const MaterialState* st) {
    Vec4 amb = st ? st->ambient : mat.ambient, dif = st ? st->diffuse : mat.diffuse, spc = st ? st->specular : mat.specular;
    float alpha = st ? st->alpha : mat.alpha;
    const TexLayer* L = c.layer >= 0 && size_t(c.layer) < mat.layers.size() ? &mat.layers[c.layer] : nullptr;
    auto s = [](float v) { return Vec4(v, v, v, v); };
    switch (c.id) {
        case ConstId::MatAmbient: return amb;
        case ConstId::MatDiffuse: return dif;
        case ConstId::MatSpecular: return spc;
        case ConstId::MatAlpha: return s(alpha);
        case ConstId::LayerBlend: return s(L ? L->blend : 1.f);
        case ConstId::Konst: return L ? L->tev.konst : Vec4();
        case ConstId::KonstR: return s(L ? L->tev.konst.x : 0);
        case ConstId::KonstG: return s(L ? L->tev.konst.y : 0);
        case ConstId::KonstB: return s(L ? L->tev.konst.z : 0);
        case ConstId::KonstA: return s(L ? L->tev.konst.w : 0);
        case ConstId::Reg0: return L ? L->tev.tev0 : Vec4();
        case ConstId::Reg0A: return s(L ? L->tev.tev0.w : 0);
        case ConstId::Reg1: return L ? L->tev.tev1 : Vec4();
        case ConstId::Reg1A: return s(L ? L->tev.tev1.w : 0);
        case ConstId::SdrEmission: {
            Vec4 e = mat.sdr.emisColor;
            int s = mat.sdr.emisMap;  // PBR colour curves on the emission-map slot scale the glow
            if (st && s >= 0 && size_t(s) < st->layers.size()) {
                const Vec4& k = st->layers[s].color;
                e = Vec4(e.x * k.x, e.y * k.y, e.z * k.z, e.w * k.w);
            }
            return e;
        }
        case ConstId::One: return s(1);
    }
    return Vec4();
}

Mat4 texGenMatrix(const Program& p, const TexGen& g, const Material& mat, const MaterialState* st, const Vec3& ldir) {
    (void)p;
    const TexLayer& L = mat.layers[g.layer];
    Mat4 M;
    if (mat.sdr.valid) {
        M = Mat4::scale({L.sdrScale.x, L.sdrScale.y, 1});
        // PBR material curves scroll the UVs (eye atlases): uv' = scale * uv + translation
        if (st && size_t(g.layer) < st->layers.size()) {
            const Vec3& t = st->layers[g.layer].uvTrans;
            M = Mat4::translate({t.x, t.y, 0}) * M;
        }
    } else {
        // MakeTextureMtx (tobj.c): M = S * R * T
        Vec3 tr = L.trans, sc = L.scale, rt = L.rot;
        if (st && size_t(g.layer) < st->layers.size()) {
            tr = st->layers[g.layer].uvTrans; sc = st->layers[g.layer].uvScale; rt = st->layers[g.layer].uvRot;
        }
        float sx = std::fabs(sc.x) < 1.192e-7f ? 0.f : float(L.repeatS) / sc.x;
        float sy = std::fabs(sc.y) < 1.192e-7f ? 0.f : float(L.repeatT) / sc.y;
        float ty = -(tr.y + (L.wrapT == 2 && sy != 0 ? 1.f / sy : 0.f));
        M = Mat4::scale({sx, sy, sc.z}) * Mat4::rotateXYZ({rt.x, rt.y, -rt.z}) * Mat4::translate({-tr.x, ty, tr.z});
    }
    if (g.kind == CoordKind::Reflection) {
        Mat4 R = Mat4::zero();
        for (int i = 0; i < 3; ++i) {
            R.at(i, 0) = 0.5f * M.at(i, 0);
            R.at(i, 1) = -0.5f * M.at(i, 1);
            R.at(i, 2) = 0.f;
            R.at(i, 3) = 0.5f * M.at(i, 0) + 0.5f * M.at(i, 1) + M.at(i, 2) + M.at(i, 3);
        }
        R.at(3, 3) = 1;
        return R;
    }
    if (g.kind == CoordKind::Highlight) {
        Vec3 l = ldir;  // view-space direction towards the light
        Vec3 h = normalize(Vec3(-l.x, -l.y, -l.z + -1.f));
        h = h * -0.5f;
        Mat4 R = Mat4::zero();
        for (int i = 0; i < 2; ++i) {
            R.at(i, 0) = M.at(i, 0) * h.x;
            R.at(i, 1) = M.at(i, 0) * h.y;
            R.at(i, 2) = M.at(i, 0) * h.z;
            R.at(i, 3) = M.at(i, 0) * 0.5f + M.at(i, 3);
        }
        R.at(2, 3) = 1;
        R.at(3, 3) = 1;
        return R;
    }
    return M;
}

// ================================================================== output
namespace {

const char* opName(int op) {
    switch (op) {
        case 0: return "ADD"; case 1: return "SUB"; case 8: return "COMP_R8_GT"; case 9: return "COMP_R8_EQ";
        case 10: return "COMP_GR16_GT"; case 11: return "COMP_GR16_EQ"; case 12: return "COMP_BGR24_GT";
        case 13: return "COMP_BGR24_EQ"; case 14: return "COMP_RGB8_GT"; case 15: return "COMP_RGB8_EQ";
    }
    return "?";
}
const char* constName(ConstId id) {
    switch (id) {
        case ConstId::MatAmbient: return "material.ambient";
        case ConstId::MatDiffuse: return "material.diffuse";
        case ConstId::MatSpecular: return "material.specular";
        case ConstId::MatAlpha: return "material.alpha";
        case ConstId::LayerBlend: return "tobj.blending";
        case ConstId::Konst: return "tev.konst.rgb";
        case ConstId::KonstR: return "tev.konst.r";
        case ConstId::KonstG: return "tev.konst.g";
        case ConstId::KonstB: return "tev.konst.b";
        case ConstId::KonstA: return "tev.konst.a";
        case ConstId::Reg0: return "tev.reg0.rgb";
        case ConstId::Reg0A: return "tev.reg0.a";
        case ConstId::Reg1: return "tev.reg1.rgb";
        case ConstId::Reg1A: return "tev.reg1.a";
        case ConstId::SdrEmission: return "material.emission";
        case ConstId::One: return "1.0";
    }
    return "?";
}

std::string inText(const Program& p, const Stage& st, const In& in, bool alphaCtx, const std::map<int, int>& num) {
    switch (in.sel) {
        case Sel::Zero: return "0";
        case Sel::One: return "1";
        case Sel::Half: return "0.5";
        default: break;
    }
    std::string src;
    switch (in.src) {
        case Src::Tex: src = "TEX" + std::to_string(st.tex); break;
        case Src::Ras: src = st.ras == 1 ? "COLOR1" : "COLOR0"; break;
        case Src::Node: src = "s" + std::to_string(num.count(in.idx) ? num.at(in.idx) : in.idx); break;
        case Src::Const: src = "K" + std::to_string(in.idx); break;
        default: return "0";
    }
    if (in.sel == Sel::X) return src;
    if (in.sel == Sel::A) return src + (alphaCtx ? ".a" : ".aaa");
    return src + (alphaCtx ? ".r" : ".rgb");
}

std::string lerpText(const std::string& a, const std::string& b, const std::string& c) {
    if (c == "0") return a;
    if (c == "1") return b;
    if (a == "0" && b == "0") return "0";
    if (a == "0") return b == "1" ? c : (c == "1" ? b : b + "*" + c);
    if (b == "0") return a + "*(1-" + c + ")";
    return "lerp(" + a + ", " + b + ", " + c + ")";
}

std::string formula(const std::string a, const std::string b, const std::string c, const std::string d, int op,
                    int bias, int scale, bool clamp) {
    std::string t = lerpText(a, b, c);
    std::string r;
    if (op == 0 || op == 1) {
        if (d == "0") r = op == 1 ? "-" + t : t;
        else if (t == "0") r = d;
        else r = d + (op == 1 ? " - " : " + ") + t;
    } else {
        r = std::string(opName(op)) + "(a=" + a + ", b=" + b + ") ? " + c + " : 0, + " + d;
    }
    if (bias == 1) r = "(" + r + " + 0.5)";
    if (bias == 2) r = "(" + r + " - 0.5)";
    if (scale == 1) r = "2*(" + r + ")";
    if (scale == 2) r = "4*(" + r + ")";
    if (scale == 3) r = "(" + r + ")/2";
    if (clamp) r = "clamp(" + r + ")";
    return r;
}

std::string glslIn(const Stage& st, const In& in, bool alphaCtx) {
    switch (in.sel) {
        case Sel::Zero: return alphaCtx ? "0.0" : "vec3(0.0)";
        case Sel::One: return alphaCtx ? "1.0" : "vec3(1.0)";
        case Sel::Half: return alphaCtx ? "0.5" : "vec3(0.5)";
        default: break;
    }
    std::string src;
    switch (in.src) {
        case Src::Tex: src = st.tex >= 0 ? "t" + std::to_string(st.tex) : "vec4(1.0)"; break;
        case Src::Ras: src = st.ras == 1 ? "ras1" : "ras0"; break;
        case Src::Node: src = "s" + std::to_string(in.idx); break;
        case Src::Const: src = "uC[" + std::to_string(in.idx) + "]"; break;
        default: return alphaCtx ? "0.0" : "vec3(0.0)";
    }
    if (in.sel == Sel::X) return alphaCtx ? src + ".x" : "vec3(" + src + ".x)";
    if (in.sel == Sel::A) return alphaCtx ? src + ".a" : "vec3(" + src + ".a)";
    return alphaCtx ? src + ".r" : src + ".rgb";
}

bool g_hlsl = false;  // glslCombine writes HLSL comparisons (mmeEffect)

std::string glslCombine(const std::string& a, const std::string& b, const std::string& c, const std::string& d, int op,
                        int bias, int scale, bool clamp, bool alphaCtx) {
    std::string T = alphaCtx ? "float" : "vec3";
    std::string r;
    switch (op) {
        case 0: r = "(" + d + " + mix(" + a + ", " + b + ", " + c + "))"; break;
        case 1: r = "(" + d + " - mix(" + a + ", " + b + ", " + c + "))"; break;
        case 8: case 14:  // R8_GT / RGB8_GT (alpha: A8_GT)
            if (alphaCtx || op == 8) r = "(" + d + " + ((" + a + (alphaCtx ? "" : ".r") + " > " + b + (alphaCtx ? "" : ".r") + ") ? " + c + " : " + T + "(0.0)))";
            else if (g_hlsl) r = "(" + d + " + " + c + " * (float3)((" + a + ") > (" + b + ")))";
            else r = "(" + d + " + " + c + " * vec3(greaterThan(" + a + ", " + b + ")))";
            break;
        case 9: case 15:
            if (alphaCtx || op == 9) r = "(" + d + " + ((abs(" + a + (alphaCtx ? "" : ".r") + " - " + b + (alphaCtx ? "" : ".r") + ") < 0.002) ? " + c + " : " + T + "(0.0)))";
            else if (g_hlsl) r = "(" + d + " + " + c + " * (float3)(abs(" + a + " - " + b + ") < 0.002))";
            else r = "(" + d + " + " + c + " * vec3(lessThan(abs(" + a + " - " + b + "), vec3(0.002))))";
            break;
        case 10: case 12: r = "(" + d + " + ((dot(" + a + ", vec3(1.0, 256.0, 65536.0)) > dot(" + b + ", vec3(1.0, 256.0, 65536.0))) ? " + c + " : " + T + "(0.0)))"; break;
        case 11: case 13: r = "(" + d + " + ((abs(dot(" + a + " - " + b + ", vec3(1.0, 256.0, 65536.0))) < 0.002) ? " + c + " : " + T + "(0.0)))"; break;
        default: r = d; break;
    }
    if (op == 0 || op == 1) {
        if (bias == 1) r = "(" + r + " + 0.5)";
        if (bias == 2) r = "(" + r + " - 0.5)";
        if (scale == 1) r = "(" + r + " * 2.0)";
        if (scale == 2) r = "(" + r + " * 4.0)";
        if (scale == 3) r = "(" + r + " * 0.5)";
    }
    if (clamp) r = "clamp(" + r + ", 0.0, 1.0)";
    return r;
}

}  // namespace

std::string Program::listing(const Model& m, const Material* mat) const {
    std::ostringstream o;
    o.precision(4);
    o << "// engine : " << engine << "\n";
    std::map<int, int> num;
    for (size_t i = 0; i < order.size(); ++i) num[order[i]] = int(i);
    o << "// stages : " << order.size() << " TEV stages (expression graph, before register allocation)\n";
    static const char* rasNames[] = {"white (lighting off)", "lit: material.ambient*ambient + lights*N.L",
                                     "vertex colour (unlit)", "vertex colour * lighting"};
    o << "// COLOR0 : " << rasNames[int(ras0)] << (ras0VertexAlpha ? ", alpha from vertex" : "") << "\n";
    if (usesRas1) o << "// COLOR1 : specular lights, shininess = material.shininess\n";
    o << "\n";
    for (const TexGen& g : texgens) {
        static const char* kinds[] = {"MTX2x4 from TEX%d (UV%d)", "MTX3x4 from NRM (reflection sphere map)",
                                      "MTX3x4 from NRM (highlight)", "SRTG from COLOR0 (toon ramp)"};
        char buf[96];
        std::snprintf(buf, sizeof buf, kinds[int(g.kind)], g.uvSet, g.uvSet);
        o << "TEXCOORD" << g.layer << " = " << buf;
        if (mat && size_t(g.layer) < mat->layers.size() && mat->layers[g.layer].image >= 0)
            o << "   -> TEXMAP" << g.layer << " = " << m.images[mat->layers[g.layer].image].name;
        o << "\n";
    }
    if (!texgens.empty()) o << "\n";
    for (size_t i = 0; i < consts.size(); ++i) {
        o << "K" << i << " = " << constName(consts[i].id);
        if (consts[i].layer >= 0) o << " (layer " << consts[i].layer << ")";
        if (mat) {
            Vec4 v = constValue(consts[i], *mat, nullptr);
            if (consts[i].scalar) o << " = " << v.x;
            else o << " = (" << v.x << ", " << v.y << ", " << v.z << ")";
        }
        o << "\n";
    }
    if (!consts.empty()) o << "\n";
    for (size_t i = 0; i < order.size(); ++i) {
        const Stage& st = stages[order[i]];
        o << "STAGE " << i;
        o << "  [order: " << (st.tex >= 0 ? "TEXMAP" + std::to_string(st.tex) : std::string("TEXMAP_NULL")) << ", "
          << (st.ras == 0 ? "COLOR0A0" : st.ras == 1 ? "COLOR1A1" : "COLOR_NULL") << "]";
        if (!st.comment.empty()) o << "  ; " << st.comment;
        o << "\n";
        if (st.colorSet) {
            std::string a = inText(*this, st, st.c[0], false, num), b = inText(*this, st, st.c[1], false, num),
                        c = inText(*this, st, st.c[2], false, num), d = inText(*this, st, st.c[3], false, num);
            o << "   C: s" << i << ".rgb = " << formula(a, b, c, d, st.cop, st.cbias, st.cscale, st.cclamp) << "\n";
            o << "      (a=" << a << " b=" << b << " c=" << c << " d=" << d << " op=" << opName(st.cop) << ")\n";
        }
        if (st.alphaSet) {
            std::string a = inText(*this, st, st.a[0], true, num), b = inText(*this, st, st.a[1], true, num),
                        c = inText(*this, st, st.a[2], true, num), d = inText(*this, st, st.a[3], true, num);
            o << "   A: s" << i << ".a   = " << formula(a, b, c, d, st.aop, st.abias, st.ascale, st.aclamp) << "\n";
        }
    }
    o << "\nOUTPUT = s" << (num.count(root) ? num.at(root) : root) << "\n";
    if (mat) {
        o << "\n// pixel engine\n";
        if (mat->hasPE) {
            static const char* bm[] = {"none", "blend", "logic", "subtract"};
            o << "blend " << (mat->blendMode < 4 ? bm[mat->blendMode] : "?") << " src " << mat->srcFactor << " dst "
              << mat->dstFactor << ", z " << ((mat->peFlags & 0x10) ? "compare" : "off") << " func " << mat->depthFunc
              << (mat->zUpdate ? " update" : " no-update") << ", alpha test comp0 " << mat->alphaComp0 << " ref "
              << mat->alphaRef0 << " op " << mat->alphaOp << " comp1 " << mat->alphaComp1 << " ref " << mat->alphaRef1
              << "\n";
        } else if (!mat->sdr.valid) {
            bool xlu = mat->renderFlags & (1u << 30), noz = mat->renderFlags & (1u << 29);
            o << "render-mode defaults: " << (xlu ? "blend SRCALPHA/INVSRCALPHA" : "no blend") << ", z "
              << ((mat->renderFlags & (1u << 27)) ? "ALWAYS" : "LEQUAL") << (noz ? " no-update" : " update")
              << ", alpha test " << (!noz && xlu ? "GREATER 0" : "off") << "\n";
        } else {
            if (!mat->xlu) o << "opaque, z LEQUAL update\n";
            else if (mat->alpha >= 0.999f && mat->alphaCutout)
                o << "XLU: blend SRCALPHA/INVSRCALPHA, z LEQUAL update, alpha test GREATER 0 (cut-out texture alpha)\n";
            else
                o << "XLU: blend SRCALPHA/INVSRCALPHA, z LEQUAL no-update, alpha test GREATER 0 ("
                  << (mat->alpha < 0.999f ? "material alpha < 1" : "texture alpha") << ")\n";
        }
    }
    for (auto& n : notes) o << "// note: " << n << "\n";
    return o.str();
}

const char* vertexShaderSource() {
    return R"(#version 330 core
layout(location=0) in vec3 aPos;
layout(location=1) in vec3 aNrm;
layout(location=2) in float aWeight;
layout(location=3) in vec2 aUV0;
layout(location=4) in vec2 aUV1;
layout(location=5) in vec2 aUV2;
layout(location=6) in vec2 aUV3;
layout(location=7) in vec4 aColor;
uniform mat4 uView, uProj;
out vec3 vNrm; out vec3 vViewNrm; out vec3 vViewPos;
out vec2 vUV0; out vec2 vUV1; out vec2 vUV2; out vec2 vUV3;
out vec4 vColor; out float vWeight;
void main() {
    vec4 vp = uView * vec4(aPos, 1.0);
    vNrm = aNrm;
    vViewNrm = mat3(uView) * aNrm;
    vViewPos = vp.xyz;
    vUV0 = aUV0; vUV1 = aUV1; vUV2 = aUV2; vUV3 = aUV3;
    vColor = aColor; vWeight = aWeight;
    gl_Position = uProj * vp;
}
)";
}

std::string Program::glsl() const {
    std::ostringstream o;
    o << "#version 330 core\n// " << engine << "\n";
    o << "in vec3 vNrm; in vec3 vViewNrm; in vec3 vViewPos;\nin vec2 vUV0; in vec2 vUV1; in vec2 vUV2; in vec2 vUV3;\n"
         "in vec4 vColor; in float vWeight;\nout vec4 frag;\n";
    o << "uniform vec4 uC[" << std::max<size_t>(1, consts.size()) << "];\n";
    for (const TexGen& g : texgens) o << "uniform sampler2D uTex" << g.layer << ";\nuniform mat4 uTexMtx" << g.layer << ";\n";
    o << "uniform vec3 uLightDir;   // view space, towards light\n"
         "uniform vec3 uLightColor;\nuniform vec3 uAmbLight;\nuniform float uShininess;\n"
         "uniform int uDebug; uniform int uTextures; uniform int uShiny;\nuniform ivec4 uShinySwz; uniform vec4 uShinyColor;\n"
         "uniform int uAlphaTest, uAComp0, uAComp1, uAOp;\nuniform float uARef0, uARef1;\nuniform vec4 uTint;\n";
    o << R"(
bool alphaComp(int f, float a, float r) {
    if (f == 0) return false; if (f == 1) return a < r; if (f == 2) return abs(a - r) < 0.002;
    if (f == 3) return a <= r; if (f == 4) return a > r; if (f == 5) return abs(a - r) >= 0.002;
    if (f == 6) return a >= r; return true;
}
void main() {
    vec3 N = normalize(vViewNrm);
    if (!gl_FrontFacing) N = -N;
    if (uDebug == 1) { frag = vec4(normalize(vNrm) * 0.5 + 0.5, 1.0); return; }
    if (uDebug == 2) { frag = vec4(fract(vUV0), 0.0, 1.0); return; }
    if (uDebug == 3) { frag = vec4(vColor.rgb, 1.0); return; }
    if (uDebug == 4) {
        float w = clamp(vWeight, 0.0, 1.0);
        frag = vec4(mix(vec3(0.05, 0.1, 0.5), vec3(1.0, 0.1, 0.05), w) + vec3(0.0, w * (1.0 - w) * 2.0, 0.0), 1.0);
        return;
    }
    // ---- rasterised colour channels (GX lighting) ----
    float NdotL = max(dot(N, uLightDir), 0.0);
)";
    int ambConst = -1;
    for (size_t i = 0; i < consts.size(); ++i) if (consts[i].id == ConstId::MatAmbient) ambConst = int(i);
    o << "    vec3 matAmbient = uMatAmbientValue;\n";
    switch (ras0) {
        case RasMode::White: o << "    vec4 ras0 = vec4(1.0);\n"; break;
        case RasMode::Lit: o << "    vec4 ras0 = vec4(clamp(matAmbient * uAmbLight + uLightColor * NdotL, 0.0, 1.0), 1.0);\n"; break;
        case RasMode::Vertex: o << "    vec4 ras0 = vColor;\n"; break;
        case RasMode::VertexLit: o << "    vec4 ras0 = vec4(vColor.rgb * clamp(matAmbient * uAmbLight + uLightColor * NdotL, 0.0, 1.0), vColor.a);\n"; break;
    }
    if (ras0VertexAlpha && ras0 != RasMode::Vertex && ras0 != RasMode::VertexLit) o << "    ras0.a = vColor.a;\n";
    if (usesRas1)
        o << "    vec3 H = normalize(uLightDir + vec3(0.0, 0.0, 1.0));\n"
             "    vec4 ras1 = vec4(uLightColor * pow(max(dot(N, H), 0.0), max(uShininess, 1.0)) * step(0.0, dot(N, uLightDir)), 1.0);\n";
    o << "    // ---- texture coordinate generation ----\n";
    for (const TexGen& g : texgens) {
        std::string L = std::to_string(g.layer);
        switch (g.kind) {
            case CoordKind::UV: {
                std::string uv = "vUV" + std::to_string(std::clamp(g.uvSet, 0, 3));
                o << "    vec2 c" << L << " = (uTexMtx" << L << " * vec4(" << uv << ", 1.0, 1.0)).xy;\n";
                break;
            }
            case CoordKind::Reflection:
            case CoordKind::Highlight:
                o << "    vec3 q" << L << " = (uTexMtx" << L << " * vec4(N, 1.0)).xyz;\n"
                  << "    vec2 c" << L << " = q" << L << ".xy / (abs(q" << L << ".z) > 1e-5 ? q" << L << ".z : 1.0);\n";
                break;
            case CoordKind::Toon:
                o << "    vec2 c" << L << " = ras0.rg;\n";
                break;
        }
        o << "    vec4 t" << L << " = uTextures != 0 ? texture(uTex" << L << ", c" << L << ") : vec4(1.0);\n";
    }
    o << "    // ---- TEV stages ----\n";
    for (int s : order) o << "    vec4 s" << s << " = vec4(0.0);\n";
    for (int s : order) {
        const Stage& st = stages[s];
        if (!st.comment.empty()) o << "    // " << st.comment << "\n";
        if (st.colorSet)
            o << "    s" << s << ".rgb = "
              << glslCombine(glslIn(st, st.c[0], false), glslIn(st, st.c[1], false), glslIn(st, st.c[2], false),
                             glslIn(st, st.c[3], false), st.cop, st.cbias, st.cscale, st.cclamp, false)
              << ";\n";
        if (st.alphaSet)
            o << "    s" << s << ".a = "
              << glslCombine(glslIn(st, st.a[0], true), glslIn(st, st.a[1], true), glslIn(st, st.a[2], true),
                             glslIn(st, st.a[3], true), st.aop, st.abias, st.ascale, st.aclamp, true)
              << ";\n";
    }
    o << "    vec4 color = s" << root << ";\n";
    o << R"(    if (uDebug == 5) color.rgb = s)" << (order.empty() ? root : order.front()) << R"(.rgb;
    // ---- pixel engine alpha test ----
    if (uAlphaTest != 0) {
        bool a0 = alphaComp(uAComp0, color.a, uARef0), a1 = alphaComp(uAComp1, color.a, uARef1);
        bool pass = uAOp == 0 ? (a0 && a1) : uAOp == 1 ? (a0 || a1) : uAOp == 2 ? (a0 != a1) : (a0 == a1);
        if (!pass) discard;
    }
    if (uShiny != 0) {
        vec4 src = color;
        color.rgb = clamp(vec3(src[uShinySwz.x], src[uShinySwz.y], src[uShinySwz.z]) * (uShinyColor.rgb / 0.498), 0.0, 1.0);
    }
    color.rgb = mix(color.rgb, uTint.rgb, uTint.a);
    frag = color;
}
)";
    std::string out = o.str();
    // material ambient is either a TEV constant or a dedicated value
    std::string rep = ambConst >= 0 ? "uC[" + std::to_string(ambConst) + "].rgb" : "uMatAmbient.rgb";
    size_t pos = out.find("uMatAmbientValue");
    if (pos != std::string::npos) out.replace(pos, 16, rep);
    if (ambConst < 0) {
        size_t u = out.find("uniform vec3 uLightDir;");
        out.insert(u, "uniform vec4 uMatAmbient;\n");
    }
    return out;
}


// ================================================================ MME (.fx)
namespace {

// GLSL expression -> HLSL: vecN(...) constructors (a single argument becomes a cast), mix -> lerp
std::string toHlsl(const std::string& e) {
    std::string r;
    size_t i = 0;
    while (i < e.size()) {
        bool v3 = e.compare(i, 5, "vec3(") == 0, v4 = e.compare(i, 5, "vec4(") == 0;
        bool prev = i > 0 && (std::isalnum(uint8_t(e[i - 1])) || e[i - 1] == '_');
        if ((v3 || v4) && !prev) {
            size_t j = i + 5;
            int depth = 1, commas = 0;
            while (j < e.size() && depth) {
                if (e[j] == '(') ++depth;
                else if (e[j] == ')') --depth;
                else if (e[j] == ',' && depth == 1) ++commas;
                ++j;
            }
            std::string inner = toHlsl(e.substr(i + 5, j - i - 6));
            std::string T = v3 ? "float3" : "float4";
            r += commas ? T + "(" + inner + ")" : "((" + T + ")(" + inner + "))";
            i = j;
            continue;
        }
        if (e.compare(i, 4, "mix(") == 0 && !prev) { r += "lerp("; i += 4; continue; }
        r += e[i++];
    }
    return r;
}

std::string f4(const Vec4& v) {
    char b[160];
    std::snprintf(b, sizeof b, "float4(%.7g, %.7g, %.7g, %.7g)", double(v.x), double(v.y), double(v.z), double(v.w));
    return b;
}
std::string m4(const Mat4& m) {
    std::string r = "{";
    for (int i = 0; i < 16; ++i) {
        char b[32];
        std::snprintf(b, sizeof b, "%s%.7g", i ? ", " : " ", double(m.at(i / 4, i % 4)));
        r += b;
    }
    return r + " }";
}

}  // namespace

std::string mmeEffect(const Program& p, const Model& m, const Material& mat, const MmeOptions& o) {
    g_hlsl = true;
    std::ostringstream h;
    h << "// " << o.title << "\n// MikuMikuEffect shader generated by fsysview from the material's TEV program\n"
      << "// (" << p.engine << "). The game's TEV stages follow as comments.\n//\n";
    h << "//@@MATERIAL\n";
    {
        std::istringstream ls(p.listing(m, &mat));
        std::string line;
        while (std::getline(ls, line)) h << "//   " << line << "\n";
    }
    h << "//@@SHARED\n";
    h << R"(
float4x4 WorldViewProjMatrix : WORLDVIEWPROJECTION;
float4x4 WorldMatrix         : WORLD;
float4x4 WorldViewMatrix     : WORLDVIEW;
float4x4 ViewMatrix          : VIEW;
float3   LightDirection      : DIRECTION < string Object = "Light"; >;
float3   LightDiffuse        : DIFFUSE   < string Object = "Light"; >;
float3   LightAmbient        : AMBIENT   < string Object = "Light"; >;  // MMD's light colour
float4   MaterialDiffuse     : DIFFUSE   < string Object = "Geometry"; >;

// fsysview's viewer light (diffuse 0.85, ambient 0.55) at MMD's default light colour (154/255)
float LightScale < string UIName = "Light scale"; string UIWidget = "Slider"; bool UIVisible = true; float UIMin = 0.0; float UIMax = 2.0; > = 1.0;
)";
    h << "//@@MATERIAL\n// ---- material " << mat.name << "\n";
    char buf[256];
    std::snprintf(buf, sizeof buf, "static const float uShininess = %.7g;\nstatic const float kBaseAlpha = %.7g;\n",
                  double(mat.shininess), double(std::max(o.baseAlpha, 1e-3f)));
    h << buf;
    int ambConst = -1;
    for (size_t i = 0; i < p.consts.size(); ++i) if (p.consts[i].id == ConstId::MatAmbient) ambConst = int(i);
    h << "static const float4 uMatAmbient = " << f4(mat.ambient) << ";\n";
    if (!p.consts.empty()) {
        h << "static const float4 uC[" << p.consts.size() << "] = {\n";
        for (size_t i = 0; i < p.consts.size(); ++i)
            h << "    " << f4(constValue(p.consts[i], mat, nullptr)) << (i + 1 < p.consts.size() ? "," : "") << "  // K" << i << " "
              << constName(p.consts[i].id) << "\n";
        h << "};\n";
    }
    static const char* addr[] = {"CLAMP", "WRAP", "MIRROR"};
    for (const TexGen& g : p.texgens) {
        std::string L = std::to_string(g.layer);
        const TexLayer& tl = mat.layers[size_t(g.layer)];
        std::string path = size_t(g.layer) < o.texPath.size() ? o.texPath[size_t(g.layer)] : "";
        if (!path.empty()) {
            h << "\ntexture2D Tex" << L << " < string ResourceName = \"" << path << "\"; >;\n";
            h << "sampler2D uTex" << L << " = sampler_state {\n    texture = <Tex" << L
              << ">;\n    MINFILTER = LINEAR; MAGFILTER = " << (tl.magFilter == 0 && !mat.sdr.valid ? "POINT" : "LINEAR")
              << "; MIPFILTER = LINEAR;\n    ADDRESSU = " << addr[std::clamp(tl.wrapS, 0, 2)]
              << "; ADDRESSV = " << addr[std::clamp(tl.wrapT, 0, 2)] << ";\n};\n";
        }
        TexGen base = g;
        if (g.kind == CoordKind::Highlight) base.kind = CoordKind::UV;  // the light-dependent part is done per pixel
        h << "static const float4x4 uTexMtx" << L << " = " << m4(texGenMatrix(p, base, mat, nullptr, Vec3(0, 0, 1))) << ";\n";
    }
    h << "//@@SHARED\n";
    h << R"(
struct PS_INPUT {
    float3 ViewNrm : TEXCOORD0;
    float4 UV01    : TEXCOORD1;  // UV0, UV1
    float4 UV23    : TEXCOORD2;  // UV2, UV3
    float4 Color   : TEXCOORD3;  // vertex colour (PMX additional UV1)
};
struct VS_OUTPUT {  // PS_INPUT plus the position
    float4 Pos     : POSITION;
    float3 ViewNrm : TEXCOORD0;
    float4 UV01    : TEXCOORD1;
    float4 UV23    : TEXCOORD2;
    float4 Color   : TEXCOORD3;
};

// PMX additional UVs written by fsysview: 1 = vertex colour, 2 = (UV1, UV2), 3 = (UV3, 0, 0)
VS_OUTPUT Basic_VS(float4 Pos : POSITION, float3 Normal : NORMAL, float2 Tex : TEXCOORD0,
                   float4 Add1 : TEXCOORD1, float4 Add2 : TEXCOORD2, float4 Add3 : TEXCOORD3)
{
    VS_OUTPUT Out = (VS_OUTPUT)0;
    Out.Pos = mul(Pos, WorldViewProjMatrix);
    Out.ViewNrm = mul(Normal, (float3x3)WorldViewMatrix);
    Out.UV01 = float4(Tex, Add2.xy);
    Out.UV23 = float4(Add2.zw, Add3.xy);
    Out.Color = Add1;
    return Out;
}

bool alphaComp(int f, float a, float r) {
    if (f == 0) return false;
    if (f == 1) return a < r;
    if (f == 2) return abs(a - r) < 0.002;
    if (f == 3) return a <= r;
    if (f == 4) return a > r;
    if (f == 5) return abs(a - r) >= 0.002;
    if (f == 6) return a >= r;
    return true;
}

//@@MATERIAL
float4 Basic_PS(PS_INPUT IN, float face : VFACE) : COLOR0
{
    // work in the game's (OpenGL) view space: x right, y up, camera looking down -z
    float3 N = normalize(IN.ViewNrm); N.z = -N.z;
    if (face < 0) N = -N;
    float3 uLightDir = normalize(mul(-LightDirection, (float3x3)ViewMatrix)); uLightDir.z = -uLightDir.z;
    float3 mmdLight = max(LightAmbient, LightDiffuse);  // 154/255 by default
    float3 uLightColor = mmdLight * (0.85 / 0.6039216) * LightScale;
    float3 uAmbLight = mmdLight * (0.55 / 0.6039216) * LightScale;
    float2 vUV0 = IN.UV01.xy, vUV1 = IN.UV01.zw, vUV2 = IN.UV23.xy, vUV3 = IN.UV23.zw;
    float4 vColor = IN.Color;
    float NdotL = max(dot(N, uLightDir), 0.0);
)";
    h << "    float3 matAmbient = " << (ambConst >= 0 ? "uC[" + std::to_string(ambConst) + "].rgb" : "uMatAmbient.rgb") << ";\n";
    switch (p.ras0) {
        case RasMode::White: h << "    float4 ras0 = float4(1.0, 1.0, 1.0, 1.0);\n"; break;
        case RasMode::Lit: h << "    float4 ras0 = float4(saturate(matAmbient * uAmbLight + uLightColor * NdotL), 1.0);\n"; break;
        case RasMode::Vertex: h << "    float4 ras0 = vColor;\n"; break;
        case RasMode::VertexLit: h << "    float4 ras0 = float4(vColor.rgb * saturate(matAmbient * uAmbLight + uLightColor * NdotL), vColor.a);\n"; break;
    }
    if (p.ras0VertexAlpha && p.ras0 != RasMode::Vertex && p.ras0 != RasMode::VertexLit) h << "    ras0.a = vColor.a;\n";
    if (p.usesRas1)
        h << "    float3 H = normalize(uLightDir + float3(0.0, 0.0, 1.0));\n"
             "    float4 ras1 = float4(uLightColor * pow(max(dot(N, H), 0.0), max(uShininess, 1.0)) * step(0.0, dot(N, uLightDir)), 1.0);\n";
    h << "    // texture coordinate generation\n";
    for (const TexGen& g : p.texgens) {
        std::string L = std::to_string(g.layer);
        switch (g.kind) {
            case CoordKind::UV:
                h << "    float2 c" << L << " = mul(uTexMtx" << L << ", float4(vUV" << std::clamp(g.uvSet, 0, 3) << ", 1.0, 1.0)).xy;\n";
                break;
            case CoordKind::Reflection:
                h << "    float3 q" << L << " = mul(uTexMtx" << L << ", float4(N, 1.0)).xyz;\n"
                  << "    float2 c" << L << " = q" << L << ".xy / (abs(q" << L << ".z) > 1e-5 ? q" << L << ".z : 1.0);\n";
                break;
            case CoordKind::Highlight:
                h << "    float3 h" << L << " = normalize(float3(-uLightDir.x, -uLightDir.y, -uLightDir.z - 1.0)) * -0.5;\n"
                  << "    float2 c" << L << " = float2(uTexMtx" << L << "[0][0] * (dot(h" << L << ", N) + 0.5) + uTexMtx" << L
                  << "[0][3], uTexMtx" << L << "[1][0] * (dot(h" << L << ", N) + 0.5) + uTexMtx" << L << "[1][3]);\n";
                break;
            case CoordKind::Toon:
                h << "    float2 c" << L << " = ras0.rg;\n";
                break;
        }
        bool has = size_t(g.layer) < o.texPath.size() && !o.texPath[size_t(g.layer)].empty();
        h << "    float4 t" << L << " = " << (has ? "tex2D(uTex" + L + ", c" + L + ")" : std::string("float4(1.0, 1.0, 1.0, 1.0)")) << ";\n";
    }
    h << "    // TEV stages\n";
    for (int s : p.order) h << "    float4 s" << s << " = float4(0.0, 0.0, 0.0, 0.0);\n";
    for (int s : p.order) {
        const Stage& st = p.stages[size_t(s)];
        if (!st.comment.empty()) h << "    // " << st.comment << "\n";
        if (st.colorSet)
            h << "    s" << s << ".rgb = "
              << toHlsl(glslCombine(glslIn(st, st.c[0], false), glslIn(st, st.c[1], false), glslIn(st, st.c[2], false),
                                    glslIn(st, st.c[3], false), st.cop, st.cbias, st.cscale, st.cclamp, false))
              << ";\n";
        if (st.alphaSet)
            h << "    s" << s << ".a = "
              << toHlsl(glslCombine(glslIn(st, st.a[0], true), glslIn(st, st.a[1], true), glslIn(st, st.a[2], true),
                                    glslIn(st, st.a[3], true), st.aop, st.abias, st.ascale, st.aclamp, true))
              << ";\n";
    }
    h << "    float4 color = " << (p.root >= 0 ? "s" + std::to_string(p.root) : std::string("float4(1.0, 1.0, 1.0, 1.0)")) << ";\n";
    if (o.alphaTest) {
        std::snprintf(buf, sizeof buf,
                      "    // pixel engine alpha test\n"
                      "    bool a0 = alphaComp(%d, color.a, %.7g), a1 = alphaComp(%d, color.a, %.7g);\n", o.comp0, double(o.ref0),
                      o.comp1, double(o.ref1));
        h << buf;
        static const char* ops[] = {"a0 && a1", "a0 || a1", "a0 != a1", "a0 == a1"};
        h << "    clip((" << ops[std::clamp(o.op, 0, 3)] << ") ? 1.0 : -1.0);\n";
    }
    h << "    // material morphs scale the PMX diffuse alpha (hidden meshes are written with alpha 0)\n"
         "    color.a *= saturate(MaterialDiffuse.a / kBaseAlpha);\n"
         "    clip(MaterialDiffuse.a > 0.0 ? 1.0 : -1.0);\n"
         "    return color;\n}\n\n";
    h << "//@@TECH\n#define PASS_STATES " << o.passStates << "\n";
    h << R"(
technique MainTec < string MMDPass = "object"; > {
    pass DrawObject {
        PASS_STATES
        VertexShader = compile vs_3_0 Basic_VS();
        PixelShader  = compile ps_3_0 Basic_PS();
    }
}

technique MainTecSS < string MMDPass = "object_ss"; > {
    pass DrawObject {
        PASS_STATES
        VertexShader = compile vs_3_0 Basic_VS();
        PixelShader  = compile ps_3_0 Basic_PS();
    }
}

// no MMD outline: the games draw none
technique EdgeTec < string MMDPass = "edge"; > { }
)";
    g_hlsl = false;
    if (o.keepMarkers) return h.str();
    std::string out, line;
    std::istringstream ls(h.str());
    while (std::getline(ls, line)) if (line.rfind("//@@", 0) != 0) out += line + "\n";
    return out;
}

namespace {
// renames a material's identifiers (outside strings and comments) so several can share one file
std::string suffixIds(const std::string& src, const std::string& sfx) {
    static const char* ids[] = {"uShininess", "kBaseAlpha", "uMatAmbient", "uC", "Basic_PS"};
    static const char* numbered[] = {"uTexMtx", "uTex", "Tex"};
    std::string r;
    size_t i = 0, n = src.size();
    auto isId = [](char c) { return std::isalnum(uint8_t(c)) || c == '_'; };
    while (i < n) {
        if (src[i] == '"') {
            size_t e = src.find('"', i + 1);
            e = e == std::string::npos ? n : e + 1;
            r += src.substr(i, e - i); i = e; continue;
        }
        if (src.compare(i, 2, "//") == 0) {
            size_t e = src.find('\n', i);
            e = e == std::string::npos ? n : e;
            r += src.substr(i, e - i); i = e; continue;
        }
        if (isId(src[i]) && (i == 0 || !isId(src[i - 1]))) {
            size_t e = i;
            while (e < n && isId(src[e])) ++e;
            std::string w = src.substr(i, e - i);
            bool hit = false;
            for (const char* id : ids) if (w == id) hit = true;
            for (const char* id : numbered) {
                size_t L = std::strlen(id);
                if (w.size() > L && w.compare(0, L, id) == 0 && std::all_of(w.begin() + long(L), w.end(), ::isdigit)) hit = true;
            }
            r += hit ? w + sfx : w;
            i = e; continue;
        }
        r += src[i++];
    }
    return r;
}
}  // namespace

std::string mmeCombined(const std::string& title, const std::vector<MmePart>& parts) {
    std::string shared, mats, techs;
    bool haveShared = false;
    for (size_t k = 0; k < parts.size(); ++k) {
        const MmePart& pt = parts[k];
        std::string sfx = "_m" + std::to_string(k);
        std::string sec, cur;
        std::istringstream ls(pt.effect);
        std::string line, matText, sharedText;
        while (std::getline(ls, line)) {
            if (line.rfind("//@@", 0) == 0) { sec = line.substr(4); continue; }
            if (sec == "MATERIAL") matText += line + "\n";
            else if (sec == "SHARED") sharedText += line + "\n";
        }
        if (!haveShared) { shared = sharedText; haveShared = true; }
        mats += "\n// ======== " + pt.name + " (PMX materials " + pt.subsets + ")\n" + suffixIds(matText, sfx);
        for (const char* pass : {"object", "object_ss"}) {
            techs += "\ntechnique Tec" + sfx + (std::string(pass) == "object" ? "" : "SS") + " < string MMDPass = \"" + pass +
                     "\"; string Subset = \"" + pt.subsets + "\"; > {\n    pass DrawObject {\n        " + pt.passStates +
                     "\n        VertexShader = compile vs_3_0 Basic_VS();\n        PixelShader  = compile ps_3_0 Basic_PS" + sfx +
                     "();\n    }\n}\n";
        }
    }
    return "// " + title + "\n// MikuMikuEffect shader for the whole model, generated by fsysview: one technique pair per game\n"
           "// material, chosen by MME through the Subset annotation (PMX material numbers).\n" + shared + mats + techs +
           "\n// no MMD outline: the games draw none\ntechnique EdgeTec < string MMDPass = \"edge\"; > { }\n";
}

}  // namespace fv::tev
