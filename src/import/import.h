// Model import: SMD, DAE (COLLADA), FBX, glTF / GLB and PMX files become a
// Model that the viewer, the exporters and the replace-in-archive feature use
// like a game model.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "scene/scene.h"

namespace fv {

// true for .smd .dae .fbx .gltf .glb .pmx
bool isImportable(const std::string& path);

// Reads the file (and, for SMD, the <stem>_*.smd animation files next to it).
// Throws FormatError. `notes` receives what was converted or left out.
std::unique_ptr<Model> importModel(const std::string& path, std::vector<std::string>* notes = nullptr);

// Adds the animations of another file (SMD animation, FBX, glTF, DAE) to a model,
// matching bones by name. Returns the number of animations added.
int importAnimations(Model& m, const std::string& path, std::vector<std::string>* notes = nullptr);

// ---------------------------------------------------------------- internals
// Format readers fill an ImportScene; buildModel() turns it into a Model.
struct IBone {
    std::string name;
    int parent = -1;
    Mat4 local;             // rest pose, relative to the parent
    bool hasBind = false;   // world matrix the meshes were bound with
    Mat4 bindWorld;
};
struct IVert {
    Vec3 p, n;
    Vec2 uv[4];
    Vec4 col{1, 1, 1, 1};
    std::vector<std::pair<int, float>> w;  // bone, weight
};
struct IMorph { std::string name; std::vector<Vec3> pos, nrm; };  // absolute
struct IMesh {
    std::string name;
    int material = -1;
    std::vector<IVert> v;          // positions in the bind pose, world space
    std::vector<uint32_t> tri;     // counter-clockwise front faces
    int uvCount = 1;
    bool hasColor = false;
    bool hasNormals = true;
    bool doubleSided = false;
    bool hidden = false;
    std::vector<IMorph> morphs;
};
struct IMat {
    std::string name;
    Vec4 diffuse{1, 1, 1, 1};
    Vec4 ambient{0.6f, 0.6f, 0.6f, 1};
    Vec4 specular{0, 0, 0, 1};
    float shininess = 20;
    int image = -1, uvSet = 0, wrapS = 1, wrapT = 1;  // wrap: 0 clamp 1 repeat 2 mirror
    bool blend = false, mask = false, unlit = false, vertexColor = false;
};
struct IImage { std::string name; std::vector<uint8_t> rgba; int w = 0, h = 0; };
struct IAnim {
    std::string name;
    float fps = 30;
    int frames = 1;
    std::vector<std::vector<Mat4>> local;  // [bone][frame]; empty: the bone keeps its rest pose
};
struct ImportScene {
    std::string container;  // "FBX", "glTF"...
    std::vector<IBone> bones;
    std::vector<IMesh> meshes;
    std::vector<IMat> mats;
    std::vector<IImage> images;
    std::vector<IAnim> anims;
    std::vector<std::string> notes;
};

std::unique_ptr<Model> buildModel(ImportScene& s, const std::string& name);
// rotate the whole scene (bones, meshes, animations) by A, applied in world space
void transformScene(ImportScene& s, const Mat4& A);
// world rest matrices of the scene's bones
std::vector<Mat4> restWorld(const ImportScene& s);
// loads a PNG/TGA/BMP/JPG from memory or a file; false if it cannot be decoded
bool loadImage(const std::vector<uint8_t>& bytes, IImage& out);
bool loadImageFile(const std::string& path, IImage& out);

void readSmd(const std::string& path, ImportScene& s);
void readSmdAnimation(const std::string& path, ImportScene& s, const std::string& name);
void readDae(const std::string& path, ImportScene& s);
void readFbx(const std::string& path, ImportScene& s);
void readGltf(const std::string& path, ImportScene& s);
void readPmx(const std::string& path, ImportScene& s);

}  // namespace fv
