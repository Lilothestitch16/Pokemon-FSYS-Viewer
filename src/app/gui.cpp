// Interactive viewer / editor (GLFW + Dear ImGui) and the offscreen renderer.
#include <glad/gl.h>
#include <GLFW/glfw3.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <sstream>
#include <unordered_map>

#include "app.h"
#include "app/native_dialog.h"
#include "export/brres.h"
#include "export/collada.h"
#include "export/fbx.h"
#include "export/gltf.h"
#include "export/smd.h"
#include "edit/replace_model.h"
#include "import/import.h"
#include "export/mmd.h"
#include "export/exporters.h"
#include "formats/gxtexture.h"
#include "imgui.h"
#include "imgui_internal.h"  // settings handler: panel sizes are kept in imgui.ini
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "render/renderer.h"
#include "scene/document.h"
#include "scene/tpose_ref.h"
#include "util/image_io.h"

namespace fs = std::filesystem;

namespace fv {

namespace {

constexpr float kPi = 3.14159265358979f;

struct Camera {
    float yaw = 30.f, pitch = 15.f, dist = 100.f, fov = 40.f;
    Vec3 target;
    Vec3 eye() const {
        float y = yaw * kPi / 180.f, p = pitch * kPi / 180.f;
        return target + Vec3(std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p)) * dist;
    }
    Mat4 view() const { return Mat4::lookAt(eye(), target, {0, 1, 0}); }
    Mat4 proj(float aspect) const { return Mat4::perspective(fov * kPi / 180.f, aspect, dist * 0.01f, dist * 20.f); }
    // frames the model's stored bounds, or the bounds of a given pose
    void frame(const Model& m, const Pose* pose = nullptr) {
        Vec3 mn = m.bboxMin, mx = m.bboxMax;
        if (pose) {
            Vec3 a(1e30f, 1e30f, 1e30f), b(-1e30f, -1e30f, -1e30f);
            std::vector<Vec3> pos, nrm;
            for (const Mesh& me : m.meshes) {
                if (me.ownerBone >= 0 && m.bones[me.ownerBone].hidden) continue;
                skinMesh(m, me, *pose, pos, nrm);
                for (const Vec3& v : pos)
                    for (int k = 0; k < 3; ++k) { a[k] = std::min(a[k], v[k]); b[k] = std::max(b[k], v[k]); }
            }
            if (a.x <= b.x) { mn = a; mx = b; }
        }
        Vec3 c = (mn + mx) * 0.5f;
        float r = std::max(length(mx - mn) * 0.5f, 0.01f);
        target = c;
        dist = r / std::sin(fov * kPi / 360.f) * 1.05f;
    }
};

enum class Sel { None, Entry, Container, Bone, Mesh, Material, Texture, Anim };

const char* kDebugModes[] = {"Shaded", "Normals", "UV0", "Vertex colour", "Bone weights (selected bone)", "First TEV stage only"};

// ------------------------------------------------------------ file dialog
// The system's file dialog (Windows Explorer dialog, zenity / kdialog on Linux) with
// file-type filters; the built-in ImGui dialog below is the fallback, or the choice
// when "Use the system file dialog" is off (View menu).
struct FileDialog {
    bool open = false;
    bool save = false;
    bool pendingNative = false;
    bool useNative = true;
    void* owner = nullptr;  // HWND on Windows
    std::string title, dir, name, filter, result;
    int purpose = 0;
    void show(const std::string& t, bool isSave, int purp, const std::string& startDir, const std::string& defName,
              const std::string& filt) {
        title = t; save = isSave; purpose = purp; filter = filt; name = defName;
        dir = startDir.empty() ? fs::current_path().string() : startDir;
        if (useNative) {
            pendingNative = true;  // shown from draw(), outside the menu that asked for it
            return;
        }
        open = true;
        ImGui::OpenPopup("##filedlg");
    }

    static const char* describe(const std::string& ext) {
        static const std::pair<const char*, const char*> known[] = {
            {".fsys", "FSYS archives"}, {".pkx", "PKX models"}, {".dat", "HSD DAT models"}, {".sdr", "SDR models (Battle Revolution)"},
            {".bin", "Raw entries"}, {".glb", "glTF binary"}, {".gltf", "glTF"}, {".obj", "Wavefront OBJ"}, {".brres", "Brawl BRRES"},
            {".dae", "COLLADA"}, {".fbx", "FBX"}, {".smd", "Valve SMD"}, {".pmx", "MikuMikuDance PMX"}, {".pmx", "MikuMikuDance PMX"}, {".png", "PNG images"}, {".tga", "TGA images"},
            {".bmp", "BMP images"}, {".jpg", "JPEG images"}, {".jpeg", "JPEG images"}};
        for (auto& k : known) if (ext == k.first) return k.second;
        return nullptr;
    }
    std::vector<FileFilter> filters(std::string& defExt) const {
        std::vector<std::string> exts;
        std::istringstream ss(filter);
        for (std::string e; ss >> e;) if (e != "<none>" && !e.empty() && e[0] == '.') exts.push_back(e);
        std::vector<FileFilter> r;
        defExt = exts.empty() ? "" : exts[0].substr(1);
        if (exts.size() > 1 && !save) {
            FileFilter all{"All Supported Formats", {}};
            for (auto& e : exts) all.patterns.push_back("*" + e);
            r.push_back(all);
        }
        // one entry per type; extensions with the same description share it (.jpg / .jpeg)
        for (auto& e : exts) {
            const char* d = describe(e);
            std::string n = d ? d : (e.substr(1) + " files");
            bool merged = false;
            for (auto& f : r) if (f.name == n) { f.patterns.push_back("*" + e); merged = true; }
            if (!merged) r.push_back({n, {"*" + e}});
        }
        r.push_back({"All Files", {"*.*"}});
        return r;
    }
    // returns true when a path was chosen
    bool draw() {
        bool chosen = false;
        if (pendingNative) {
            pendingNative = false;
            std::string defExt, out;
            std::vector<FileFilter> f = filters(defExt);
            DialogResult r = nativeFileDialog(owner, save ? DialogKind::Save : DialogKind::Open, title, dir, name, f, defExt, out);
            if (r == DialogResult::Chosen) { result = out; return true; }
            if (r == DialogResult::Cancelled) return false;
            open = true;  // no system dialog here: use the built-in one
            ImGui::OpenPopup("##filedlg");
        }
        ImGui::SetNextWindowSize(ImVec2(640, 460), ImGuiCond_Appearing);
        if (ImGui::BeginPopupModal("##filedlg", nullptr, ImGuiWindowFlags_NoTitleBar)) {
            ImGui::TextUnformatted(title.c_str());
            ImGui::Separator();
            char buf[1024];
            std::snprintf(buf, sizeof buf, "%s", dir.c_str());
            ImGui::SetNextItemWidth(-60);
            if (ImGui::InputText("##dir", buf, sizeof buf, ImGuiInputTextFlags_EnterReturnsTrue) && fs::is_directory(buf))
                dir = buf;
            ImGui::SameLine();
            if (ImGui::Button("Up")) dir = fs::path(dir).parent_path().string();
            ImGui::BeginChild("##list", ImVec2(0, -60), true);
            std::error_code ec;
            std::vector<fs::directory_entry> ents;
            for (auto& e : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) ents.push_back(e);
            std::sort(ents.begin(), ents.end(), [](auto& a, auto& b) {
                if (a.is_directory() != b.is_directory()) return a.is_directory();
                return a.path().filename().string() < b.path().filename().string();
            });
            for (auto& e : ents) {
                std::string n = e.path().filename().string();
                if (!n.empty() && n[0] == '.') continue;
                bool isDir = e.is_directory(ec);
                if (!isDir && !filter.empty()) {
                    std::string ext = e.path().extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
                    if (filter.find(ext.empty() ? "<none>" : ext) == std::string::npos) continue;
                }
                std::string label = (isDir ? "[dir] " : "      ") + n;
                if (ImGui::Selectable(label.c_str(), !isDir && n == name, ImGuiSelectableFlags_AllowDoubleClick)) {
                    if (isDir) { if (ImGui::IsMouseDoubleClicked(0)) dir = e.path().string(); }
                    else {
                        name = n;
                        if (ImGui::IsMouseDoubleClicked(0)) { result = e.path().string(); chosen = true; }
                    }
                }
            }
            ImGui::EndChild();
            std::snprintf(buf, sizeof buf, "%s", name.c_str());
            ImGui::SetNextItemWidth(-160);
            if (ImGui::InputText("##name", buf, sizeof buf)) name = buf;
            ImGui::SameLine();
            if (ImGui::Button(save ? "Save" : "Open", ImVec2(70, 0)) && !name.empty()) {
                fs::path p(name);
                result = p.is_absolute() ? p.string() : (fs::path(dir) / p).string();
                chosen = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(70, 0))) { open = false; ImGui::CloseCurrentPopup(); }
            if (chosen) { open = false; ImGui::CloseCurrentPopup(); }
            ImGui::EndPopup();
        }
        return chosen;
    }
};

enum DialogPurpose { DP_OPEN = 1, DP_SAVEAS, DP_GLTF, DP_OBJ, DP_TEXDIR, DP_IMPORT_TEX, DP_EXPORT_TEX, DP_EXPORT_RAW, DP_IMPORT_RAW, DP_BRRES, DP_DAE, DP_PMX, DP_TPOSE_REF, DP_FBX, DP_GLTF_TEXT, DP_SMD, DP_REPLACE, DP_IMPORT_ANIMS };

struct App {
    GLFWwindow* win = nullptr;
    Renderer R;
    std::unique_ptr<Document> doc;
    int entry = -1;
    ViewSettings vs;
    Camera cam;
    Pose pose;
    int anim = -1;
    bool tposeOn = true;
    bool daeCurrentAnim = false, daeAllAnims = false, pmxEffects = true, pmxHidden = true, pmxFxPerMaterial = false;
    float exportScale = 1.f;
    int fbxAnims = 0;  // 0 all, 1 current, 2 none
    bool fbxEmbed = true;
    bool glbHidden = true, gltfEmbed = false, smdZUp = true;
    bool replaceTextures = true, replaceMatching = true;
    int smdMaxWeights = 4;
    // export file name: PBR entries are called entry_N, their root bone has the Pokemon's name
    std::string exportName() {
        const Model* mm = model();
        if (!mm) return "model";
        if (mm->name.rfind("entry_", 0) == 0 && !mm->bones.empty() && !mm->bones[0].name.empty()) return mm->bones[0].name;
        return mm->name;
    }   // show the bind (T) pose (default when the model has one)
    BrresOptions brawlOpt;  // which Brawl animation files to write
    bool brawlAllEntries = false;
    int texExportFormat = 0;  // 0 PNG, 1 TGA, 2 DDS, 3 TEX0 (TexFileFormat order)  // every model entry (normal + shiny) in one BRRES
    char bonePrefixBuf[64] = "", matPrefixBuf[64] = "", vtxPrefixBuf[64] = "", nrmPrefixBuf[64] = "", clrPrefixBuf[64] = "";
    float frame = 0;
    bool playing = true, loop = true;
    float speed = 1.f;
    Sel sel = Sel::None;
    int selIdx = -1, selSub = -1;
    int selCurveTrack = -1, selCurve = -1;
    struct Snap { int entry; Bytes data; std::vector<std::pair<int, Bytes>> more; };
    std::vector<Snap> undo, redo;
    std::string status;
    // skeleton editing
    struct BoneDialog { bool open = false; bool atBone = false; int newParent = -1; char filter[64] = ""; BoneEdit::Op op = BoneEdit::Op::Rename; int bone = -1; char name[64] = ""; float t[3] = {0, 0, 0}, r[3] = {0, 0, 0}, s[3] = {1, 1, 1}; } boneDlg;
    std::vector<std::string> lastBoneNotes;
    bool boneEditAllMatching = true;  // also edit models with the same skeleton (normal + shiny)
    float alphaDrag = -1;             // material alpha slider value while it is being dragged
    std::string lastBoneEdit;
    FileDialog dlg;
    std::string pendingDrop;
    float texZoom = 1.f;
    bool keepPalette = false;
    // Edits are queued and applied after the UI pass: applying one re-parses
    // the model, which would invalidate references held by the widgets.
    std::vector<std::function<void()>> pending;
    bool pendingTextures = false;
    bool undoPushed = false;
    void queue(std::function<void()> fn, bool textures = false) {
        pending.push_back(std::move(fn));
        pendingTextures |= textures;
    }
    void applyPending() {
        if (pending.empty()) return;
        auto list = std::move(pending);
        pending.clear();
        for (auto& fn : list) {
            try { fn(); } catch (const std::exception& e) { setStatus(std::string("Edit failed: ") + e.what()); }
        }
        refreshAfterEdit(pendingTextures);
        pendingTextures = false;
    }
    bool showDemo = false, showHelp = false;
    // viewport rect (pixels)
    float vpX = 0, vpY = 0, vpW = 1, vpH = 1;

