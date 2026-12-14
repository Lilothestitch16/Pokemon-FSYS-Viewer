#include "renderer.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace fv {

namespace {

const char* kLineVS = R"(#version 330 core
layout(location=0) in vec3 aPos;
layout(location=1) in vec3 aCol;
uniform mat4 uVP;
out vec3 vCol;
void main() { vCol = aCol; gl_Position = uVP * vec4(aPos, 1.0); }
)";
const char* kLineFS = R"(#version 330 core
in vec3 vCol; out vec4 frag;
void main() { frag = vec4(vCol, 1.0); }
)";

GLuint compile(GLenum type, const char* src, std::string* log) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char buf[8192];
        glGetShaderInfoLog(s, sizeof buf, nullptr, buf);
        if (log) *log += buf;
        else std::fprintf(stderr, "shader error: %s\n", buf);
    }
    return s;
}
GLuint link(const char* vs, const char* fs, std::string* log = nullptr) {
    GLuint p = glCreateProgram();
    GLuint a = compile(GL_VERTEX_SHADER, vs, log), b = compile(GL_FRAGMENT_SHADER, fs, log);
    glAttachShader(p, a);
    glAttachShader(p, b);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char buf[8192];
        glGetProgramInfoLog(p, sizeof buf, nullptr, buf);
        if (log) *log += buf;
        else std::fprintf(stderr, "link error: %s\n", buf);
    }
    glDeleteShader(a);
    glDeleteShader(b);
    return p;
}
GLint U(GLuint p, const char* n) { return glGetUniformLocation(p, n); }
GLint U(GLuint p, const std::string& n) { return glGetUniformLocation(p, n.c_str()); }

GLenum glWrap(int w) { return w == 0 ? GL_CLAMP_TO_EDGE : w == 2 ? GL_MIRRORED_REPEAT : GL_REPEAT; }
GLenum glBlendFactor(int f, bool src) {
    switch (f) {
        case 0: return GL_ZERO;
        case 1: return GL_ONE;
        case 2: return src ? GL_DST_COLOR : GL_SRC_COLOR;
        case 3: return src ? GL_ONE_MINUS_DST_COLOR : GL_ONE_MINUS_SRC_COLOR;
        case 4: return GL_SRC_ALPHA;
        case 5: return GL_ONE_MINUS_SRC_ALPHA;
        case 6: return GL_DST_ALPHA;
        case 7: return GL_ONE_MINUS_DST_ALPHA;
    }
    return GL_ONE;
}
GLenum glDepth(int f) {
    static const GLenum t[] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    return f >= 0 && f < 8 ? t[f] : GL_LEQUAL;
}

// Pixel-engine state for a material (port of sysdolphin HSD_SetupPEMode).
struct PEState {
    bool blend = false, subtract = false;
    GLenum src = GL_SRC_ALPHA, dst = GL_ONE_MINUS_SRC_ALPHA;
    bool depthTest = true;
    GLenum depthFunc = GL_LEQUAL;
    bool depthWrite = true, colorWrite = true;
    bool alphaTest = false;
    int comp0 = 7, comp1 = 7, op = 0, ref0 = 0, ref1 = 0;
};
PEState peState(const Material* mt) {
    PEState s;
    if (!mt) return s;
    if (mt->sdr.valid) {  // PBR: translucent when the material alpha is below 1
        s.blend = mt->xlu;
        s.depthWrite = !mt->xlu || (mt->alpha >= 0.999f && mt->alphaCutout);
        if (mt->xlu) { s.alphaTest = true; s.comp0 = 4; s.comp1 = 4; s.op = 0; }  // GREATER 0
        return s;
    }
    if (mt->hasPE) {
        s.colorWrite = mt->peFlags & 1;
        s.blend = mt->blendMode == 1 || mt->blendMode == 3;
        s.subtract = mt->blendMode == 3;
        s.src = s.subtract ? GL_ONE : glBlendFactor(mt->srcFactor, true);
        s.dst = s.subtract ? GL_ONE : glBlendFactor(mt->dstFactor, false);
        s.depthTest = mt->peFlags & 0x10;
        s.depthFunc = glDepth(mt->depthFunc);
        s.depthWrite = mt->peFlags & 0x20;
        s.comp0 = mt->alphaComp0; s.comp1 = mt->alphaComp1; s.op = mt->alphaOp;
        s.ref0 = mt->alphaRef0; s.ref1 = mt->alphaRef1;
        s.alphaTest = !(s.comp0 == 7 && s.comp1 == 7 && (s.op == 0 || s.op == 1));
        return s;
    }
    uint32_t rf = mt->renderFlags;
    bool xlu = rf & (1u << 30), noZ = rf & (1u << 29);
    s.blend = xlu;
    s.depthFunc = (rf & (1u << 27)) ? GL_ALWAYS : GL_LEQUAL;
    s.depthWrite = !noZ;
    if (!noZ && xlu) { s.alphaTest = true; s.comp0 = 4; s.comp1 = 4; s.op = 0; }
    return s;
}

}  // namespace

