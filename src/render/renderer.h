// OpenGL 3.3 renderer. Every material is drawn with its own GLSL program,
// generated from the TEV stage program decompiled from the game's material
// pipeline (see scene/tev.h). Skinning, morph blending and envelope weighting
// run on the CPU each frame.
#pragma once
#include <glad/gl.h>

#include <string>
#include <vector>

#include "scene/scene.h"
#include "scene/tev.h"

namespace fv {

struct ViewSettings {
    bool textures = true;
    bool lighting = true;
    bool wireframe = false;
    bool skeleton = false;
    bool grid = true;
    bool bounds = false;
    bool cull = true;
    bool shiny = false;
    bool vertexColors = true;
    bool showHidden = false;
    int debugMode = 0;  // 0 shaded 1 normals 2 uv0 3 vertex colour 4 bone weights 5 first stage only
    int selectedMesh = -1, selectedBone = -1, selectedMaterial = -1;
    float bg[3] = {0.16f, 0.17f, 0.2f};
    float lightYaw = 35.f, lightPitch = 40.f;
    float ambient = 0.55f, diffuse = 0.85f;
    std::vector<char> meshVisible;
    std::vector<float> morphOverride;  // <0 = use animation
};

class Renderer {
public:
    struct MatShader {
        tev::Program prog;
        std::string listing, glsl, log;
        GLuint gl = 0;
    };

    bool init();
    void shutdown();
    void setModel(const Model* m, bool reuploadTextures = true);  // rebuilds GPU resources + shaders
    void draw(const Pose& pose, const Mat4& view, const Mat4& proj, const ViewSettings& vs);
    GLuint imageTexture(int image) const { return image >= 0 && size_t(image) < tex_.size() ? tex_[image] : 0; }
    const Model* model() const { return model_; }
    // material index, or -1 for the default material
    const MatShader* shader(int material) const;

private:
    struct GpuMesh {
        GLuint vao = 0, vboStatic = 0, vboDynamic = 0, ebo = 0;
        GLsizei count = 0;
    };
    void freeModel();
    void buildMeshes();
    void buildShaders();
    void drawMesh(size_t i, const Pose& pose, const ViewSettings& vs, bool wire);
    void drawLines(const std::vector<float>& xyzrgb, const Mat4& vp, float width, bool depth);

    const Model* model_ = nullptr;
    std::vector<GpuMesh> meshes_;
    std::vector<GLuint> tex_;
    std::vector<MatShader> shaders_;  // per material, last = default
    GLuint lineProg_ = 0, lineVao_ = 0, lineVbo_ = 0, white_ = 0;
    std::vector<Vec3> pos_, nrm_;
    std::vector<float> dyn_;
    Mat4 view_, proj_;
    Vec3 lightView_;
    ViewSettings vs_;
};

}  // namespace fv