    Model* model() { return doc && entry >= 0 && doc->models[entry].model ? doc->models[entry].model.get() : nullptr; }

    void setStatus(const std::string& s) { status = s; }

    void load(const std::string& path) {
        try {
            auto d = Document::open(path);
            doc = std::move(d);
            entry = -1;
            for (size_t i = 0; i < doc->models.size(); ++i)
                if (doc->models[i].model) { entry = int(i); break; }
            undo.clear(); redo.clear();
            selectEntry(entry, true);
            if (doc->imported) {
                std::string msg = "Opened " + path + " (" + (model() ? model()->container : std::string("model")) + ")";
                for (auto& n : doc->importNotes) msg += "; " + n;
                setStatus(msg + ". View and export it, or open a game archive and use File > Replace model.");
            } else {
                setStatus("Opened " + path + " (" + gameName(doc->game) + ")");
            }
            glfwSetWindowTitle(win, ("fsysview - " + fs::path(path).filename().string()).c_str());
        } catch (const std::exception& e) {
            setStatus(std::string("Open failed: ") + e.what());
        }
    }

    void selectEntry(int e, bool reframe) {
        entry = e;
        sel = Sel::Entry; selIdx = e; selSub = -1;
        Model* m = model();
        R.setModel(m);
        vs.meshVisible.assign(m ? m->meshes.size() : 0, 1);
        vs.morphOverride.assign(m ? m->meshes.size() : 0, -1.f);
        vs.selectedBone = vs.selectedMesh = vs.selectedMaterial = -1;
        anim = m && !m->anims.empty() ? 0 : -1;
        frame = 0;
        tposeOn = m && hasTPose(*m);  // models open in their T-pose
        if (m && reframe) {
            if (tposeOn) { Pose tp; tPose(*m, tp); cam.frame(*m, &tp); }
            else cam.frame(*m);
        }
    }

    void refreshAfterEdit(bool textures) {
        Model* m = model();
        R.setModel(m, textures);
        if (m) {
            vs.meshVisible.resize(m->meshes.size(), 1);
            vs.morphOverride.resize(m->meshes.size(), -1.f);
            if (anim >= int(m->anims.size())) anim = int(m->anims.size()) - 1;
        }
    }

    void pushUndo(const std::vector<int>& also = {}) {
        if (!doc || entry < 0) return;
        Snap sn{entry, doc->entryData(entry), {}};
        for (int e : also) sn.more.push_back({e, doc->entryData(e)});
        undo.push_back(std::move(sn));
        if (undo.size() > 48) undo.erase(undo.begin());
        redo.clear();
    }
    void doUndo(bool isRedo) {
        auto& from = isRedo ? redo : undo;
        auto& to = isRedo ? undo : redo;
        if (from.empty() || !doc) return;
        Snap s = std::move(from.back());
        from.pop_back();
        Snap back{s.entry, doc->entryData(s.entry), {}};
        for (auto& [e, d] : s.more) back.more.push_back({e, doc->entryData(e)});
        to.push_back(std::move(back));
        for (auto& [e, d] : s.more) doc->replaceEntry(e, d);
        doc->replaceEntry(s.entry, s.data);
        if (s.entry != entry) selectEntry(s.entry, false);
        refreshAfterEdit(true);
        setStatus(isRedo ? "Redo" : "Undo");
    }