bool Renderer::init() {
    lineProg_ = link(kLineVS, kLineFS);
    glGenVertexArrays(1, &lineVao_);
    glGenBuffers(1, &lineVbo_);
    glBindVertexArray(lineVao_);
    glBindBuffer(GL_ARRAY_BUFFER, lineVbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 24, nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 24, reinterpret_cast<void*>(12));
    glBindVertexArray(0);
    uint32_t px = 0xFFFFFFFF;
    glGenTextures(1, &white_);
    glBindTexture(GL_TEXTURE_2D, white_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    return lineProg_ != 0;
}

void Renderer::freeModel() {
    for (auto& g : meshes_) {
        glDeleteVertexArrays(1, &g.vao);
        glDeleteBuffers(1, &g.vboStatic);
        glDeleteBuffers(1, &g.vboDynamic);
        glDeleteBuffers(1, &g.ebo);
    }
    meshes_.clear();
    if (!tex_.empty()) glDeleteTextures(GLsizei(tex_.size()), tex_.data());
    tex_.clear();
    for (auto& s : shaders_) glDeleteProgram(s.gl);
    shaders_.clear();
}

void Renderer::shutdown() {
    freeModel();
    glDeleteProgram(lineProg_);
    glDeleteVertexArrays(1, &lineVao_);
    glDeleteBuffers(1, &lineVbo_);
    glDeleteTextures(1, &white_);
}

void Renderer::setModel(const Model* m, bool reuploadTextures) {
    if (!reuploadTextures && m && m->images.size() == tex_.size()) {
        // keep textures, rebuild geometry only
        std::vector<GLuint> keep;
        keep.swap(tex_);
        freeModel();
        tex_.swap(keep);
        model_ = m;
        buildMeshes();
        buildShaders();
        return;
    }
    freeModel();
    model_ = m;
    if (!m) return;
    tex_.resize(m->images.size());
    glGenTextures(GLsizei(tex_.size()), tex_.data());
    for (size_t i = 0; i < m->images.size(); ++i) {
        const Image& im = m->images[i];
        glBindTexture(GL_TEXTURE_2D, tex_[i]);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, im.width, im.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, im.rgba.data());
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    buildMeshes();
    buildShaders();
}

void Renderer::buildShaders() {
    const Model* m = model_;
    shaders_.clear();
    size_t n = m ? m->materials.size() : 0;
    shaders_.resize(n + 1);
    for (size_t i = 0; i <= n; ++i) {
        MatShader& s = shaders_[i];
        const Material* mt = i < n ? &m->materials[i] : nullptr;
        s.prog = tev::build(*m, mt);
        s.listing = s.prog.listing(*m, mt);
        s.glsl = s.prog.glsl();
        s.gl = link(tev::vertexShaderSource(), s.glsl.c_str(), &s.log);
        if (!s.log.empty()) std::fprintf(stderr, "material %zu shader: %s\n", i, s.log.c_str());
    }
}

const Renderer::MatShader* Renderer::shader(int material) const {
    if (shaders_.empty()) return nullptr;
    if (material < 0 || size_t(material) + 1 >= shaders_.size()) return &shaders_.back();
    return &shaders_[material];
}

void Renderer::buildMeshes() {
    const Model* m = model_;
    meshes_.resize(m->meshes.size());
    for (size_t i = 0; i < m->meshes.size(); ++i) {
        const Mesh& me = m->meshes[i];
        GpuMesh& g = meshes_[i];
        std::vector<float> st;
        st.reserve(me.verts.size() * 12);
        for (const Vertex& v : me.verts) {
            for (int k = 0; k < 4; ++k) { st.push_back(v.uv[k].x); st.push_back(v.uv[k].y); }
            st.insert(st.end(), {v.color.x, v.color.y, v.color.z, v.color.w});
        }
        glGenVertexArrays(1, &g.vao);
        glBindVertexArray(g.vao);
        glGenBuffers(1, &g.vboDynamic);
        glBindBuffer(GL_ARRAY_BUFFER, g.vboDynamic);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(me.verts.size() * 7 * sizeof(float)), nullptr, GL_DYNAMIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 28, nullptr);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 28, reinterpret_cast<void*>(12));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, 28, reinterpret_cast<void*>(24));
        glGenBuffers(1, &g.vboStatic);
        glBindBuffer(GL_ARRAY_BUFFER, g.vboStatic);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(st.size() * sizeof(float)), st.data(), GL_STATIC_DRAW);
        for (int k = 0; k < 4; ++k) {
            glEnableVertexAttribArray(3 + k);
            glVertexAttribPointer(3 + k, 2, GL_FLOAT, GL_FALSE, 48, reinterpret_cast<void*>(size_t(k) * 8));
        }
        glEnableVertexAttribArray(7);
        glVertexAttribPointer(7, 4, GL_FLOAT, GL_FALSE, 48, reinterpret_cast<void*>(32));
        glGenBuffers(1, &g.ebo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(me.indices.size() * 4), me.indices.data(), GL_STATIC_DRAW);
        g.count = GLsizei(me.indices.size());
        glBindVertexArray(0);
    }
}