    // Skeleton edits run through the edit queue (they re-parse the model).
    void boneEdit(BoneEdit e) {
        queue([this, e] {
            if (!doc || entry < 0) return;
            std::vector<int> also = boneEditAllMatching ? doc->matchingSkeletons(entry) : std::vector<int>();
            pushUndo(also);
            try {
                BoneEditResult r = doc->editBones(entry, e, boneEditAllMatching);
                lastBoneEdit = r.message;
                lastBoneNotes = r.warnings;
                setStatus(r.message + (r.warnings.empty() ? "" : "  (" + std::to_string(r.warnings.size()) + " note(s) in the bone panel)"));
                Model* m = model();
                vs.selectedBone = -1;
                sel = Sel::Entry; selIdx = entry;
                if (m) {
                    int nb = r.newBoneName.empty() ? -1 : findBone(*m, r.newBoneName);
                    if (nb >= 0) { sel = Sel::Bone; selIdx = nb; vs.selectedBone = nb; }
                }
            } catch (...) {
                undo.pop_back();
                throw;
            }
        }, true);
    }
    void openBoneDialog(BoneEdit::Op op, int bone) {
        const Model* m = model();
        if (!m) return;
        boneDlg = BoneDialog();
        boneDlg.open = true;
        boneDlg.op = op;
        boneDlg.bone = bone;
        std::string n = op == BoneEdit::Op::Rename ? m->bones[size_t(bone)].name
                        : op == BoneEdit::Op::Add ? "new_bone"
                        : op == BoneEdit::Op::InsertParent ? m->bones[size_t(bone)].name + "_parent"
                                                           : m->bones[size_t(bone)].name + "_copy";
        boneDlg.atBone = op == BoneEdit::Op::InsertParent;
        std::snprintf(boneDlg.name, sizeof boneDlg.name, "%s", n.c_str());
    }
    // position among the bone's siblings: -1 first, 1 last, 0 between, 2 only child
    int siblingPlace(int b) {
        const Model* m = model();
        int p = m->bones[size_t(b)].parent;
        std::vector<int> sib;
        if (p >= 0) sib = m->bones[size_t(p)].children;
        else for (size_t i = 0; i < m->bones.size(); ++i) if (m->bones[i].parent < 0) sib.push_back(int(i));
        if (sib.size() < 2) return 2;
        if (sib.front() == b) return -1;
        if (sib.back() == b) return 1;
        return 0;
    }
    void reorderBone(int bone, int delta) {
        BoneEdit e;
        e.op = BoneEdit::Op::Reorder;
        e.bone = bone;
        e.delta = delta;
        boneEdit(e);
    }
    void removeBone(int bone, RemoveMode mode) {
        BoneEdit e;
        e.op = BoneEdit::Op::Remove;
        e.bone = bone;
        e.mode = mode;
        boneEdit(e);
    }
    // right-click menu / inspector buttons
    void boneMenuItems(int b) {
        const Model* m = model();
        if (!m) return;
        bool root = m->bones[size_t(b)].parent < 0;
        ImGui::TextDisabled("%s", m->bones[size_t(b)].name.c_str());
        if (doc && !doc->matchingSkeletons(entry).empty()) {
            ImGui::MenuItem("Edit matching models too (normal + shiny)", nullptr, &boneEditAllMatching);
            ImGui::Separator();
        }
        if (ImGui::MenuItem("Rename...")) openBoneDialog(BoneEdit::Op::Rename, b);
        if (ImGui::MenuItem("Add child bone...")) openBoneDialog(BoneEdit::Op::Add, b);
        if (ImGui::MenuItem("Insert parent bone...")) openBoneDialog(BoneEdit::Op::InsertParent, b);
        if (ImGui::MenuItem("Move to another parent...", nullptr, false, !root)) openBoneDialog(BoneEdit::Op::Move, b);
        int place = siblingPlace(b);
        if (ImGui::MenuItem("Move up", "Alt+Up", false, place == 0 || place == 1)) reorderBone(b, -1);
        if (ImGui::MenuItem("Move down", "Alt+Down", false, place == 0 || place == -1)) reorderBone(b, 1);
        if (ImGui::MenuItem("Duplicate...", nullptr, false, !root)) openBoneDialog(BoneEdit::Op::Duplicate, b);
        if (ImGui::MenuItem("Duplicate with children", nullptr, false, !root)) {
            BoneEdit e; e.op = BoneEdit::Op::Duplicate; e.bone = b; e.withChildren = true; boneEdit(e);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Remove (parts and children move to the parent)", nullptr, false, !root)) removeBone(b, RemoveMode::MoveToParent);
        if (ImGui::MenuItem("Remove and delete the parts weighted only to it", nullptr, false, !root)) removeBone(b, RemoveMode::DeleteParts);
    }
    void boneDialog() {
        if (boneDlg.open && !ImGui::IsPopupOpen("Bone##edit")) ImGui::OpenPopup("Bone##edit");
        if (!ImGui::BeginPopupModal("Bone##edit", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
        const Model* m = model();
        if (!m || boneDlg.bone < 0 || boneDlg.bone >= int(m->bones.size())) { boneDlg.open = false; ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
        const std::string& target = m->bones[size_t(boneDlg.bone)].name;
        bool add = boneDlg.op == BoneEdit::Op::Add, ins = boneDlg.op == BoneEdit::Op::InsertParent;
        ImGui::Text("%s %s", add ? "New child of" : ins ? "New parent for" : boneDlg.op == BoneEdit::Op::Move ? "Move" : boneDlg.op == BoneEdit::Op::Rename ? "Rename" : "Duplicate", target.c_str());
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool enter = false;
        bool mv = boneDlg.op == BoneEdit::Op::Move;
        if (mv) {
            // pick the new parent: any bone that is not the bone itself, below it, or its current parent
            std::vector<char> below(m->bones.size(), 0);
            std::function<void(int)> mk = [&](int x) { below[size_t(x)] = 1; for (int k : m->bones[size_t(x)].children) mk(k); };
            mk(boneDlg.bone);
            ImGui::InputText("Filter", boneDlg.filter, sizeof boneDlg.filter);
            if (ImGui::BeginListBox("New parent", ImVec2(320, 260))) {
                for (size_t i = 0; i < m->bones.size(); ++i) {
                    const Bone& bn = m->bones[i];
                    if (below[i] || int(i) == m->bones[size_t(boneDlg.bone)].parent) continue;
                    if (boneDlg.filter[0] && bn.name.find(boneDlg.filter) == std::string::npos) continue;
                    if (bn.kind == BoneKind::SdrMesh || bn.kind == BoneKind::SdrOther) continue;
                    if (ImGui::Selectable((std::to_string(i) + "  " + bn.name).c_str(), boneDlg.newParent == int(i), ImGuiSelectableFlags_AllowDoubleClick)) {
                        boneDlg.newParent = int(i);
                        if (ImGui::IsMouseDoubleClicked(0)) enter = true;
                    }
                }
                ImGui::EndListBox();
            }
            ImGui::TextDisabled("%s keeps its world transform; its animation is re-baked\nrelative to the new parent. Tip: you can also drag a bone onto\nanother one in the scene tree.", target.c_str());
        } else {
            enter = ImGui::InputText("Name", boneDlg.name, sizeof boneDlg.name, ImGuiInputTextFlags_EnterReturnsTrue);
        }
        if (ins) {
            int par = m->bones[size_t(boneDlg.bone)].parent;
            ImGui::Checkbox("Place at the bone's position", &boneDlg.atBone);
            if (!boneDlg.atBone) {
                ImGui::TextDisabled("Rest pose relative to %s", par >= 0 ? m->bones[size_t(par)].name.c_str() : "the model origin");
                ImGui::DragFloat3("Position", boneDlg.t, 0.05f);
                ImGui::DragFloat3("Rotation (deg)", boneDlg.r, 0.5f);
                ImGui::DragFloat3("Scale", boneDlg.s, 0.01f);
            }
            ImGui::TextDisabled("%s keeps its world transform and its animation.", target.c_str());
        }
        if (add) {
            ImGui::TextDisabled("Rest pose relative to %s", target.c_str());
            ImGui::DragFloat3("Position", boneDlg.t, 0.05f);
            ImGui::DragFloat3("Rotation (deg)", boneDlg.r, 0.5f);
            ImGui::DragFloat3("Scale", boneDlg.s, 0.01f);
        }
        if (boneDlg.op == BoneEdit::Op::Duplicate) ImGui::TextDisabled("The copy keeps the joint's animation; meshes stay with the original.");
        bool ok = ImGui::Button("OK") || enter;
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) { boneDlg.open = false; ImGui::CloseCurrentPopup(); }
        if (ok && boneDlg.op == BoneEdit::Op::Move && boneDlg.newParent >= 0) {
            BoneEdit e;
            e.op = BoneEdit::Op::Move;
            e.bone = boneDlg.bone;
            e.newParent = boneDlg.newParent;
            boneEdit(e);
            boneDlg.open = false;
            ImGui::CloseCurrentPopup();
        } else if (ok && boneDlg.op != BoneEdit::Op::Move && boneDlg.name[0]) {
            BoneEdit e;
            e.op = boneDlg.op;
            e.bone = boneDlg.bone;
            e.name = boneDlg.name;
            e.trans = {boneDlg.t[0], boneDlg.t[1], boneDlg.t[2]};
            e.rot = Vec3(boneDlg.r[0], boneDlg.r[1], boneDlg.r[2]) * (kPi / 180.f);
            e.scale = {boneDlg.s[0], boneDlg.s[1], boneDlg.s[2]};
            e.atBone = ins && boneDlg.atBone;
            boneEdit(e);
            boneDlg.open = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void saveTo(const std::string& path) {
        try {
            doc->save(path);
            doc->path = path;
            setStatus("Saved " + path);
        } catch (const std::exception& e) {
            setStatus(std::string("Save failed: ") + e.what());
        }
    }

    // ---------------------------------------------------------- fields
    bool drawFields(const Fields& fields, bool textures = false) {
        if (!doc || entry < 0) return false;
        bool changed = false;
        for (size_t i = 0; i < fields.size(); ++i) {
            const Field& f = fields[i];
            ImGui::PushID(int(f.offset * 31 + i));
            ImGui::SetNextItemWidth(-140);
            bool commit = false;
            double nv = 0;
            if (f.readOnly) ImGui::BeginDisabled();
            switch (f.type) {
                case FieldType::RGBA8: case FieldType::RGB8: {
                    float c[4];
                    doc->readColor(entry, f, c);
                    bool ch = f.type == FieldType::RGB8 ? ImGui::ColorEdit3(f.label.c_str(), c) : ImGui::ColorEdit4(f.label.c_str(), c, ImGuiColorEditFlags_AlphaBar);
                    if (ImGui::IsItemActivated()) pushUndo();
                    if (ch) {
                        Field fc = f;
                        std::array<float, 4> cc{c[0], c[1], c[2], c[3]};
                        int e = entry;
                        queue([this, fc, cc, e] { doc->writeColor(e, fc, cc.data()); }, textures);
                        changed = true;
                    }
                    break;
                }
                case FieldType::F32: {
                    float v = float(doc->readField(entry, f));
                    if (ImGui::DragFloat(f.label.c_str(), &v, std::max(0.001f, std::fabs(v) * 0.005f), 0, 0, "%.5g")) { commit = true; nv = v; }
                    if (ImGui::IsItemActivated()) pushUndo();
                    break;
                }
                case FieldType::Angle: {
                    float v = float(doc->readField(entry, f)) * 180.f / kPi;
                    if (ImGui::DragFloat(f.label.c_str(), &v, 0.5f, 0, 0, "%.3f deg")) { commit = true; nv = v * kPi / 180.f; }
                    if (ImGui::IsItemActivated()) pushUndo();
                    break;
                }
                default: {
                    uint32_t v = uint32_t(doc->readField(entry, f));
                    bool hex = f.type == FieldType::Hex32 || f.type == FieldType::Hex16;
                    ImGuiDataType dt = ImGuiDataType_U32;
                    if (ImGui::InputScalar(f.label.c_str(), dt, &v, nullptr, nullptr, hex ? "%08X" : "%u",
                                           hex ? ImGuiInputTextFlags_CharsHexadecimal : 0)) {}
                    if (ImGui::IsItemDeactivatedAfterEdit()) { pushUndo(); commit = true; nv = v; }
                    break;
                }
            }
            if (f.readOnly) ImGui::EndDisabled();
            if (!f.tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", f.tip.c_str());
            if (commit) {
                Field fc = f;
                int e = entry;
                queue([this, fc, nv, e] { doc->writeField(e, fc, nv); }, textures);
                changed = true;
            }
            ImGui::PopID();
        }
        return changed;
    }

    // ------------------------------------------------------------ panels
    void menu() {
        if (!ImGui::BeginMainMenuBar()) return;
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("Open...", "Ctrl+O")) dlg.show("Open FSYS / PKX / DAT / SDR or a model (SMD, DAE, FBX, glTF, GLB, PMX)", false, DP_OPEN, doc ? fs::path(doc->path).parent_path().string() : "", "", ".fsys .pkx .dat .sdr .bin .smd .dae .fbx .gltf .glb .pmx <none>");
            bool has = doc != nullptr && !doc->imported;
            if (ImGui::MenuItem("Save", "Ctrl+S", false, has)) saveTo(doc->path);
            if (ImGui::MenuItem("Save as...", nullptr, false, has))
                dlg.show("Save archive as", true, DP_SAVEAS, fs::path(doc->path).parent_path().string(), fs::path(doc->path).filename().string(), "");
            ImGui::Separator();
            bool gameModel = has && model() != nullptr;
            if (ImGui::MenuItem("Replace model with an imported file (SMD, DAE, FBX, glTF, GLB, PMX)...", nullptr, false, gameModel))
                dlg.show("Replace the game model with", false, DP_REPLACE, fs::path(doc->path).parent_path().string(), "", ".smd .dae .fbx .gltf .glb .pmx");
            if (ImGui::BeginMenu("Replace options", gameModel)) {
                ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
                ImGui::MenuItem("Re-encode changed base textures", nullptr, &replaceTextures);
                ImGui::MenuItem("Also replace models with the same skeleton (shiny)", nullptr, &replaceMatching);
                ImGui::PopItemFlag();
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Add animations from a file...", nullptr, false, doc && doc->imported && model()))
                dlg.show("Add animations (SMD, DAE, FBX, glTF, GLB)", false, DP_IMPORT_ANIMS, fs::path(doc->path).parent_path().string(), "", ".smd .dae .fbx .gltf .glb");
            ImGui::Separator();
            bool hm = model() != nullptr;
            if (ImGui::MenuItem("Export glTF (.gltf)...", nullptr, false, hm))
                dlg.show("Export glTF (JSON)", true, DP_GLTF_TEXT, fs::path(doc->path).parent_path().string(), exportName() + ".gltf", ".gltf");
            if (ImGui::MenuItem("Export GLB (.glb)...", nullptr, false, hm))
                dlg.show("Export GLB (binary glTF)", true, DP_GLTF, fs::path(doc->path).parent_path().string(), exportName() + ".glb", ".glb");
            if (ImGui::MenuItem("Export OBJ (current pose)...", nullptr, false, hm))
                dlg.show("Export Wavefront OBJ", true, DP_OBJ, fs::path(doc->path).parent_path().string(), model()->name + ".obj", ".obj");
            if (ImGui::BeginMenu("Brawl export contents")) {
                ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
                ImGui::MenuItem("Animations", nullptr, &brawlOpt.animations);
                ImGui::BeginDisabled(!brawlOpt.animations);
                ImGui::MenuItem("  CHR0 v4  bones", nullptr, &brawlOpt.chr0);
                ImGui::MenuItem("  SRT0 v4  texture scroll / scale / rotation", nullptr, &brawlOpt.srt0);
                ImGui::MenuItem("  PAT0 v3  texture swaps", nullptr, &brawlOpt.texturePatterns);
                ImGui::MenuItem("  CLR0 v3  material colours", nullptr, &brawlOpt.clr0);
                ImGui::MenuItem("  VIS0 v3  bone visibility", nullptr, &brawlOpt.vis0);
                ImGui::MenuItem("  SHP0 v3  morph targets", nullptr, &brawlOpt.shp0);
                ImGui::EndDisabled();
                ImGui::Separator();
                ImGui::MenuItem("Triangle strips (tristripper)", nullptr, &brawlOpt.triStrip);
                ImGui::MenuItem("All entries in one BRRES (entry_0 + entry_1, normal + shiny)", nullptr, &brawlAllEntries);
                ImGui::MenuItem("Game shaders (decompiled TEV)", nullptr, &brawlOpt.gameShaders);
                ImGui::MenuItem("All UV layers (also those no texture uses)", nullptr, &brawlOpt.allUvLayers);
                ImGui::MenuItem("Fold UVs into 0-1 (safe to edit in BrawlBox)", nullptr, &brawlOpt.foldUvs);
                ImGui::Separator();
                textureOptimizeUi();
                ImGui::TextUnformatted("Lighting brightness");
                ImGui::SameLine();
                for (int k : {1, 2, 4}) {
                    char lbl[8];
                    std::snprintf(lbl, sizeof lbl, "x%d", k);
                    if (ImGui::RadioButton(lbl, brawlOpt.lightScale == k)) brawlOpt.lightScale = k;
                    if (k != 4) ImGui::SameLine();
                }
                if (ImGui::IsItemHovered() || ImGui::IsItemHovered())
                    ImGui::SetTooltip("Brawl's stage lights and BrawlBox's preview light are dimmer than the game's;\n"
                                      "x2 (default) brightens the lit colour, x1 keeps the game's levels.");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Off: plain materials - the base texture times the lit material colour in one TEV stage,\n"
                                      "no game shader constants (no CLR0). Easier to edit in BrawlCrate.");
                ImGui::SetNextItemWidth(160);
                ImGui::InputTextWithHint("Bone name prefix", "e.g. gira_", bonePrefixBuf, sizeof bonePrefixBuf);
                ImGui::SetNextItemWidth(160);
                ImGui::InputTextWithHint("Material name prefix", "e.g. gira_", matPrefixBuf, sizeof matPrefixBuf);
                ImGui::SetNextItemWidth(160);
                ImGui::InputTextWithHint("Vertices name prefix", "e.g. gira_", vtxPrefixBuf, sizeof vtxPrefixBuf);
                ImGui::SetNextItemWidth(160);
                ImGui::InputTextWithHint("Normals name prefix", "e.g. gira_", nrmPrefixBuf, sizeof nrmPrefixBuf);
                ImGui::SetNextItemWidth(160);
                ImGui::InputTextWithHint("Colors name prefix", "e.g. gira_", clrPrefixBuf, sizeof clrPrefixBuf);
                ImGui::PopItemFlag();
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Export Brawl BRRES (MDL0 v9 + animations)...", nullptr, false, hm))
                dlg.show("Export Super Smash Bros. Brawl BRRES", true, DP_BRRES, fs::path(doc->path).parent_path().string(), model()->name + ".brres", ".brres");
            if (ImGui::BeginMenu("Export options (GLB, glTF, DAE, FBX, SMD, PMX)")) {
                ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
                ImGui::TextDisabled("GLB, glTF, FBX and SMD animations");
                ImGui::RadioButton("All (one take each)", &fbxAnims, 0);
                ImGui::RadioButton("Current animation only", &fbxAnims, 1);
                ImGui::RadioButton("None", &fbxAnims, 2);
                ImGui::MenuItem("FBX: embed textures", nullptr, &fbxEmbed);
                ImGui::MenuItem("GLB / glTF / SMD: keep hidden meshes", nullptr, &glbHidden);
                ImGui::MenuItem("glTF: embed the .bin and textures in the .gltf", nullptr, &gltfEmbed);
                ImGui::MenuItem("SMD: Z up (Source engine)", nullptr, &smdZUp);
                ImGui::SetNextItemWidth(120);
                ImGui::SliderInt("SMD: weights per vertex", &smdMaxWeights, 1, 8);
                ImGui::Separator();
                ImGui::MenuItem("DAE: include the current animation", nullptr, &daeCurrentAnim);
                ImGui::MenuItem("DAE: also one file per animation", nullptr, &daeAllAnims);
                ImGui::Separator();
                ImGui::MenuItem("PMX: MikuMikuEffect shaders (.fx + .emd)", nullptr, &pmxEffects);
                ImGui::MenuItem("PMX: one .fx per material (instead of fx/<name>_all.fx)", nullptr, &pmxFxPerMaterial);
                ImGui::MenuItem("PMX: keep hidden meshes (show morphs)", nullptr, &pmxHidden);
                ImGui::Separator();
                ImGui::SetNextItemWidth(120);
                ImGui::DragFloat("Scale (GLB, glTF, DAE, FBX, SMD, PMX)", &exportScale, 0.01f, 0.001f, 1000.f, "%.3f");
                ImGui::PopItemFlag();
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Export COLLADA (.dae)...", nullptr, false, hm))
                dlg.show("Export COLLADA", true, DP_DAE, fs::path(doc->path).parent_path().string(), exportName() + ".dae", ".dae");
            if (ImGui::MenuItem("Export FBX (.fbx)...", nullptr, false, hm))
                dlg.show("Export FBX", true, DP_FBX, fs::path(doc->path).parent_path().string(), exportName() + ".fbx", ".fbx");
            if (ImGui::MenuItem("Export Valve SMD (.smd)...", nullptr, false, hm))
                dlg.show("Export Valve SMD", true, DP_SMD, fs::path(doc->path).parent_path().string(), exportName() + ".smd", ".smd");
            if (ImGui::MenuItem("Export MikuMikuDance PMX + MME shaders (.pmx)...", nullptr, false, hm))
                dlg.show("Export MikuMikuDance PMX", true, DP_PMX, fs::path(doc->path).parent_path().string(), exportName() + ".pmx", ".pmx");
            if (ImGui::BeginMenu("Texture export format", hm)) {
                ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
                const char* names[] = {"PNG", "TGA (32-bit)", "DDS (uncompressed, game mip count)", "TEX0 (Brawl, + PLT0 for palettes)"};
                for (int k = 0; k < 4; ++k)
                    if (ImGui::MenuItem(names[k], nullptr, texExportFormat == k, !(k == 3 && doc->imported))) texExportFormat = k;
                ImGui::Separator();
                textureOptimizeUi();
                ImGui::PopItemFlag();
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Export all textures...", nullptr, false, hm))
                dlg.show("Export textures into folder (type a folder name)", true, DP_TEXDIR, fs::path(doc->path).parent_path().string(), model()->name + "_textures", "");
            ImGui::Separator();
            if (ImGui::BeginMenu("T-pose reference")) {
                const TPoseRef* cur = model() ? tPoseRefFor(*model()) : nullptr;
                ImGui::TextDisabled("In use: %s", cur ? (cur->name + " (" + cur->source + ")").c_str() : "none (controllers keep their rest offsets)");
                bool bi = builtinTPoseRefsEnabled();
                if (ImGui::MenuItem("Built-in references (Dialga, Palkia, Giratina, Cresselia, Uxie, Mesprit, Azelf, Darkrai, Arceus)", nullptr, &bi))
                    setBuiltinTPoseRefs(bi);
                if (ImGui::MenuItem("Load reference skeleton (.dae)..."))
                    dlg.show("T-pose reference (COLLADA in T-pose)", false, DP_TPOSE_REF, doc ? fs::path(doc->path).parent_path().string() : "", "", ".dae");
                if (ImGui::MenuItem("Clear loaded reference", nullptr, false, userTPoseReference() != nullptr)) setTPoseReference(nullptr);
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Quit")) glfwSetWindowShouldClose(win, 1);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            if (ImGui::MenuItem("Undo", "Ctrl+Z", false, !undo.empty())) queue([this] { doUndo(false); }, true);
            if (ImGui::MenuItem("Redo", "Ctrl+Y", false, !redo.empty())) queue([this] { doUndo(true); }, true);
            ImGui::Separator();
            if (ImGui::BeginMenu("Selected bone", sel == Sel::Bone && model() && selIdx >= 0 && selIdx < int(model()->bones.size()))) {
                boneMenuItems(selIdx);
                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("Use the system file dialog", nullptr, &dlg.useNative);
            if (ImGui::MenuItem("Reset panel sizes")) { resetPanels(); ImGui::MarkIniSettingsDirty(); }
            ImGui::Separator();
            ImGui::MenuItem("Textures", "T", &vs.textures);
            ImGui::MenuItem("Lighting", "L", &vs.lighting);
            ImGui::MenuItem("Vertex colours", nullptr, &vs.vertexColors);
            ImGui::MenuItem("Wireframe", "W", &vs.wireframe);
            ImGui::MenuItem("Skeleton", "K", &vs.skeleton);
            if (ImGui::MenuItem("T-pose", "P", tposeOn, model() && hasTPose(*model()))) tposeOn = !tposeOn;
            ImGui::MenuItem("Grid", "G", &vs.grid);
            ImGui::MenuItem("Bounding box", nullptr, &vs.bounds);
            ImGui::MenuItem("Backface culling", nullptr, &vs.cull);
            ImGui::MenuItem("Show hidden joints' meshes", nullptr, &vs.showHidden);
            ImGui::MenuItem("Shiny filter preview (XD)", "H", &vs.shiny);
            if (ImGui::BeginMenu("Debug shading")) {
                for (int i = 0; i < 6; ++i)
                    if (ImGui::MenuItem(kDebugModes[i], nullptr, vs.debugMode == i)) vs.debugMode = i;
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Frame model", "F") && model()) cam.frame(*model(), tposeOn ? &pose : nullptr);
            ImGui::SliderFloat("Light yaw", &vs.lightYaw, -180, 180);
            ImGui::SliderFloat("Light pitch", &vs.lightPitch, -89, 89);
            ImGui::SliderFloat("Ambient", &vs.ambient, 0, 1.5f);
            ImGui::SliderFloat("Diffuse", &vs.diffuse, 0, 1.5f);
            ImGui::ColorEdit3("Background", vs.bg);
            ImGui::SliderFloat("FOV", &cam.fov, 10, 90);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Help")) {
            ImGui::MenuItem("Controls", nullptr, &showHelp);
            ImGui::MenuItem("ImGui demo", nullptr, &showDemo);
            ImGui::EndMenu();
        }
        if (doc && doc->dirty) { ImGui::SameLine(ImGui::GetWindowWidth() - 120); ImGui::TextColored(ImVec4(1, .7f, .2f, 1), "unsaved"); }
        ImGui::EndMainMenuBar();
    }

    void scenePanel(float x, float y, float w, float h) {
        ImGui::SetNextWindowPos(ImVec2(x, y));
        ImGui::SetNextWindowSize(ImVec2(w, h));
        ImGui::Begin("Scene", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
        if (!doc) {
            ImGui::TextWrapped("Open an FSYS archive (File > Open, Ctrl+O) or drop one onto the window.");
            ImGui::End();
            return;
        }
        ImGui::TextWrapped("%s", fs::path(doc->path).filename().string().c_str());
        ImGui::TextDisabled("%s", gameName(doc->game));
        ImGui::Separator();
        if (ImGui::TreeNodeEx("Archive entries", ImGuiTreeNodeFlags_DefaultOpen)) {
            for (size_t i = 0; i < doc->fsys.entries.size(); ++i) {
                auto& e = doc->fsys.entries[i];
                std::string label = "[" + std::to_string(i) + "] " + e.name + "  (" + doc->entryLabel(int(i)) + ")";
                if (doc->game == Game::PBR && doc->fsys.entries.size() == 2) label += i == 0 ? "  normal" : "  shiny";
                if (e.modified) label += " *";
                if (ImGui::Selectable(label.c_str(), int(i) == entry)) {
                    if (int(i) != entry) selectEntry(int(i), true);
                    sel = Sel::Entry; selIdx = int(i);
                }
            }
            ImGui::TreePop();
        }
        Model* m = model();
        if (!m) { ImGui::End(); return; }
        auto leaf = [&](const std::string& label, Sel s, int idx) {
            bool selected = sel == s && selIdx == idx;
            if (ImGui::Selectable(label.c_str(), selected)) { sel = s; selIdx = idx; selSub = -1; selCurveTrack = selCurve = -1; }
        };
        if (!m->extraFields.empty() && ImGui::TreeNode("Container", "Container (%s)", m->container.c_str())) {
            for (size_t i = 0; i < m->extraFields.size(); ++i) leaf(m->extraFields[i].first, Sel::Container, int(i));
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("Bones", "Bones (%zu)", m->bones.size())) {
            ImGui::TextDisabled("right-click a bone to edit the skeleton");
            std::function<void(int)> node = [&](int b) {
                const Bone& bn = m->bones[b];
                ImGuiTreeNodeFlags fl = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
                if (bn.children.empty()) fl |= ImGuiTreeNodeFlags_Leaf;
                if (sel == Sel::Bone && selIdx == b) fl |= ImGuiTreeNodeFlags_Selected;
                bool open = ImGui::TreeNodeEx((void*)(intptr_t)(b + 1), fl, "%d %s%s", b, bn.name.c_str(), bn.hidden ? " (hidden)" : "");
                if (ImGui::IsItemClicked()) { sel = Sel::Bone; selIdx = b; vs.selectedBone = b; }
                // drag a bone onto another one to move it there
                if (bn.parent >= 0 && ImGui::BeginDragDropSource()) {
                    ImGui::SetDragDropPayload("FV_BONE", &b, sizeof b);
                    ImGui::Text("Move %s under...", bn.name.c_str());
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("FV_BONE")) {
                        BoneEdit e;
                        e.op = BoneEdit::Op::Move;
                        e.bone = *static_cast<const int*>(pl->Data);
                        e.newParent = b;
                        if (e.bone != b) boneEdit(e);
                    }
                    ImGui::EndDragDropTarget();
                }
                if (ImGui::BeginPopupContextItem()) {
                    sel = Sel::Bone; selIdx = b; vs.selectedBone = b;
                    boneMenuItems(b);
                    ImGui::EndPopup();
                }
                if (open) {
                    for (int c : bn.children) node(c);
                    ImGui::TreePop();
                }
            };
            for (size_t b = 0; b < m->bones.size(); ++b)
                if (m->bones[b].parent < 0) node(int(b));
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("Meshes", "Meshes (%zu)", m->meshes.size())) {
            for (size_t i = 0; i < m->meshes.size(); ++i) {
                ImGui::PushID(int(i));
                bool v = vs.meshVisible[i];
                if (ImGui::Checkbox("##vis", &v)) vs.meshVisible[i] = v;
                ImGui::SameLine();
                const Mesh& me = m->meshes[i];
                std::string l = me.name + (me.morphs.empty() ? "" : "  [morph]");
                bool s = sel == Sel::Mesh && selIdx == int(i);
                if (ImGui::Selectable(l.c_str(), s)) { sel = Sel::Mesh; selIdx = int(i); vs.selectedMesh = int(i); vs.selectedMaterial = -1; }
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("Materials", "Materials (%zu)", m->materials.size())) {
            for (size_t i = 0; i < m->materials.size(); ++i)
                if (ImGui::Selectable(m->materials[i].name.c_str(), sel == Sel::Material && selIdx == int(i))) {
                    sel = Sel::Material; selIdx = int(i); vs.selectedMaterial = int(i); vs.selectedMesh = -1;
                }
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("Textures", "Textures (%zu)", m->images.size())) {
            for (size_t i = 0; i < m->images.size(); ++i) {
                GLuint t = R.imageTexture(int(i));
                ImGui::Image((ImTextureID)(intptr_t)t, ImVec2(20, 20));
                ImGui::SameLine();
                const Image& im = m->images[i];
                std::string l = im.name + "  " + std::to_string(im.width) + "x" + std::to_string(im.height);
                if (ImGui::Selectable(l.c_str(), sel == Sel::Texture && selIdx == int(i))) { sel = Sel::Texture; selIdx = int(i); }
            }
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("Animations", "Animations (%zu)", m->anims.size())) {
            for (size_t i = 0; i < m->anims.size(); ++i) {
                char l[160];
                std::snprintf(l, sizeof l, "%s  (%.0f f)", m->anims[i].name.c_str(), m->anims[i].frameCount);
                if (ImGui::Selectable(l, sel == Sel::Anim && selIdx == int(i))) {
                    sel = Sel::Anim; selIdx = int(i); anim = int(i); frame = 0; selCurveTrack = selCurve = -1; tposeOn = false;
                }
            }
            ImGui::TreePop();
        }
        ImGui::End();
    }

    void inspectEntry(Model* m) {
        auto& e = doc->fsys.entries[entry];
        ImGui::Text("Entry %d: %s", entry, e.name.c_str());
        ImGui::Text("id 0x%04X  type 0x%02X (%s)", e.id, e.type, fsysTypeName(e.type, doc->game));
        ImGui::Text("%zu bytes %s", e.data.size(), e.compressed ? "(LZSS compressed in archive)" : "");
        if (doc->imported) {
            ImGui::TextWrapped("Imported %s. View it and export it from the File menu; to put it in the game, open the game's archive and use File > Replace model.",
                               m ? m->container.c_str() : "model");
            for (auto& n : doc->importNotes) ImGui::BulletText("%s", n.c_str());
        } else {
            if (ImGui::Button("Export raw entry...")) dlg.show("Export decompressed entry", true, DP_EXPORT_RAW, fs::path(doc->path).parent_path().string(), e.name + ".bin", "");
            ImGui::SameLine();
            if (ImGui::Button("Replace raw entry...")) dlg.show("Replace entry with file", false, DP_IMPORT_RAW, fs::path(doc->path).parent_path().string(), "", "");
        }
        if (!doc->models[entry].error.empty()) ImGui::TextColored(ImVec4(1, .4f, .4f, 1), "Parse error: %s", doc->models[entry].error.c_str());
        if (!m) return;
        ImGui::Separator();
        ImGui::TextUnformatted(describeModel(*m, false).c_str());
        if (!m->notes.empty() && ImGui::TreeNode("Loader notes")) {
            for (auto& n : m->notes) ImGui::BulletText("%s", n.c_str());
            ImGui::TreePop();
        }
    }

    void inspectBone(Model* m) {
        const Bone& b = m->bones[selIdx];
        ImGui::Text("Bone %d: %s", selIdx, b.name.c_str());
        static const char* kinds[] = {"HSD joint", "SDR null", "SDR joint", "SDR mesh node", "SDR other"};
        ImGui::Text("%s  parent %d  children %zu", kinds[int(b.kind)], b.parent, b.children.size());
        ImGui::Text("Source offset 0x%zX", b.srcOffset);
        ImGui::Separator();
        ImGui::TextDisabled("Rest pose (edits are written to the file)");
        drawFields(b.fields);
        if (selIdx < int(pose.world.size())) {
            Vec3 t = pose.world[selIdx].translation();
            ImGui::Text("World position (current frame): %.3f %.3f %.3f", t.x, t.y, t.z);
        }
        if (b.hasJointOrient) ImGui::Text("Joint orient: %.2f %.2f %.2f deg", b.jointOrient.x * 180 / kPi, b.jointOrient.y * 180 / kPi, b.jointOrient.z * 180 / kPi);
        if (b.hasInvBind && ImGui::TreeNode("Inverse bind matrix")) {
            for (int r = 0; r < 3; ++r) ImGui::Text("%8.4f %8.4f %8.4f %8.4f", b.invBind.at(r, 0), b.invBind.at(r, 1), b.invBind.at(r, 2), b.invBind.at(r, 3));
            ImGui::TreePop();
        }
        int infl = 0;
        for (auto& me : m->meshes) for (auto& v : me.verts) for (int k = 0; k < v.nInf; ++k) if (v.bone[k] == selIdx) ++infl;
        ImGui::Text("Influences %d vertices", infl);
        if (ImGui::Button("Show weights")) { vs.debugMode = 4; vs.selectedBone = selIdx; }
        ImGui::SameLine();
        if (ImGui::Button("Shaded")) vs.debugMode = 0;
        ImGui::Separator();
        ImGui::TextDisabled("Skeleton (changes the file; Ctrl+Z undoes)");
        if (doc && !doc->matchingSkeletons(entry).empty())
            ImGui::Checkbox("Also edit matching models (normal + shiny)", &boneEditAllMatching);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Applies the same edit to every model entry in the archive\nwhose skeleton is identical to this one.");
        bool root = b.parent < 0;
        int bi = selIdx;
        if (ImGui::Button("Rename...")) openBoneDialog(BoneEdit::Op::Rename, bi);
        ImGui::SameLine();
        if (ImGui::Button("Add child...")) openBoneDialog(BoneEdit::Op::Add, bi);
        ImGui::SameLine();
        if (ImGui::Button("Insert parent...")) openBoneDialog(BoneEdit::Op::InsertParent, bi);
        ImGui::BeginDisabled(root);
        if (ImGui::Button("Move to another parent...")) openBoneDialog(BoneEdit::Op::Move, bi);
        ImGui::EndDisabled();
        {
            int place = siblingPlace(bi);
            ImGui::BeginDisabled(!(place == 0 || place == 1));
            if (ImGui::ArrowButton("##boneup", ImGuiDir_Up)) reorderBone(bi, -1);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!(place == 0 || place == -1));
            if (ImGui::ArrowButton("##bonedown", ImGuiDir_Down)) reorderBone(bi, 1);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled("Move up / down among its siblings (Alt+Up / Alt+Down)");
        }
        ImGui::BeginDisabled(root);
        if (ImGui::Button("Duplicate...")) openBoneDialog(BoneEdit::Op::Duplicate, bi);
        ImGui::SameLine();
        if (ImGui::Button("Duplicate with children")) { BoneEdit e; e.op = BoneEdit::Op::Duplicate; e.bone = bi; e.withChildren = true; boneEdit(e); }
        if (ImGui::Button("Remove: move parts to parent")) removeBone(bi, RemoveMode::MoveToParent);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mesh parts and skin weights go to the parent bone;\nchild bones are re-parented and keep their animation.");
        if (ImGui::Button("Remove: delete its parts")) removeBone(bi, RemoveMode::DeleteParts);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Triangles weighted only to this bone are deleted;\nthe rest behaves as with the other remove.");
        ImGui::EndDisabled();
        if (!lastBoneEdit.empty()) {
            ImGui::Separator();
            ImGui::TextWrapped("Last skeleton edit: %s", lastBoneEdit.c_str());
            for (auto& n : lastBoneNotes) ImGui::BulletText("%s", n.c_str());
        }
    }

    void inspectMesh(Model* m) {
        const Mesh& me = m->meshes[selIdx];
        ImGui::Text("%s", me.name.c_str());
        ImGui::Text("%zu vertices, %zu triangles", me.verts.size(), me.indices.size() / 3);
        ImGui::TextWrapped("Vertex format: %s", me.attribs.c_str());
        int rigid = 0;
        for (auto& v : me.verts) rigid += v.rigid;
        ImGui::Text("Skinning: %d rigid, %zu weighted vertices", rigid, me.verts.size() - rigid);
        ImGui::Text("Owner bone %d%s   cull %s", me.ownerBone, me.ownerBone >= 0 ? (" " + m->bones[me.ownerBone].name).c_str() : "",
                    me.cull == 0 ? "none" : me.cull == 1 ? "back" : me.cull == 2 ? "front" : "all");
        if (me.material >= 0) {
            if (ImGui::Button(("Material: " + m->materials[me.material].name).c_str())) { sel = Sel::Material; selIdx = me.material; return; }
        }
        bool v = vs.meshVisible[selIdx];
        if (ImGui::Checkbox("Visible", &v)) vs.meshVisible[selIdx] = v;
        if (!me.morphs.empty()) {
            ImGui::SeparatorText("Morph targets (shape set)");
            float& o = vs.morphOverride[selIdx];
            bool ov = o >= 0;
            if (ImGui::Checkbox("Override animation", &ov)) o = ov ? 0.f : -1.f;
            if (ov) ImGui::SliderFloat("Blend", &o, 0, float(me.morphs.size() - 1));
            else if (selIdx < int(pose.morph.size())) ImGui::Text("Animated blend: %.3f", pose.morph[selIdx]);
            for (auto& t : me.morphs) ImGui::BulletText("%s", t.name.c_str());
        }
        ImGui::Separator();
        drawFields(me.fields);
    }

    void shaderSection(int material) {
        const Renderer::MatShader* sh = R.shader(material);
        if (!sh) return;
        ImGui::SeparatorText("Shader (decompiled)");
        ImGui::TextWrapped("%s: %zu TEV stages, %zu texture coordinate generators, %zu constants",
                           sh->prog.engine.c_str(), sh->prog.order.size(), sh->prog.texgens.size(), sh->prog.consts.size());
        if (!sh->log.empty()) ImGui::TextColored(ImVec4(1, .4f, .4f, 1), "GLSL compile log: %s", sh->log.c_str());
        static int tab = 0;
        if (ImGui::BeginTabBar("##shadertabs")) {
            if (ImGui::BeginTabItem("TEV stages")) { tab = 0; ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("GLSL")) { tab = 1; ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }
        const std::string& text = tab == 0 ? sh->listing : sh->glsl;
        if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(text.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("updates live when material values change");
        ImGui::BeginChild("##shadertext", ImVec2(0, 320), true, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
        ImGui::EndChild();
    }

    static const char* colorOpName(int o) {
        static const char* n[] = {"none", "alpha mask", "rgb mask", "blend", "modulate", "replace", "pass", "add", "sub"};
        return o >= 0 && o < 9 ? n[o] : "?";
    }
    static const char* coordName(int c) {
        static const char* n[] = {"UV", "reflection", "highlight", "shadow", "toon", "gradation"};
        return c >= 0 && c < 6 ? n[c] : "?";
    }

    // Translucency (XLU pass) and alpha of a material, with the controls that change it.
    void xluSection(Model* m, const Material& mt) {
        ImGui::SeparatorText("Translucency");
        auto field = [&](const char* label) -> const Field* {
            for (auto& f : mt.fields) if (f.label == label) return &f;
            return nullptr;
        };
        auto write = [&](const Field* f, double v) {
            if (!f) return;
            pushUndo();
            Field fc = *f;
            int e = entry;
            queue([this, fc, v, e] { doc->writeField(e, fc, v); }, false);
        };
        if (mt.sdr.valid) {
            ImGui::Text("%s", mt.xlu ? "XLU (translucent pass)" : "Opaque");
            if (mt.xlu)
                ImGui::TextDisabled("because %s%s%s", mt.alpha < 0.999f ? "the material alpha is below 1" : "",
                                    mt.alpha < 0.999f && mt.alphaFromTexture ? " and " : "",
                                    mt.alphaFromTexture ? (mt.alphaCutout ? "the base texture has cut-out alpha" : "the base texture has alpha") : "");
            if (const Field* f = field("Alpha")) {
                int a = alphaDrag >= 0 ? int(alphaDrag) : int(doc->readField(entry, *f));
                ImGui::SetNextItemWidth(-140);
                ImGui::SliderInt("Material alpha", &a, 0, 255);
                if (ImGui::IsItemActive()) alphaDrag = float(a);
                if (ImGui::IsItemDeactivatedAfterEdit()) write(f, a);
                if (!ImGui::IsItemActive()) alphaDrag = -1;
                ImGui::TextDisabled("PBR files have no XLU flag: below 255 the material is drawn translucent.");
            }
            return;
        }
        bool xlu = mt.hasPE ? (mt.blendMode == 1 || mt.blendMode == 3) : mt.xlu;
        bool v = xlu;
        if (ImGui::Checkbox("XLU (translucent pass)", &v)) {
            if (mt.hasPE) write(field("PE blend mode"), v ? 1 : 0);
            else if (const Field* f = field("Render flags")) write(f, double(v ? (mt.renderFlags | (1u << 30)) : (mt.renderFlags & ~(1u << 30))));
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", mt.hasPE ? "Writes the PE blend mode (1 = blend SRCALPHA / INVSRCALPHA)." : "Writes render-flags bit 30 (RENDER_XLU).");
        if (const Field* f = field("Alpha")) {
            float a = alphaDrag >= 0 ? alphaDrag : float(doc->readField(entry, *f));
            ImGui::SetNextItemWidth(-140);
            ImGui::SliderFloat("Material alpha", &a, 0.f, 1.f, "%.3f");
            if (ImGui::IsItemActive()) alphaDrag = a;
            if (ImGui::IsItemDeactivatedAfterEdit()) write(f, a);
            if (!ImGui::IsItemActive()) alphaDrag = -1;
        }
        int am = (mt.renderFlags >> 13) & 3;
        if (!mt.hasPE && am == 0 && mt.alpha < 0.999f)
            ImGui::TextDisabled("Alpha source is 'compat': the material alpha only applies with render-flags bit 13 (material) set.");
        if (xlu != (mt.alpha < 0.999f) && !xlu) ImGui::TextDisabled("Alpha below 1 shows only when XLU is on.");
    }

    void inspectMaterial(Model* m) {
        const Material& mt = m->materials[selIdx];
        ImGui::Text("%s", mt.name.c_str());
        ImGui::Text("Offset 0x%zX", mt.srcOffset);
        if (m->game != Game::PBR) {
            ImGui::SeparatorText("Render mode");
            static const char* bits[] = {"constant", "vertex", "diffuse", "specular", "tex0", "tex1", "tex2", "tex3"};
            ImGui::TextWrapped("Flags 0x%08X:", mt.renderFlags);
            for (int i = 0; i < 8; ++i)
                if (mt.renderFlags & (1u << i)) { ImGui::SameLine(); ImGui::TextDisabled("%s", bits[i]); }
            int am = (mt.renderFlags >> 13) & 3;
            ImGui::Text("Alpha source: %s%s%s", am == 0 ? "compat" : am == 1 ? "material" : am == 2 ? "vertex" : "both",
                        mt.xlu ? "   XLU (translucent)" : "", mt.zUpdate ? "" : "   no z-update");
        }
        xluSection(m, mt);
        ImGui::SeparatorText("Material values");
        drawFields(mt.fields);
        shaderSection(selIdx);
        ImGui::SeparatorText("Texture layers / shader stages");
        for (size_t l = 0; l < mt.layers.size(); ++l) {
            const TexLayer& L = mt.layers[l];
            ImGui::PushID(int(l));
            if (ImGui::TreeNodeEx("layer", ImGuiTreeNodeFlags_DefaultOpen, "%s", L.name.c_str())) {
                if (L.image >= 0) {
                    ImGui::Image((ImTextureID)(intptr_t)R.imageTexture(L.image), ImVec2(64, 64));
                    ImGui::SameLine();
                    ImGui::BeginGroup();
                    ImGui::Text("%s", m->images[L.image].name.c_str());
                    ImGui::Text("coords %s  uv%d  wrap %d/%d", coordName(L.coordType), L.uvSet, L.wrapS, L.wrapT);
                    ImGui::Text("colormap %s, alphamap %d, blend %.2f", colorOpName(L.colorOp), L.alphaOp, L.blend);
                    ImGui::Text("lightmap:%s%s%s%s%s", L.lmDiffuse ? " diffuse" : "", L.lmSpecular ? " specular" : "",
                                L.lmAmbient ? " ambient" : "", L.lmExt ? " ext" : "", L.bump ? " bump" : "");
                    if (ImGui::SmallButton("Open texture")) { sel = Sel::Texture; selIdx = L.image; }
                    ImGui::EndGroup();
                }
                if (L.hasTev) ImGui::TextDisabled("TEV stage active 0x%08X (colour %s, alpha %s)", L.tev.active,
                                                  (L.tev.active & (1u << 30)) ? "on" : "off", (L.tev.active & (1u << 31)) ? "on" : "off");
                drawFields(L.fields);
                ImGui::TreePop();
            }
            ImGui::PopID();
            if (sel != Sel::Material) return;
        }
    }

    // TEX0 encoding options (used by the Brawl export, .tex0 texture files and the inspector)
    void textureOptimizeUi() {
        ImGui::MenuItem("Optimize textures for Brawl (re-encode TEX0)", nullptr, &brawlOpt.optimizeTextures);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Power-of-two size up to the limit, the smallest GX format that keeps the image\n"
                              "(grey: I4 / I8 / IA8, colour with no or 1-bit alpha: CMPR, soft alpha: RGB5A3)\n"
                              "and the chosen mip levels. Textures that are already that small keep the game's data.");
        if (!brawlOpt.optimizeTextures) return;
        ImGui::Indent();
        ImGui::TextUnformatted("Max size");
        for (int sz : {128, 256, 512, 1024}) {
            ImGui::SameLine();
            char l[16];
            std::snprintf(l, sizeof l, "%d##ms", sz);
            if (ImGui::RadioButton(l, brawlOpt.maxTextureSize == sz)) brawlOpt.maxTextureSize = sz;
        }
        ImGui::TextUnformatted("Mipmaps ");
        ImGui::SameLine();
        if (ImGui::RadioButton("as game", brawlOpt.textureMips == -1)) brawlOpt.textureMips = -1;
        ImGui::SameLine();
        if (ImGui::RadioButton("none", brawlOpt.textureMips == 1)) brawlOpt.textureMips = 1;
        ImGui::SameLine();
        if (ImGui::RadioButton("full chain", brawlOpt.textureMips == 0)) brawlOpt.textureMips = 0;
        static const std::pair<const char*, int> fmts[] = {{"Auto", -1}, {"CMPR", 14}, {"RGB5A3", 5}, {"RGB565", 4}, {"RGBA8", 6}, {"I8", 1}, {"IA8", 3}, {"I4", 0}};
        const char* cur = "Auto";
        for (auto& [n, v] : fmts) if (v == brawlOpt.textureFormat) cur = n;
        ImGui::SetNextItemWidth(120);
        if (ImGui::BeginCombo("Format##texopt", cur)) {
            for (auto& [n, v] : fmts) if (ImGui::Selectable(n, v == brawlOpt.textureFormat)) brawlOpt.textureFormat = v;
            ImGui::EndCombo();
        }
        ImGui::Unindent();
    }

    void inspectTexture(Model* m) {
        const Image& im = m->images[selIdx];
        ImGui::Text("%s", im.name.c_str());
        ImGui::Text("%dx%d  %s%s%s  mips %d", im.width, im.height, gx::texFmtName(im.format),
                    gx::isPaletted(im.format) ? "  palette " : "", gx::isPaletted(im.format) && im.palFormat >= 0 ? gx::tlutFmtName(im.palFormat) : "",
                    im.mipLevels);
        ImGui::Text("Data @0x%zX (%zu bytes)", im.dataOffset, im.dataCapacity);
        static const char* exts[] = {".png", ".tga", ".dds", ".tex0"};
        ImGui::SetNextItemWidth(70);
        ImGui::Combo("##texfmt", &texExportFormat, "PNG\0TGA\0DDS\0TEX0 (Brawl)\0");
        ImGui::SameLine();
        if (ImGui::Button("Export...")) {
            const char* e = exts[std::clamp(texExportFormat, 0, 3)];
            dlg.show("Export texture", true, DP_EXPORT_TEX, fs::path(doc->path).parent_path().string(), im.name + e, e);
        }
        ImGui::SameLine();
        if (!doc->imported && ImGui::Button("Replace from image...")) dlg.show("Replace texture (PNG/TGA/BMP/JPG)", false, DP_IMPORT_TEX, fs::path(doc->path).parent_path().string(), "", ".png .tga .bmp .jpg .jpeg");
        if (gx::isPaletted(im.format)) ImGui::Checkbox("Keep existing palette on replace", &keepPalette);
        ImGui::SliderFloat("Zoom", &texZoom, 0.25f, 8.f, "%.2fx", ImGuiSliderFlags_Logarithmic);
        // users of this texture
        ImGui::TextDisabled("Used by:");
        for (size_t i = 0; i < m->materials.size(); ++i)
            for (auto& L : m->materials[i].layers)
                if (L.image == selIdx) { ImGui::SameLine(); if (ImGui::SmallButton(m->materials[i].name.c_str())) { sel = Sel::Material; selIdx = int(i); return; } break; }
        drawFields(im.fields, true);
        ImGui::BeginChild("##img", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImVec2 sz(im.width * texZoom, im.height * texZoom);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        float cs = 8;
        for (float y = 0; y < sz.y; y += cs)
            for (float x = 0; x < sz.x; x += cs)
                dl->AddRectFilled(ImVec2(p.x + x, p.y + y), ImVec2(p.x + std::min(x + cs, sz.x), p.y + std::min(y + cs, sz.y)),
                                  ((int(x / cs) + int(y / cs)) & 1) ? IM_COL32(90, 90, 90, 255) : IM_COL32(60, 60, 60, 255));
        ImGui::Image((ImTextureID)(intptr_t)R.imageTexture(selIdx), sz);
        ImGui::EndChild();
    }

    void inspectAnim(Model* m) {
        Animation& a = m->anims[selIdx];
        ImGui::Text("%s", a.name.c_str());
        ImGui::Text("%.1f frames @ %.0f fps, %zu bone tracks, %zu material, %zu texture, %zu morph tracks", a.frameCount, a.fps,
                    a.bones.size(), a.mats.size(), a.texs.size(), a.morphs.size());
        drawFields(a.fields);
        ImGui::SeparatorText("Curves");
        // gather curves: bone tracks then others
        struct Ref { std::string label; const Curve* c; };
        std::vector<Ref> refs;
        for (auto& t : a.bones)
            for (auto& c : t.curves) refs.push_back({c.desc.empty() ? m->bones[t.bone].name + "." + channelName(c.channel) : c.desc, &c});
        for (auto& t : a.mats) for (auto& [ch, c] : t.curves) refs.push_back({c.desc, &c});
        for (auto& t : a.texs) for (auto& [ch, c] : t.curves) refs.push_back({c.desc + (ch == TC_TIMG ? " (image swap)" : ""), &c});
        for (auto& t : a.morphs) refs.push_back({t.blend.desc, &t.blend});
        static char filter[64] = "";
        ImGui::InputTextWithHint("##filter", "filter curves", filter, sizeof filter);
        ImGui::BeginChild("##curves", ImVec2(0, 150), true);
        for (size_t i = 0; i < refs.size(); ++i) {
            if (filter[0] && refs[i].label.find(filter) == std::string::npos) continue;
            char l[200];
            std::snprintf(l, sizeof l, "%s  (%zu keys)##%zu", refs[i].label.c_str(), refs[i].c->keys.size(), i);
            if (ImGui::Selectable(l, selCurve == int(i))) selCurve = int(i);
        }
        ImGui::EndChild();
        if (selCurve < 0 || selCurve >= int(refs.size())) return;
        const Curve& c = *refs[selCurve].c;
        float len = std::max(a.frameCount, c.endFrame());
        std::vector<float> samples(200);
        float mn = FLT_MAX, mx = -FLT_MAX;
        for (int i = 0; i < 200; ++i) {
            samples[i] = c.evaluate(len * i / 199.f);
            mn = std::min(mn, samples[i]); mx = std::max(mx, samples[i]);
        }
        if (mx - mn < 1e-4f) { mn -= 0.5f; mx += 0.5f; }
        ImVec2 gp = ImGui::GetCursorScreenPos();
        float gw = ImGui::GetContentRegionAvail().x;
        ImGui::PlotLines("##plot", samples.data(), 200, 0, nullptr, mn, mx, ImVec2(gw, 110));
        float px = gp.x + gw * (len > 0 ? std::clamp(frame / len, 0.f, 1.f) : 0);
        ImGui::GetWindowDrawList()->AddLine(ImVec2(px, gp.y), ImVec2(px, gp.y + 110), IM_COL32(255, 160, 40, 255));
        ImGui::Text("value at frame %.1f: %.5g   range [%.4g, %.4g]", frame, c.evaluate(frame), mn, mx);
        static const char* hsdOps[] = {"none", "constant", "linear", "spline0", "spline", "slope", "key"};
        static const char* sdrOps[] = {"constant", "linear", "hermite"};
        if (ImGui::BeginTable("##keys", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Borders, ImVec2(0, 220))) {
            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 30);
            ImGui::TableSetupColumn("frame", ImGuiTableColumnFlags_WidthFixed, 60);
            ImGui::TableSetupColumn("interp");
            ImGui::TableSetupColumn("value");
            ImGui::TableSetupColumn("tangent");
            ImGui::TableHeadersRow();
            for (size_t k = 0; k < c.keys.size(); ++k) {
                const Key& key = c.keys[k];
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::Text("%zu", k);
                ImGui::TableNextColumn();
                if (ImGui::Selectable((std::to_string(int(key.frame + c.startFrame)) + "##f" + std::to_string(k)).c_str())) frame = key.frame + c.startFrame;
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(c.kind == CurveKind::HsdFobj ? (key.op >= 0 && key.op < 7 ? hsdOps[key.op] : "?") : sdrOps[std::clamp(key.op, 0, 2)]);
                ImGui::TableNextColumn();
                bool editable = k < c.valueOffsets.size() && c.valueOffsets[k] != SIZE_MAX;
                if (editable) {
                    float v = key.value;
                    ImGui::SetNextItemWidth(-1);
                    ImGui::PushID(int(k));
                    ImGui::InputFloat("##v", &v, 0, 0, "%.5g");
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        pushUndo();
                        Curve copy = c;
                        int e = entry;
                        queue([this, copy, k, v, e] {
                            if (!doc->setKeyValue(e, copy, k, v)) setStatus("This key's value cannot be written");
                        });
                    }
                    ImGui::PopID();
                } else {
                    ImGui::TextDisabled("-");
                }
                ImGui::TableNextColumn(); ImGui::Text("%.4g / %.4g", key.tanIn, key.tanOut);
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("Values are re-encoded in the key's original precision.");
    }

    void inspector(float x, float y, float w, float h) {
        ImGui::SetNextWindowPos(ImVec2(x, y));
        ImGui::SetNextWindowSize(ImVec2(w, h));
        ImGui::Begin("Inspector", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
        Model* m = model();
        if (doc && entry >= 0) {
            switch (sel) {
                case Sel::Entry: inspectEntry(m); break;
                case Sel::Container:
                    if (m && selIdx < int(m->extraFields.size())) {
                        ImGui::Text("%s", m->extraFields[selIdx].first.c_str());
                        drawFields(m->extraFields[selIdx].second);
                        if (m->hasShiny) ImGui::TextDisabled("Shiny preview: View > Shiny filter preview (H)");
                    }
                    break;
                case Sel::Bone: if (m && selIdx < int(m->bones.size())) inspectBone(m); break;
                case Sel::Mesh: if (m && selIdx < int(m->meshes.size())) inspectMesh(m); break;
                case Sel::Material: if (m && selIdx < int(m->materials.size())) inspectMaterial(m); break;
                case Sel::Texture: if (m && selIdx < int(m->images.size())) inspectTexture(m); break;
                case Sel::Anim: if (m && selIdx < int(m->anims.size())) inspectAnim(m); break;
                default: inspectEntry(m); break;
            }
        }
        ImGui::End();
    }

    void timeline(float x, float y, float w, float h) {
        ImGui::SetNextWindowPos(ImVec2(x, y));
        ImGui::SetNextWindowSize(ImVec2(w, h));
        ImGui::Begin("Timeline", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);
        Model* m = model();
        if (!m) { ImGui::TextDisabled("%s", status.c_str()); ImGui::End(); return; }
        ImGui::SetNextItemWidth(220);
        bool canT = hasTPose(*m);
        const char* cur = tposeOn ? "(T-pose)" : anim >= 0 ? m->anims[anim].name.c_str() : "(rest pose)";
        if (ImGui::BeginCombo("##anim", cur)) {
            if (ImGui::Selectable("(rest pose)", !tposeOn && anim < 0)) { anim = -1; tposeOn = false; }
            if (canT && ImGui::Selectable("(T-pose)", tposeOn)) tposeOn = true;
            for (size_t i = 0; i < m->anims.size(); ++i)
                if (ImGui::Selectable((m->anims[i].name + "##" + std::to_string(i)).c_str(), !tposeOn && anim == int(i))) { anim = int(i); frame = 0; tposeOn = false; }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button(playing && !tposeOn ? "Pause" : "Play", ImVec2(60, 0))) {
            if (tposeOn) { tposeOn = false; playing = true; }  // leave the T-pose and play the animation
            else playing = !playing;
        }
        ImGui::SameLine();
        if (ImGui::Button("|<")) frame = 0;
        ImGui::SameLine();
        if (ImGui::Button("<")) { frame = std::max(0.f, std::floor(frame) - 1); playing = false; }
        ImGui::SameLine();
        if (ImGui::Button(">")) { frame = std::floor(frame) + 1; playing = false; }
        ImGui::SameLine();
        ImGui::Checkbox("Loop", &loop);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100);
        ImGui::SliderFloat("Speed", &speed, 0.05f, 4.f, "%.2fx", ImGuiSliderFlags_Logarithmic);
        float len = anim >= 0 ? m->anims[anim].frameCount : 0;
        ImGui::SetNextItemWidth(-1);
        if (tposeOn) ImGui::TextDisabled("T-pose: the bind pose the meshes were modelled in (P to toggle)");
        else if (anim >= 0) ImGui::SliderFloat("##frame", &frame, 0, std::max(len, 1.f), "frame %.1f");
        else ImGui::TextDisabled("Rest pose");
        ImGui::TextDisabled("%s", status.c_str());
        ImGui::End();
    }

    void helpWindow() {
        if (!showHelp) return;
        ImGui::Begin("Controls", &showHelp, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::BulletText("Left drag: orbit    Right/middle drag: pan    Wheel: zoom");
        ImGui::BulletText("F frame model, Space play/pause, Left/Right step frame");
        ImGui::BulletText("T textures, L lighting, W wireframe, K skeleton, G grid, H shiny preview, P T-pose");
        ImGui::BulletText("Ctrl+O open, Ctrl+S save, Ctrl+Z undo, Ctrl+Y redo");
        ImGui::BulletText("Drop .fsys / .pkx / .dat / .sdr files onto the window to open them");
        ImGui::BulletText("Every value edit patches the file in place; Save re-compresses the archive.");
        ImGui::BulletText("Right-click a bone (scene tree) to rename, add, duplicate or remove bones.");
        ImGui::End();
    }

    void handleDialog() {
        if (!dlg.draw()) return;
        std::string p = dlg.result;
        Model* m = model();
        try {
            switch (dlg.purpose) {
                case DP_OPEN: load(p); break;
                case DP_SAVEAS: saveTo(p); break;
                case DP_GLTF:
                case DP_GLTF_TEXT: {
                    GlbOptions o;
                    o.tpose = tposeOn;
                    o.anim = fbxAnims == 0 ? -1 : fbxAnims == 1 ? (anim >= 0 ? anim : -2) : -2;
                    o.scale = exportScale;
                    o.hiddenMeshes = glbHidden;
                    o.embed = gltfEmbed;
                    std::string out = p;
                    // the dialog's purpose decides the form when the typed name has another extension
                    std::string ext = fs::path(out).extension().string();
                    for (char& ch : ext) ch = char(std::tolower(uint8_t(ch)));
                    if (dlg.purpose == DP_GLTF_TEXT && ext != ".gltf") out += ".gltf";
                    if (dlg.purpose == DP_GLTF && ext == ".gltf") out = fs::path(out).replace_extension(".glb").string();
                    auto files = exportGlb(*m, out, o);
                    setStatus("Exported " + out + " (" + std::to_string(files.size()) + " files)");
                    break;
                }
                case DP_DAE: {
                    DaeOptions o;
                    o.tpose = tposeOn;
                    o.anim = daeCurrentAnim ? anim : -1;
                    o.allAnims = daeAllAnims;
                    o.scale = exportScale;
                    auto files = exportDae(*m, p, o);
                    setStatus("Exported " + p + " (" + std::to_string(files.size()) + " files)");
                    break;
                }
                case DP_FBX: {
                    FbxOptions o;
                    o.tpose = tposeOn;
                    o.anim = fbxAnims == 0 ? -1 : fbxAnims == 1 ? (anim >= 0 ? anim : -2) : -2;
                    o.scale = exportScale;
                    o.embedTextures = fbxEmbed;
                    auto files = exportFbx(*m, p, o);
                    setStatus("Exported " + p + " (" + std::to_string(files.size()) + " files)");
                    break;
                }
                case DP_REPLACE: {
                    std::string modelPath = p;
                    queue([this, modelPath] {
                        if (!doc || entry < 0) return;
                        std::vector<std::string> notes;
                        auto imp = importModel(modelPath, &notes);
                        std::vector<int> also = replaceMatching ? doc->matchingSkeletons(entry) : std::vector<int>();
                        pushUndo(also);
                        try {
                            ReplaceOptions o;
                            o.textures = replaceTextures;
                            o.alsoMatching = replaceMatching;
                            ReplaceReport r = replaceModel(*doc, entry, *imp, o);
                            char buf[512];
                            std::snprintf(buf, sizeof buf, "Replaced the model with %s: %d meshes, %zu vertices, %zu triangles, %d textures re-encoded (checked to %.4f units)%s",
                                          fs::path(modelPath).filename().string().c_str(), r.meshes, r.vertices, r.triangles, r.texturesReplaced,
                                          double(r.maxError), r.entries.size() > 1 ? ", shiny model too" : "");
                            std::string msg = buf;
                            for (auto& n : r.notes) msg += "; " + n;
                            setStatus(msg + ". Save to write the archive.");
                        } catch (...) {
                            undo.pop_back();
                            throw;
                        }
                    }, true);
                    break;
                }
                case DP_IMPORT_ANIMS: {
                    if (!m) break;
                    std::vector<std::string> notes;
                    int n = importAnimations(*m, p, &notes);
                    R.setModel(m);
                    setStatus("Added " + std::to_string(n) + " animation(s) from " + fs::path(p).filename().string() +
                              (n ? "" : " (no bones with matching names)"));
                    break;
                }
                case DP_SMD: {
                    SmdOptions o;
                    o.tpose = tposeOn;
                    o.anim = fbxAnims == 0 ? -1 : fbxAnims == 1 ? (anim >= 0 ? anim : -2) : -2;
                    o.scale = exportScale;
                    o.zUp = smdZUp;
                    o.maxWeights = smdMaxWeights;
                    o.hiddenMeshes = glbHidden;
                    std::vector<std::string> notes;
                    auto files = exportSmd(*m, p, o, &notes);
                    std::string msg = "Exported " + p + " (" + std::to_string(files.size()) + " files)";
                    for (size_t k = 1; k < notes.size(); ++k) msg += "; " + notes[k];
                    setStatus(msg);
                    break;
                }
                case DP_PMX: {
                    MmdOptions o;
                    o.tpose = tposeOn;
                    o.scale = exportScale;
                    o.effects = pmxEffects;
                    o.hiddenMeshes = pmxHidden;
                    o.fxPerMaterial = pmxFxPerMaterial;
                    auto files = exportPmx(*m, p, o);
                    setStatus("Exported " + p + " (" + std::to_string(files.size()) + " files" + (pmxEffects ? ", .fx shaders + .emd" : "") + ")");
                    break;
                }
                case DP_TPOSE_REF: {
                    auto r = std::make_shared<TPoseRef>(loadTPoseRefDae(p));
                    float match = m ? tPoseRefMatch(*m, *r) : 0.f;
                    setTPoseReference(r);
                    char buf[256];
                    std::snprintf(buf, sizeof buf, "T-pose reference %s: %zu joints, %.0f%% of this model's bones", p.c_str(), r->joints.size(), 100.0 * match);
                    setStatus(buf);
                    break;
                }
                case DP_OBJ: exportObj(*m, p, anim >= 0 ? &m->anims[anim] : nullptr, frame, tposeOn); setStatus("Exported " + p); break;
                case DP_BRRES: {
                    BrresOptions bo = brawlOpt;
                    bo.bonePrefix = bonePrefixBuf;
                    bo.materialPrefix = matPrefixBuf;
                    bo.vertexPrefix = vtxPrefixBuf;
                    bo.normalPrefix = nrmPrefixBuf;
                    bo.colorPrefix = clrPrefixBuf;
                    bo.tPose = tposeOn;  // T-pose shown -> T-posed MDL0
                    BrresReport r;
                    int nModels = 0;
                    for (auto& em : doc->models) nModels += em.model != nullptr;
                    if (brawlAllEntries && nModels > 1) {
                        std::vector<Bytes> srcs;
                        std::vector<BrresModel> list;
                        for (size_t i = 0; i < doc->models.size(); ++i)
                            if (doc->models[i].model) srcs.push_back(doc->entryData(int(i)));
                        size_t k = 0;
                        for (size_t i = 0; i < doc->models.size(); ++i)
                            if (doc->models[i].model) list.push_back({doc->models[i].model.get(), &srcs[k++], doc->models[i].model->name});
                        r = exportBrresMulti(list, p, bo);
                    } else {
                        r = exportBrres(*m, doc->entryData(entry), p, bo);
                    }
                    char buf[320];
                    std::snprintf(buf, sizeof buf, "Wrote %s: %d MDL0, %d bones, %d objects, %d triangles, %d facepoints, %d materials, %d TEX0, %d CHR0, %d SRT0, %d PAT0, %d CLR0, %d VIS0, %d SHP0%s",
                                  p.c_str(), r.models, r.bones, r.objects, r.triangles, r.facepoints, r.materials, r.textures, r.chr0, r.srt0, r.pat0, r.clr0, r.vis0, r.shp0,
                                  r.warnings.empty() ? "" : " (see console for warnings)");
                    for (auto& w : r.warnings) std::fprintf(stderr, "brres: %s\n", w.c_str());
                    setStatus(buf);
                    break;
                }
                case DP_TEXDIR: {
                    TexFileFormat tf = TexFileFormat(std::clamp(texExportFormat, 0, 3));
                    Bytes src = doc->imported ? Bytes() : doc->entryData(entry);
                    int n = exportTexturesAs(*m, doc->imported ? nullptr : &src, p, tf, "", brawlOpt);
                    setStatus("Wrote " + std::to_string(n) + std::string(" ") + (texFormatExtension(tf) + 1) + " textures to " + p);
                    break;
                }
                case DP_EXPORT_TEX: {
                    Bytes src = doc->imported ? Bytes() : doc->entryData(entry);
                    if (exportTextureFile(*m, doc->imported ? nullptr : &src, selIdx, p, brawlOpt)) setStatus("Wrote " + p);
                    else setStatus("Could not write " + p);
                    break;
                }
                case DP_IMPORT_TEX: {
                    std::vector<uint8_t> rgba;
                    int w, h;
                    if (!readImage(p, rgba, w, h)) throw FormatError("cannot read " + p);
                    pushUndo();
                    int idx = selIdx, e = entry;
                    bool kp = keepPalette;
                    queue([this, rgba, w, h, idx, e, kp] {
                        doc->replaceImage(e, idx, rgba, w, h, kp);
                        const Image& im = model()->images[idx];
                        setStatus("Texture replaced (" + std::string(gx::texFmtName(im.format)) +
                                  (w != im.width || h != im.height ? ", resized to fit" : "") + ")");
                    }, true);
                    break;
                }
                case DP_EXPORT_RAW: writeFile(p, doc->entryData(entry)); setStatus("Wrote " + p); break;
                case DP_IMPORT_RAW: {
                    pushUndo();
                    Bytes raw = readFile(p);
                    int e = entry;
                    queue([this, raw, e] { doc->replaceEntry(e, raw); setStatus("Entry replaced"); }, true);
                    break;
                }
            }
        } catch (const std::exception& e) {
            setStatus(std::string("Error: ") + e.what());
        }
    }

    void keys() {
        ImGuiIO& io = ImGui::GetIO();
        if (io.WantTextInput) return;
        bool ctrl = io.KeyCtrl || io.KeySuper;
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_O)) dlg.show("Open FSYS / PKX / DAT / SDR or a model (SMD, DAE, FBX, glTF, GLB, PMX)", false, DP_OPEN, doc ? fs::path(doc->path).parent_path().string() : "", "", ".fsys .pkx .dat .sdr .bin .smd .dae .fbx .gltf .glb .pmx <none>");
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S) && doc && !doc->imported) saveTo(doc->path);
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Z)) queue([this] { doUndo(false); }, true);
        if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y)) queue([this] { doUndo(true); }, true);
        if (ctrl) return;
        if (io.KeyAlt && sel == Sel::Bone && model() && selIdx >= 0 && selIdx < int(model()->bones.size())) {
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) { reorderBone(selIdx, -1); return; }
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) { reorderBone(selIdx, 1); return; }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F) && model()) cam.frame(*model(), tposeOn ? &pose : nullptr);
        if (ImGui::IsKeyPressed(ImGuiKey_Space)) playing = !playing;
        if (ImGui::IsKeyPressed(ImGuiKey_T)) vs.textures = !vs.textures;
        if (ImGui::IsKeyPressed(ImGuiKey_L)) vs.lighting = !vs.lighting;
        if (ImGui::IsKeyPressed(ImGuiKey_W)) vs.wireframe = !vs.wireframe;
        if (ImGui::IsKeyPressed(ImGuiKey_K)) vs.skeleton = !vs.skeleton;
        if (ImGui::IsKeyPressed(ImGuiKey_G)) vs.grid = !vs.grid;
        if (ImGui::IsKeyPressed(ImGuiKey_H)) vs.shiny = !vs.shiny;
        if (ImGui::IsKeyPressed(ImGuiKey_P) && model() && hasTPose(*model())) {
            tposeOn = !tposeOn;
            Pose tp;
            if (tposeOn) { tPose(*model(), tp); cam.frame(*model(), &tp); } else cam.frame(*model());
        }
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) { frame = std::floor(frame) + 1; playing = false; }
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) { frame = std::max(0.f, std::floor(frame) - 1); playing = false; }
    }

    // ---- movable panel edges (Scene | viewport | Inspector, timeline/status below)
    static constexpr float kLeftW = 300, kRightW = 400, kBottomH = 96, kGrip = 6;
    float leftW = kLeftW, rightW = kRightW, bottomH = kBottomH;
    int splitDrag = -1;  // 0 left edge, 1 right edge, 2 timeline top edge
    float splitGrab = 0;
    void clampPanels(float ww, float wh, float menuH) {
        const float minSide = 120, minView = 160, minBottom = 48;
        leftW = std::clamp(leftW, minSide, std::max(minSide, ww - rightW - minView));
        rightW = std::clamp(rightW, minSide, std::max(minSide, ww - leftW - minView));
        leftW = std::clamp(leftW, minSide, std::max(minSide, ww - rightW - minView));
        bottomH = std::clamp(bottomH, minBottom, std::max(minBottom, wh - menuH - minView));
    }
    void resetPanels() { leftW = kLeftW; rightW = kRightW; bottomH = kBottomH; }
    // Drag handles sit just inside the viewport, along each panel's edge. Called
    // before the panels are laid out, so a drag moves them in the same frame.
    void splitters(float ww, float wh, float menuH) {
        ImGuiIO& io = ImGui::GetIO();
        ImVec2 mp = io.MousePos;
        float top = wh - bottomH, midL = leftW, midR = ww - rightW;
        auto in = [&](float x0, float y0, float x1, float y1) { return mp.x >= x0 && mp.x < x1 && mp.y >= y0 && mp.y < y1; };
        int hover = -1;
        if (!io.WantCaptureMouse && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
            if (in(midL, menuH, midL + kGrip, wh)) hover = 0;
            else if (in(midR - kGrip, menuH, midR, wh)) hover = 1;
            else if (in(midL, top - kGrip, midR, top)) hover = 2;
        }
        if (splitDrag < 0 && hover >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                if (hover == 0) leftW = kLeftW; else if (hover == 1) rightW = kRightW; else bottomH = kBottomH;
                ImGui::MarkIniSettingsDirty();
            } else {
                splitDrag = hover;
                splitGrab = hover == 0 ? mp.x - leftW : hover == 1 ? (ww - rightW) - mp.x : mp.y - top;
            }
        }
        if (splitDrag >= 0) {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                splitDrag = -1;
                ImGui::MarkIniSettingsDirty();
            } else if (splitDrag == 0) leftW = mp.x - splitGrab;
            else if (splitDrag == 1) rightW = ww - (mp.x + splitGrab);
            else bottomH = wh - (mp.y - splitGrab);
        }
        clampPanels(ww, wh, menuH);
        int show = splitDrag >= 0 ? splitDrag : hover;
        if (show >= 0) {
            ImGui::SetMouseCursor(show == 2 ? ImGuiMouseCursor_ResizeNS : ImGuiMouseCursor_ResizeEW);
            ImDrawList* dl = ImGui::GetForegroundDrawList();
            ImU32 c = ImGui::GetColorU32(splitDrag >= 0 ? ImGuiCol_SeparatorActive : ImGuiCol_SeparatorHovered);
            top = wh - bottomH; midL = leftW; midR = ww - rightW;
            if (show == 0) dl->AddRectFilled(ImVec2(midL, menuH), ImVec2(midL + 2, wh), c);
            else if (show == 1) dl->AddRectFilled(ImVec2(midR - 2, menuH), ImVec2(midR, wh), c);
            else dl->AddRectFilled(ImVec2(midL, top - 2), ImVec2(midR, top), c);
        }
    }
    bool splitterBusy() const { return splitDrag >= 0; }

    void mouse() {
        ImGuiIO& io = ImGui::GetIO();
        if (io.WantCaptureMouse || splitterBusy()) return;
        ImVec2 mp = io.MousePos;
        bool inside = mp.x >= vpX && mp.x < vpX + vpW && mp.y >= vpY && mp.y < vpY + vpH;
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left) && inside) {
            cam.yaw -= io.MouseDelta.x * 0.4f;
            cam.pitch = std::clamp(cam.pitch + io.MouseDelta.y * 0.4f, -89.f, 89.f);
        }
        if ((ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) && inside) {
            Mat4 v = cam.view();
            Vec3 right{v.at(0, 0), v.at(0, 1), v.at(0, 2)}, up{v.at(1, 0), v.at(1, 1), v.at(1, 2)};
            float s = cam.dist * 0.0015f;
            cam.target = cam.target + right * (-io.MouseDelta.x * s) + up * (io.MouseDelta.y * s);
        }
        if (inside && io.MouseWheel != 0) cam.dist *= std::pow(0.88f, io.MouseWheel);
    }

    void frameUpdate(float dt) {
        Model* m = model();
        if (!m) return;
        const Animation* a = anim >= 0 && anim < int(m->anims.size()) ? &m->anims[anim] : nullptr;
        if (tposeOn) { tPose(*m, pose); return; }
        if (a && playing) {
            frame += dt * a->fps * speed;
            if (frame > a->frameCount) frame = loop && a->frameCount > 0 ? std::fmod(frame, a->frameCount) : a->frameCount;
        }
        evaluatePose(*m, a, frame, pose);
    }
};