void Renderer::drawLines(const std::vector<float>& v, const Mat4& vp, float width, bool depth) {
    if (v.empty()) return;
    glUseProgram(lineProg_);
    glUniformMatrix4fv(U(lineProg_, "uVP"), 1, GL_FALSE, vp.m);
    glBindVertexArray(lineVao_);
    glBindBuffer(GL_ARRAY_BUFFER, lineVbo_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(v.size() * 4), v.data(), GL_STREAM_DRAW);
    if (!depth) glDisable(GL_DEPTH_TEST);
    glLineWidth(width);
    glDrawArrays(GL_LINES, 0, GLsizei(v.size() / 6));
    glEnable(GL_DEPTH_TEST);
    glBindVertexArray(0);
}

void Renderer::drawMesh(size_t i, const Pose& pose, const ViewSettings& vs, bool wire) {
    const Model& m = *model_;
    const Mesh& me = m.meshes[i];
    const GpuMesh& g = meshes_[i];
    const Material* mt = me.material >= 0 ? &m.materials[me.material] : nullptr;
    const MaterialState* ms = me.material >= 0 && size_t(me.material) < pose.mats.size() ? &pose.mats[me.material] : nullptr;
    const MatShader* sh = shader(me.material);
    if (!sh || !sh->gl) return;
    GLuint p = sh->gl;
    glUseProgram(p);
    glUniformMatrix4fv(U(p, "uView"), 1, GL_FALSE, view_.m);
    glUniformMatrix4fv(U(p, "uProj"), 1, GL_FALSE, proj_.m);
    glUniform3f(U(p, "uLightDir"), lightView_.x, lightView_.y, lightView_.z);
    float d = vs.lighting ? vs.diffuse : 0.f, a = vs.lighting ? vs.ambient : 1.f;
    glUniform3f(U(p, "uLightColor"), d, d, d);
    glUniform3f(U(p, "uAmbLight"), a, a, a);
    glUniform1i(U(p, "uDebug"), vs.debugMode);
    glUniform1i(U(p, "uTextures"), vs.textures);
    glUniform1i(U(p, "uShiny"), vs.shiny && m.hasShiny);
    glUniform4i(U(p, "uShinySwz"), m.shinySwizzle[0], m.shinySwizzle[1], m.shinySwizzle[2], m.shinySwizzle[3]);
    glUniform4f(U(p, "uShinyColor"), m.shinyColor.x, m.shinyColor.y, m.shinyColor.z, m.shinyColor.w);
    static const Material defMat;
    const Material& M = mt ? *mt : defMat;
    glUniform1f(U(p, "uShininess"), M.shininess);
    Vec4 amb = ms ? ms->ambient : M.ambient;
    glUniform4f(U(p, "uMatAmbient"), amb.x, amb.y, amb.z, 1);
    // TEV constants
    const tev::Program& prog = sh->prog;
    std::vector<float> cv;
    for (const tev::Const& c : prog.consts) {
        Vec4 v = mt ? tev::constValue(c, *mt, ms) : tev::constValue(c, defMat, nullptr);
        if (!mt && c.id == tev::ConstId::MatDiffuse) v = {0.8f, 0.8f, 0.8f, 1};
        if (!mt && c.id == tev::ConstId::MatAmbient) v = {0.4f, 0.4f, 0.4f, 1};
        cv.insert(cv.end(), {v.x, v.y, v.z, v.w});
    }
    if (!cv.empty()) glUniform4fv(U(p, "uC"), GLsizei(cv.size() / 4), cv.data());
    // textures + texgen matrices
    for (const tev::TexGen& tg : prog.texgens) {
        if (!mt) break;
        const TexLayer& L = mt->layers[tg.layer];
        int img = ms && size_t(tg.layer) < ms->layers.size() && ms->layers[tg.layer].image >= 0 ? ms->layers[tg.layer].image : L.image;
        glActiveTexture(GLenum(GL_TEXTURE0 + tg.layer));
        glBindTexture(GL_TEXTURE_2D, img >= 0 && size_t(img) < tex_.size() ? tex_[img] : white_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, glWrap(L.wrapS));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, glWrap(L.wrapT));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, L.magFilter == 0 && !mt->sdr.valid ? GL_NEAREST : GL_LINEAR);
        std::string n = std::to_string(tg.layer);
        glUniform1i(U(p, "uTex" + n), tg.layer);
        Mat4 tm = tev::texGenMatrix(prog, tg, *mt, ms, lightView_);
        glUniformMatrix4fv(U(p, "uTexMtx" + n), 1, GL_FALSE, tm.m);
    }
    glActiveTexture(GL_TEXTURE0);
    // pixel engine
    PEState pe = peState(mt);
    glUniform1i(U(p, "uAlphaTest"), pe.alphaTest);
    glUniform1i(U(p, "uAComp0"), pe.comp0);
    glUniform1i(U(p, "uAComp1"), pe.comp1);
    glUniform1i(U(p, "uAOp"), pe.op);
    glUniform1f(U(p, "uARef0"), pe.ref0 / 255.f);
    glUniform1f(U(p, "uARef1"), pe.ref1 / 255.f);
    if (wire) {
        glDisable(GL_BLEND);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
    } else {
        if (pe.blend) {
            glEnable(GL_BLEND);
            glBlendEquation(pe.subtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
            glBlendFunc(pe.src, pe.dst);
        } else {
            glDisable(GL_BLEND);
        }
        if (pe.depthTest) { glEnable(GL_DEPTH_TEST); glDepthFunc(pe.depthFunc); }
        else glDisable(GL_DEPTH_TEST);
        glDepthMask(pe.depthWrite ? GL_TRUE : GL_FALSE);
        glColorMask(pe.colorWrite, pe.colorWrite, pe.colorWrite, GL_TRUE);
    }
    bool sel = int(i) == vs.selectedMesh || (vs.selectedMaterial >= 0 && me.material == vs.selectedMaterial);
    if (wire) glUniform4f(U(p, "uTint"), 0.05f, 0.05f, 0.05f, 1.f);
    else if (sel) glUniform4f(U(p, "uTint"), 1.f, 0.55f, 0.1f, 0.35f);
    else glUniform4f(U(p, "uTint"), 0, 0, 0, 0);
    int cull = vs.cull ? me.cull : 0;
    if (cull == 0) glDisable(GL_CULL_FACE);
    else {
        glEnable(GL_CULL_FACE);
        glCullFace(cull == 1 ? GL_BACK : cull == 2 ? GL_FRONT : GL_FRONT_AND_BACK);
    }
    glBindVertexArray(g.vao);
    glDrawElements(GL_TRIANGLES, g.count, GL_UNSIGNED_INT, nullptr);
    glBindVertexArray(0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glBlendEquation(GL_FUNC_ADD);
}

void Renderer::draw(const Pose& pose, const Mat4& view, const Mat4& proj, const ViewSettings& vs) {
    view_ = view;
    proj_ = proj;
    Mat4 vp = proj * view;
    glEnable(GL_DEPTH_TEST);
    glFrontFace(GL_CW);  // GX front faces are clockwise
    glDepthMask(GL_TRUE);

    if (vs.grid && model_) {
        std::vector<float> g;
        Vec3 mn = model_->bboxMin, mx = model_->bboxMax;
        float ext = std::max({mx.x - mn.x, mx.z - mn.z, mx.y - mn.y, 1.f});
        float step = std::pow(10.f, std::floor(std::log10(ext / 2)));
        int n = 10;
        for (int i = -n; i <= n; ++i) {
            float c = i == 0 ? 0.45f : 0.3f;
            g.insert(g.end(), {i * step, 0, -n * step, c, c, c, i * step, 0, n * step, c, c, c});
            g.insert(g.end(), {-n * step, 0, i * step, c, c, c, n * step, 0, i * step, c, c, c});
        }
        drawLines(g, vp, 1.f, true);
    }
    if (!model_) return;
    const Model& m = *model_;

    float ly = vs.lightYaw * 3.14159265f / 180.f, lp = vs.lightPitch * 3.14159265f / 180.f;
    Vec3 lw = normalize(Vec3(std::sin(ly) * std::cos(lp), std::sin(lp), std::cos(ly) * std::cos(lp)));
    lightView_ = normalize(view.dir(lw));

    // CPU skinning + upload
    Pose local = pose;
    for (size_t i = 0; i < vs.morphOverride.size() && i < local.morph.size(); ++i)
        if (vs.morphOverride[i] >= 0) local.morph[i] = vs.morphOverride[i];
    std::vector<size_t> opaque, xlu;
    for (size_t i = 0; i < m.meshes.size(); ++i) {
        const Mesh& me = m.meshes[i];
        if (i < vs.meshVisible.size() && !vs.meshVisible[i]) continue;
        if (!vs.showHidden && me.ownerBone >= 0 && m.bones[me.ownerBone].hidden) continue;
        skinMesh(m, me, local, pos_, nrm_);
        dyn_.resize(me.verts.size() * 7);
        for (size_t v = 0; v < me.verts.size(); ++v) {
            float* d = &dyn_[v * 7];
            d[0] = pos_[v].x; d[1] = pos_[v].y; d[2] = pos_[v].z;
            d[3] = nrm_[v].x; d[4] = nrm_[v].y; d[5] = nrm_[v].z;
            float w = 0;
            const Vertex& vx = me.verts[v];
            for (int k = 0; k < vx.nInf; ++k)
                if (vx.bone[k] == vs.selectedBone) w += vx.weight[k];
            d[6] = w;
        }
        glBindBuffer(GL_ARRAY_BUFFER, meshes_[i].vboDynamic);
        glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(dyn_.size() * 4), dyn_.data());
        const Material* mt = me.material >= 0 ? &m.materials[me.material] : nullptr;
        (peState(mt).blend ? xlu : opaque).push_back(i);
    }
    for (size_t i : opaque) drawMesh(i, local, vs, false);
    for (size_t i : xlu) drawMesh(i, local, vs, false);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LEQUAL);
    if (vs.wireframe) {
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        glEnable(GL_POLYGON_OFFSET_LINE);
        glPolygonOffset(-1, -1);
        ViewSettings w = vs;
        w.cull = false;
        for (size_t i : opaque) drawMesh(i, local, w, true);
        for (size_t i : xlu) drawMesh(i, local, w, true);
        glDisable(GL_POLYGON_OFFSET_LINE);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    }
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);

    if (vs.skeleton) {
        std::vector<float> l;
        for (size_t i = 0; i < m.bones.size(); ++i) {
            int pa = m.bones[i].parent;
            if (pa < 0) continue;
            Vec3 a = pose.world[pa].translation(), b = pose.world[i].translation();
            bool s = int(i) == vs.selectedBone || pa == vs.selectedBone;
            float r = s ? 1.f : 0.2f, gg = s ? 0.8f : 0.9f, bb = s ? 0.1f : 1.f;
            l.insert(l.end(), {a.x, a.y, a.z, r, gg, bb, b.x, b.y, b.z, r, gg, bb});
        }
        drawLines(l, vp, 2.f, false);
    }
    if (vs.bounds) {
        Vec3 a = m.bboxMin, b = m.bboxMax;
        std::vector<float> l;
        Vec3 c[8] = {{a.x, a.y, a.z}, {b.x, a.y, a.z}, {b.x, b.y, a.z}, {a.x, b.y, a.z},
                     {a.x, a.y, b.z}, {b.x, a.y, b.z}, {b.x, b.y, b.z}, {a.x, b.y, b.z}};
        int e[24] = {0, 1, 1, 2, 2, 3, 3, 0, 4, 5, 5, 6, 6, 7, 7, 4, 0, 4, 1, 5, 2, 6, 3, 7};
        for (int k = 0; k < 24; ++k) l.insert(l.end(), {c[e[k]].x, c[e[k]].y, c[e[k]].z, 1.f, 0.9f, 0.2f});
        drawLines(l, vp, 1.f, true);
    }
}

}  // namespace fv