void dropCallback(GLFWwindow* w, int count, const char** paths) {
    auto* app = static_cast<App*>(glfwGetWindowUserPointer(w));
    if (count > 0) app->pendingDrop = paths[0];
}

GLFWwindow* createWindow(int w, int h, bool visible, const char* title) {
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
    glfwWindowHint(GLFW_VISIBLE, visible ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_SAMPLES, visible ? 4 : 0);
    GLFWwindow* win = glfwCreateWindow(w, h, title, nullptr, nullptr);
    if (!win) return nullptr;
    glfwMakeContextCurrent(win);
    if (!gladLoadGL(glfwGetProcAddress)) { glfwDestroyWindow(win); return nullptr; }
    return win;
}

}  // namespace

int runGui(const std::string& initialFile) {
    if (!glfwInit()) { std::fprintf(stderr, "GLFW init failed (no display?)\n"); return 1; }
    App app;
    app.win = createWindow(1600, 950, true, "fsysview");
    if (!app.win) { std::fprintf(stderr, "could not create an OpenGL 3.3 window\n"); glfwTerminate(); return 1; }
    glfwSwapInterval(1);
#ifdef _WIN32
    app.dlg.owner = glfwGetWin32Window(app.win);
#endif
    glfwSetWindowUserPointer(app.win, &app);
    glfwSetDropCallback(app.win, dropCallback);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0; st.FrameRounding = 3; st.GrabRounding = 3;
    {
        // Remember the panel sizes between runs, in imgui.ini under [fsysview][Layout].
        ImGuiSettingsHandler h;
        h.TypeName = "fsysview";
        h.TypeHash = ImHashStr("fsysview");
        h.UserData = &app;
        h.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler*, const char* name) -> void* {
            return std::strcmp(name, "Layout") == 0 ? (void*)1 : nullptr;
        };
        h.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler* hh, void*, const char* line) {
            App* a = static_cast<App*>(hh->UserData);
            float v;
            if (std::sscanf(line, "Left=%f", &v) == 1) a->leftW = v;
            else if (std::sscanf(line, "Right=%f", &v) == 1) a->rightW = v;
            else if (std::sscanf(line, "Bottom=%f", &v) == 1) a->bottomH = v;
        };
        h.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* hh, ImGuiTextBuffer* buf) {
            const App* a = static_cast<const App*>(hh->UserData);
            buf->appendf("[fsysview][Layout]\nLeft=%.0f\nRight=%.0f\nBottom=%.0f\n\n", a->leftW, a->rightW, a->bottomH);
        };
        ImGui::AddSettingsHandler(&h);
    }
    ImGui_ImplGlfw_InitForOpenGL(app.win, true);
    ImGui_ImplOpenGL3_Init("#version 330");
    app.R.init();
    if (!initialFile.empty()) app.load(initialFile);
    else app.setStatus("Ready. Ctrl+O to open an archive, or drop a file on the window.");

    double last = glfwGetTime();
    while (!glfwWindowShouldClose(app.win)) {
        glfwPollEvents();
        app.applyPending();  // edits queued by last frame's widgets
        if (!app.pendingDrop.empty()) { std::string p = app.pendingDrop; app.pendingDrop.clear(); app.load(p); }
        double now = glfwGetTime();
        float dt = float(now - last);
        last = now;
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        int fbw, fbh, ww, wh;
        glfwGetFramebufferSize(app.win, &fbw, &fbh);
        glfwGetWindowSize(app.win, &ww, &wh);
        float menuH = ImGui::GetFrameHeight();
        app.splitters(float(ww), float(wh), menuH);
        float leftW = app.leftW, rightW = app.rightW, bottomH = app.bottomH;
        app.menu();
        app.scenePanel(0, menuH, leftW, float(wh) - menuH);
        app.inspector(float(ww) - rightW, menuH, rightW, float(wh) - menuH);
        app.timeline(leftW, float(wh) - bottomH, float(ww) - leftW - rightW, bottomH);
        app.helpWindow();
        if (app.showDemo) ImGui::ShowDemoWindow(&app.showDemo);
        if (app.dlg.open && !ImGui::IsPopupOpen("##filedlg")) ImGui::OpenPopup("##filedlg");
        app.handleDialog();
        app.boneDialog();
        app.keys();
        app.vpX = leftW; app.vpY = menuH; app.vpW = std::max(1.f, float(ww) - leftW - rightW); app.vpH = std::max(1.f, float(wh) - menuH - bottomH);
        app.mouse();
        app.frameUpdate(dt);
        ImGui::Render();

        float sx = ww ? float(fbw) / ww : 1, sy = wh ? float(fbh) / wh : 1;
        glViewport(0, 0, fbw, fbh);
        glClearColor(0.1f, 0.1f, 0.11f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        int vx = int(app.vpX * sx), vy = int((float(wh) - app.vpY - app.vpH) * sy), vw = int(app.vpW * sx), vh = int(app.vpH * sy);
        glEnable(GL_SCISSOR_TEST);
        glScissor(vx, vy, vw, vh);
        glViewport(vx, vy, vw, vh);
        glClearColor(app.vs.bg[0], app.vs.bg[1], app.vs.bg[2], 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        if (app.model()) app.R.draw(app.pose, app.cam.view(), app.cam.proj(app.vpW / app.vpH), app.vs);
        glViewport(0, 0, fbw, fbh);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(app.win);
    }
    app.R.shutdown();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(app.win);
    glfwTerminate();
    return 0;
}

int renderOffscreen(const std::string& file, const std::string& outPng, const RenderOptions& o) {
    auto doc = Document::open(file);
    int e = o.entry;
    if (e < 0) for (size_t i = 0; i < doc->models.size(); ++i) if (doc->models[i].model) { e = int(i); break; }
    if (e < 0 || !doc->models[e].model) { std::fprintf(stderr, "no model in %s\n", file.c_str()); return 1; }
    Model& m = *doc->models[e].model;
    if (!glfwInit()) { std::fprintf(stderr, "GLFW init failed (needs a display, e.g. xvfb-run)\n"); return 1; }
    GLFWwindow* win = createWindow(64, 64, false, "offscreen");
    if (!win) { std::fprintf(stderr, "could not create GL context\n"); glfwTerminate(); return 1; }
    GLuint fbo, color, depth;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &color);
    glBindRenderbuffer(GL_RENDERBUFFER, color);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, o.width, o.height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, o.width, o.height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    Renderer R;
    R.init();
    R.setModel(&m);
    ViewSettings vs;
    vs.shiny = o.shiny;
    vs.skeleton = o.skeleton;
    vs.wireframe = o.wireframe;
    vs.meshVisible.assign(m.meshes.size(), 1);
    Camera cam;
    cam.frame(m);
    cam.yaw = o.yaw;
    cam.pitch = o.pitch;
    Pose pose;
    const Animation* a = o.anim >= 0 && o.anim < int(m.anims.size()) ? &m.anims[o.anim] : nullptr;
    if (o.tpose) { tPose(m, pose); cam.frame(m, &pose); cam.yaw = o.yaw; cam.pitch = o.pitch; }
    else evaluatePose(m, a, o.frame, pose);
    glViewport(0, 0, o.width, o.height);
    glClearColor(vs.bg[0], vs.bg[1], vs.bg[2], 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    R.draw(pose, cam.view(), cam.proj(float(o.width) / o.height), vs);
    std::vector<uint8_t> px(size_t(o.width) * o.height * 4), flip(px.size());
    glReadPixels(0, 0, o.width, o.height, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    for (int y = 0; y < o.height; ++y)
        std::memcpy(&flip[size_t(y) * o.width * 4], &px[size_t(o.height - 1 - y) * o.width * 4], size_t(o.width) * 4);
    bool ok = writePng(outPng, flip, o.width, o.height);
    R.shutdown();
    glfwDestroyWindow(win);
    glfwTerminate();
    std::printf("%s %s (entry %d, %s, frame %.1f)\n", ok ? "rendered" : "FAILED", outPng.c_str(), e,
                o.tpose ? "T-pose" : a ? a->name.c_str() : "rest pose", o.frame);
    return ok ? 0 : 1;
}

}  // namespace fv
