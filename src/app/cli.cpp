// Command-line front end: inspection, extraction, export, batch editing and
// headless rendering.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iostream>

#include "app.h"
#include <set>
#include <sstream>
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
#include "scene/document.h"
#include "scene/tev.h"
#include "scene/tpose_ref.h"
#include "util/image_io.h"

namespace fs = std::filesystem;

namespace fv {

static void usage() {
    std::puts(
        "fsysview - FSYS model viewer / editor for Pokemon Colosseum, XD and Battle Revolution\n\n"
        "usage:\n"
        "  fsysview [file]                         open the GUI (optionally with a file)\n"
        "  fsysview info <file> [-v]               summary (-v: textures, materials, meshes, anims, bones)\n"
        "  fsysview extract <file> <dir>           write decompressed archive entries\n"
        "  fsysview textures <file> <dir> [--format png|tga|dds|tex0] [--optimize] [--max-size N]\n"
        "                  [--mips N] [--tex-format auto|CMPR|RGB5A3|I8|...]\n"
        "                                          export every texture (default PNG; tex0: Brawl TEX0 / PLT0,\n"
        "                                          the game's data, or re-encoded for Brawl with --optimize)\n"
        "  fsysview export <file> <out.glb|.gltf|.obj|.dae|.fbx|.smd|.pmx> [--entry N] [--anim N --frame F] [--rest-pose]\n"
        "                                          glTF 2.0 (skeleton, skin, materials, textures, animations), OBJ,\n"
        "                                          COLLADA, FBX or PMX (options as for the dae / fbx / pmx commands)\n"
        "  fsysview dae <file> <out.dae> [--entry N] [--anim N] [--all-anims] [--scale S] [--rest-pose]\n"
        "                                          COLLADA 1.4.1: skeleton, skinned meshes (normals, every UV\n"
        "                                          layer, vertex colours), materials + textures; --anim adds one\n"
        "                                          animation, --all-anims also writes <out>_<anim>.dae for each\n"
        "  fsysview glb <file> <out.glb> [--entry N] [--anim N | --no-anims] [--scale S] [--rest-pose]\n"
        "                  [--no-hidden]\n"
        "                                          binary glTF 2.0: skeleton, skinned meshes (normals, every UV\n"
        "                                          layer, vertex colours, up to 8 weights), materials with\n"
        "                                          embedded textures, morph targets, every animation\n"
        "  fsysview gltf <file> <out.gltf> [same options as glb] [--embed]\n"
        "                                          glTF 2.0 as JSON: <out>.gltf + <out>.bin + <out>_textures/*.png,\n"
        "                                          or one .gltf with everything embedded (--embed)\n"
        "  fsysview smd <file> <out.smd> [--entry N] [--anim N | --no-anims] [--scale S] [--rest-pose]\n"
        "                  [--y-up] [--max-weights N] [--no-hidden]\n"
        "                                          Valve SMD: reference SMD (skeleton + skinned triangles with\n"
        "                                          normals, UVs, weights) and <out>_<animation>.smd per animation;\n"
        "                                          Z-up like Source (--y-up keeps the game's axes)\n"
        "  fsysview replace <game file> <model.smd|.dae|.fbx|.gltf|.glb|.pmx> <out file> [--entry N]\n"
        "                  [--no-textures] [--this-entry-only]\n"
        "                                          replace the game model's geometry with an imported model\n"
        "                                          (bones matched by name; materials by name; changed base\n"
        "                                          textures re-encoded) and save the archive as <out file>\n"
        "  (open)  every command that reads a model also reads .smd .dae .fbx .gltf .glb .pmx files\n"
        "  fsysview fbx <file> <out.fbx> [--entry N] [--anim N | --no-anims] [--scale S] [--rest-pose]\n"
        "                  [--no-embed] [--no-hidden]\n"
        "                                          binary FBX 7.4: skeleton, skinned meshes (normals, every UV\n"
        "                                          layer, vertex colours), materials + textures (embedded and\n"
        "                                          as PNGs), blend shapes, bind pose, every animation as a take\n"
        "  fsysview pmx <file> <out.pmx> [--entry N] [--scale S] [--rest-pose] [--no-fx] [--no-hidden]\n"
        "                  [--fx-per-material]\n"
        "                                          MikuMikuDance PMX 2.0 (normals, BDEF1/2/4 weights, UV + extra\n"
        "                                          UV layers, vertex colours, materials, textures, bones, morphs)\n"
        "                                          plus a MikuMikuEffect shader fx/<out>_all.fx from the decompiled\n"
        "                                          TEV programs (--fx-per-material: <out>_fx/<material>.fx) and\n"
        "                                          the effect map <out>.emd\n"
        "  fsysview tpose-check <file> <reference.dae> [--entry N]\n"
        "                                          compare the model's T-pose skeleton with a COLLADA skeleton\n"
        "  T-pose options (every command): --tpose-ref <file.dae> use that skeleton for bones without an\n"
        "                                          inverse bind (controllers); --no-tpose-refs disables the\n"
        "                                          built-in references (Dialga, Palkia, Giratina, Cresselia,\n"
        "                                          Uxie, Mesprit, Azelf, Darkrai, Arceus)\n"
        "  fsysview brawl <file> <out.brres> [--entry N] [--name NAME] [--rest-pose] [--no-anims]\n"
        "                  [--bone-prefix TEXT] [--material-prefix TEXT] [--tristrip] [--no-shaders] [--light-scale 1|2|4] [--all-entries | --entries 0,1] [--no-extra-uvs] [--no-uv-fold]\n"
        "                  [--optimize-textures] [--max-texture-size N] [--texture-mips N] [--texture-format F]\n"
        "                  [--vertex-prefix TEXT] [--normal-prefix TEXT] [--color-prefix TEXT] [--array-prefix TEXT (all three)]\n"
        "                  [--no-chr0] [--no-srt0] [--no-pat0] [--no-clr0] [--no-vis0] [--no-shp0] [--only chr0,srt0,...]\n"
        "                                          convert to Super Smash Bros. Brawl: MDL0 v9 (materials,\n"
        "                                          compiled TEV shaders), TEX0/PLT0, CHR0 v4, SRT0 v4,\n"
        "                                          PAT0 v3, CLR0 v3, VIS0 v3, SHP0 v3; --no-shaders: plain\n"
        "                                          materials (base texture x lit material colour, 1 stage);\n"
        "                                          --light-scale: brighten lit colour for Brawl's lights (default 2);\n"
        "                                          --all-entries / --entries 0,1: several models (normal +\n"
        "                                          shiny) in one BRRES\n"
        "  fsysview replace-texture <file> <entry> <texture#> <image.png> <out>\n"
        "                                          re-encode a PNG into the texture's GX format (mips rebuilt,\n"
        "                                          palette regenerated unless --keep-palette)\n"
        "  fsysview replace-entry <file> <entry> <raw.bin> <out>\n"
        "                                          swap a whole decompressed entry and recompress\n"
        "  fsysview shaders <file> <dir>           decompile every material's shader: TEV stage listing\n"
        "                                          (.tev.txt) and the generated GLSL (.frag.glsl)\n"
        "  fsysview repack <file> <out>            rebuild/recompress the archive (round-trip test)\n"
        "  fsysview max <file> <dir> [--entry N]   3ds Max interchange files (.fvm + PNG) for fsysview_import.ms\n"
        "  fsysview bones <file> [--entry N]       list the bones (index, name, kind) as a tree\n"
        "  fsysview bones <file> <out> [--entry N] EDIT...\n"
        "                                          edit the skeleton and save (edits run in order; BONE is\n"
        "                                          an index or a name as listed):\n"
        "      --rename BONE NAME\n"
        "      --add PARENT NAME [--at X,Y,Z] [--rot X,Y,Z (degrees)] [--scale X,Y,Z]\n"
        "      --insert-parent BONE NAME [--at X,Y,Z] [--rot X,Y,Z] [--scale X,Y,Z] | [--at-bone]\n"
        "                                          new bone between BONE and its parent (transform relative to\n"
        "                                          the old parent; --at-bone: at BONE's position); BONE keeps\n"
        "                                          its world transform and animation\n"
        "      --move-up BONE | --move-down BONE   swap BONE with its previous / next sibling\n"
        "      --move BONE NEWPARENT               move BONE (and everything below it) under NEWPARENT;\n"
        "                                          it keeps its world transform and animation\n"
        "      --duplicate BONE [--as NAME]        copy the joint (keeps its animation)\n"
        "      --duplicate-tree BONE [--as NAME]   copy the joint and all joints below it\n"
        "      --remove BONE                       its mesh parts and child bones move to the parent\n"
        "                                          (children keep their animation)\n"
        "      --remove-delete BONE                as --remove, but triangles weighted only to BONE are deleted\n"
        "      --this-entry-only                   by default every model entry with the same skeleton\n"
        "                                          (e.g. the normal and shiny PBR models) gets the edits too\n"
#ifdef FSYSVIEW_GUI
        "  fsysview render <file> <out.png> [--entry N] [--anim N] [--frame F] [--size W H]\n"
        "                  [--yaw D] [--pitch D] [--shiny] [--skeleton] [--wire] [--rest-pose]\n"
#endif
    );
}

static int pickEntry(const Document& d, int requested) {
    if (requested >= 0) return requested;
    for (size_t i = 0; i < d.models.size(); ++i)
        if (d.models[i].model) return int(i);
    return -1;
}

static int gxFormatFromName(std::string n) {
    for (char& c : n) c = char(std::toupper(static_cast<unsigned char>(c)));
    static const std::pair<const char*, int> names[] = {{"I4", 0}, {"I8", 1}, {"IA4", 2}, {"IA8", 3}, {"RGB565", 4}, {"RGB5A3", 5},
                                                        {"RGBA8", 6}, {"RGBA32", 6}, {"CMPR", 14}, {"AUTO", -1}};
    for (auto& [k, v] : names) if (n == k) return v;
    return std::atoi(n.c_str());
}

int runCli(const std::vector<std::string>& a) {
    if (a.empty() || a[0] == "help" || a[0] == "-h" || a[0] == "--help") { usage(); return 0; }
    try {
        const std::string& cmd = a[0];
        auto need = [&](size_t n) { if (a.size() < n) { usage(); throw FormatError("missing arguments"); } };
        int entry = -1, anim = -1;
        float frame = 0;
        // T-pose is the default; --rest-pose (or --no-tpose) uses the rest pose instead
        bool tpose = true;
        for (auto& s_ : a) if (s_ == "--rest-pose" || s_ == "--no-tpose") tpose = false;
        for (size_t i = 1; i + 1 < a.size(); ++i) {
            if (a[i] == "--entry") entry = std::stoi(a[i + 1]);
            if (a[i] == "--anim") anim = std::stoi(a[i + 1]);
            if (a[i] == "--frame") frame = std::stof(a[i + 1]);
            if (a[i] == "--tpose-ref") setTPoseReference(std::make_shared<TPoseRef>(loadTPoseRefDae(a[i + 1])));
        }
        for (auto& s_ : a) if (s_ == "--no-tpose-refs") setBuiltinTPoseRefs(false);
        auto optF = [&](const char* k, float def) {
            for (size_t i = 1; i + 1 < a.size(); ++i) if (a[i] == k) return std::stof(a[i + 1]);
            return def;
        };
        auto has = [&](const char* k) { return std::find(a.begin(), a.end(), k) != a.end(); };
        auto runDae = [&](const Model& m, const std::string& out) {
            DaeOptions o;
            o.tpose = tpose;
            o.anim = anim;
            o.allAnims = has("--all-anims");
            o.scale = optF("--scale", 1.f);
            auto files = exportDae(m, out, o);
            std::printf("wrote %zu files (COLLADA %s)\n", files.size(), out.c_str());
        };
        auto runFbx = [&](const Model& m, const std::string& out) {
            FbxOptions o;
            o.tpose = tpose;
            o.anim = has("--no-anims") ? -2 : has("--anim") ? anim : -1;
            o.scale = optF("--scale", 1.f);
            o.embedTextures = !has("--no-embed");
            o.hiddenMeshes = !has("--no-hidden");
            auto files = exportFbx(m, out, o);
            std::printf("wrote %zu files (FBX %s)\n", files.size(), out.c_str());
        };
        auto runGlb = [&](const Model& m, const std::string& out) {
            GlbOptions o;
            o.tpose = tpose;
            o.anim = has("--no-anims") ? -2 : has("--anim") ? anim : -1;
            o.scale = optF("--scale", 1.f);
            o.hiddenMeshes = !has("--no-hidden");
            o.embed = has("--embed");
            auto files = exportGlb(m, out, o);
            std::printf("wrote %zu files (glTF %s)\n", files.size(), out.c_str());
        };
        auto runSmd = [&](const Model& m, const std::string& out) {
            SmdOptions o;
            o.tpose = tpose;
            o.anim = has("--no-anims") ? -2 : has("--anim") ? anim : -1;
            o.scale = optF("--scale", 1.f);
            o.zUp = !has("--y-up");
            o.maxWeights = int(optF("--max-weights", 4.f));
            o.hiddenMeshes = !has("--no-hidden");
            std::vector<std::string> notes;
            auto files = exportSmd(m, out, o, &notes);
            std::printf("wrote %zu files (SMD %s)\n", files.size(), out.c_str());
            for (auto& n : notes) std::printf("  %s\n", n.c_str());
        };
        auto runPmx = [&](const Model& m, const std::string& out) {
            MmdOptions o;
            o.tpose = tpose;
            o.scale = optF("--scale", 1.f);
            o.effects = !has("--no-fx");
            o.hiddenMeshes = !has("--no-hidden");
            o.fxPerMaterial = has("--fx-per-material");
            auto files = exportPmx(m, out, o);
            std::printf("wrote %zu files (PMX %s)\n", files.size(), out.c_str());
        };
        if (cmd == "info") {
            need(2);
            auto d = Document::open(a[1]);
            bool v = a.size() > 2 && a[2] == "-v";
            std::printf("%s\n  game: %s  %s\n", a[1].c_str(), gameName(d->game), d->isArchive ? "(FSYS archive)" : "(loose file)");
            if (d->isArchive) std::printf("  FSYS version 0x%X, %zu entries\n", d->fsys.version(), d->fsys.entries.size());
            for (size_t i = 0; i < d->fsys.entries.size(); ++i) {
                auto& e = d->fsys.entries[i];
                std::printf("[%zu] %s  id 0x%04X type 0x%02X (%s) %zu bytes%s -> %s\n", i, e.name.c_str(), e.id, e.type,
                            fsysTypeName(e.type, d->game), e.data.size(), e.compressed ? " LZSS" : "", d->entryLabel(int(i)));
                if (d->models[i].model) std::fputs(describeModel(*d->models[i].model, v).c_str(), stdout);
                if (!d->models[i].error.empty()) std::printf("  error: %s\n", d->models[i].error.c_str());
            }
            return 0;
        }
        if (cmd == "extract") {
            need(3);
            auto d = Document::open(a[1]);
            fs::create_directories(a[2]);
            for (size_t i = 0; i < d->fsys.entries.size(); ++i) {
                auto& e = d->fsys.entries[i];
                std::string ext = d->models[i].kind == EntryKind::Pkx ? ".pkx" : d->models[i].kind == EntryKind::Sdr ? ".sdr" : ".bin";
                fs::path p = fs::path(a[2]) / (std::to_string(i) + "_" + e.name + ext);
                writeFile(p.string(), e.data);
                std::printf("wrote %s\n", p.string().c_str());
            }
            return 0;
        }
        if (cmd == "textures") {
            need(3);
            auto d = Document::open(a[1]);
            TexFileFormat tf = TexFileFormat::Png;
            BrresOptions to;
            for (size_t i = 3; i < a.size(); ++i) {
                if (a[i] == "--format" && i + 1 < a.size()) tf = texFormatFromName(a[++i]);
                else if (a[i] == "--optimize") to.optimizeTextures = true;
                else if (a[i] == "--max-size" && i + 1 < a.size()) to.maxTextureSize = std::atoi(a[++i].c_str());
                else if (a[i] == "--mips" && i + 1 < a.size()) to.textureMips = std::atoi(a[++i].c_str());
                else if (a[i] == "--tex-format" && i + 1 < a.size()) to.textureFormat = gxFormatFromName(a[++i]);
            }
            if (to.optimizeTextures && tf != TexFileFormat::Tex0) std::printf("  note: --optimize applies to --format tex0\n");
            int total = 0;
            for (size_t i = 0; i < d->models.size(); ++i)
                if (d->models[i].model) {
                    Bytes src = d->entryData(int(i));
                    total += exportTexturesAs(*d->models[i].model, &src, a[2], tf, "e" + std::to_string(i) + "_", to);
                }
            std::printf("wrote %d %s textures to %s\n", total, texFormatExtension(tf) + 1, a[2].c_str());
            return 0;
        }
        if (cmd == "export") {
            need(3);
            auto d = Document::open(a[1]);
            int e = pickEntry(*d, entry);
            if (e < 0 || !d->models[e].model) throw FormatError("no model entry");
            Model& m = *d->models[e].model;
            std::string out = a[2];
            std::string ext = fs::path(out).extension().string();
            for (char& ch : ext) ch = char(std::tolower(uint8_t(ch)));
            if (ext == ".dae") {
                runDae(m, out);
            } else if (ext == ".smd") {
                runSmd(m, out);
            } else if (ext == ".gltf") {
                runGlb(m, out);
            } else if (ext == ".fbx") {
                runFbx(m, out);
            } else if (ext == ".pmx") {
                runPmx(m, out);
            } else if (ext == ".obj") {
                const Animation* an = anim >= 0 && size_t(anim) < m.anims.size() ? &m.anims[anim] : nullptr;
                exportObj(m, out, an, frame, tpose && !an);  // an explicit --anim frame wins
            } else {
                runGlb(m, out);
            }
            std::printf("exported entry %d (%s) to %s\n", e, m.name.c_str(), out.c_str());
            return 0;
        }
        if (cmd == "dae" || cmd == "pmx" || cmd == "fbx" || cmd == "glb" || cmd == "gltf" || cmd == "smd") {
            need(3);
            auto d = Document::open(a[1]);
            int e = pickEntry(*d, entry);
            if (e < 0 || !d->models[size_t(e)].model) throw FormatError("no model entry");
            const Model& m = *d->models[size_t(e)].model;
            if (const TPoseRef* r = tPoseRefFor(m)) std::printf("T-pose reference: %s (%s)\n", r->name.c_str(), r->source.c_str());
            if (cmd == "dae") runDae(m, a[2]);
            else if (cmd == "fbx") runFbx(m, a[2]);
            else if (cmd == "glb" || cmd == "gltf") runGlb(m, a[2]);
            else if (cmd == "smd") runSmd(m, a[2]);
            else runPmx(m, a[2]);
            return 0;
        }
        if (cmd == "tpose-check") {
            need(3);
            auto d = Document::open(a[1]);
            int e = pickEntry(*d, entry);
            if (e < 0 || !d->models[size_t(e)].model) throw FormatError("no model entry");
            const Model& m = *d->models[size_t(e)].model;
            TPoseRef ref = loadTPoseRefDae(a[2]);
            const TPoseRef* used = tPoseRefFor(m);
            std::printf("model %s: %zu bones; reference %s: %zu joints, %.0f%% of the bones found\n", m.name.c_str(), m.bones.size(),
                        a[2].c_str(), ref.joints.size(), 100.0 * tPoseRefMatch(m, ref));
            std::printf("T-pose reference in use: %s\n", used ? (used->name + " (" + used->source + ")").c_str() : "none (rest offsets)");
            Pose p;
            tPose(m, p);
            float worstB = 0, worstU = 0;
            int nB = 0, nU = 0, missing = 0;
            for (size_t b = 0; b < m.bones.size(); ++b) {
                const Mat4* r = ref.find(m.bones[b].name);
                if (!r) { ++missing; continue; }
                float dmax = 0;
                for (int i = 0; i < 16; ++i) dmax = std::max(dmax, std::fabs(p.world[b].m[i] - r->m[i]));
                bool bound = m.bones[b].hasInvBind;
                (bound ? worstB : worstU) = std::max(bound ? worstB : worstU, dmax);
                (bound ? nB : nU)++;
                if (dmax > 0.01f || has("-v"))
                    std::printf("  %-28s %-8s max |difference| %.4f\n", m.bones[b].name.c_str(), bound ? "bound" : "unbound", dmax);
            }
            std::printf("bound bones   : %d, worst %.5f\nunbound bones : %d, worst %.5f\nnot in the reference: %d\n", nB, worstB, nU,
                        worstU, missing);
            return 0;
        }
        if (cmd == "replace") {
            // replace <game file> <model file> <out file>
            need(4);
            auto d = Document::open(a[1]);
            int e = pickEntry(*d, entry);
            if (e < 0 || !d->models[size_t(e)].model) throw FormatError("no model entry");
            std::vector<std::string> notes;
            auto imp = importModel(a[2], &notes);
            for (auto& n : notes) std::printf("  import: %s\n", n.c_str());
            ReplaceOptions o;
            o.textures = !has("--no-textures");
            o.alsoMatching = !has("--this-entry-only");
            ReplaceReport r = replaceModel(*d, e, *imp, o);
            d->save(a[3]);
            std::printf("replaced entry");
            for (int x : r.entries) std::printf(" %d", x);
            std::printf(": %d meshes, %zu vertices, %zu triangles, %d textures re-encoded; T-pose re-read within %.6f\n", r.meshes,
                        r.vertices, r.triangles, r.texturesReplaced, double(r.maxError));
            for (auto& n : r.notes) std::printf("  %s\n", n.c_str());
            std::printf("wrote %s\n", a[3].c_str());
            return 0;
        }
        if (cmd == "max") {  // interchange files for fsysview_import.ms (3ds Max)
            need(3);
            auto d = Document::open(a[1]);
            std::string base = fs::path(a[1]).stem().string();
            int n = 0;
            for (size_t i = 0; i < d->models.size(); ++i) {
                if (!d->models[i].model || (entry >= 0 && int(i) != entry)) continue;
                const Model& m = *d->models[i].model;
                std::string label = m.name;
                if (d->game == Game::PBR && d->fsys.entries.size() == 2) label += i == 0 ? " (normal)" : " (shiny)";
                std::string path = exportMax(m, a[2], base + "_e" + std::to_string(i));
                std::printf("FVM\t%zu\t%s\t%s\t%zu bones, %zu meshes, %zu animations\n", i, path.c_str(), label.c_str(),
                            m.bones.size(), m.meshes.size(), m.anims.size());
                ++n;
            }
            if (!n) throw FormatError("no model entry");
            return 0;
        }
        if (cmd == "brawl") {
            need(3);
            auto d = Document::open(a[1]);
            int e = pickEntry(*d, entry);
            if (e < 0 || !d->models[e].model) throw FormatError("no model entry");
            BrresOptions bo;
            bo.tPose = tpose;
            for (size_t i = 3; i < a.size(); ++i) {
                if (a[i] == "--no-anims") bo.animations = false;
                if (a[i] == "--no-chr0") bo.chr0 = false;
                if (a[i] == "--no-srt0") bo.srt0 = false;
                if (a[i] == "--no-pat0") bo.texturePatterns = false;
                if (a[i] == "--no-clr0") bo.clr0 = false;
                if (a[i] == "--no-vis0") bo.vis0 = false;
                if (a[i] == "--no-shp0") bo.shp0 = false;
                if (a[i] == "--only" && i + 1 < a.size()) {  // e.g. --only chr0,srt0
                    const std::string& l = a[i + 1];
                    auto has = [&](const char* k) { return l.find(k) != std::string::npos; };
                    bo.chr0 = has("chr0"); bo.srt0 = has("srt0"); bo.texturePatterns = has("pat0");
                    bo.clr0 = has("clr0"); bo.vis0 = has("vis0"); bo.shp0 = has("shp0");
                }
                if (a[i] == "--name" && i + 1 < a.size()) bo.modelName = a[i + 1];
                if (a[i] == "--bone-prefix" && i + 1 < a.size()) bo.bonePrefix = a[i + 1];
                if (a[i] == "--tristrip") bo.triStrip = true;
                if (a[i] == "--no-shaders" || a[i] == "--plain-materials") bo.gameShaders = false;
                if (a[i] == "--no-extra-uvs") bo.allUvLayers = false;
                if (a[i] == "--no-uv-fold") bo.foldUvs = false;
                if (a[i] == "--no-pack-arrays") bo.packArrays = false;
                if (a[i] == "--optimize-textures") bo.optimizeTextures = true;
                if (a[i] == "--max-texture-size" && i + 1 < a.size()) bo.maxTextureSize = std::atoi(a[i + 1].c_str());
                if (a[i] == "--texture-mips" && i + 1 < a.size()) bo.textureMips = std::atoi(a[i + 1].c_str());
                if (a[i] == "--texture-format" && i + 1 < a.size()) bo.textureFormat = gxFormatFromName(a[i + 1]);
                if (a[i] == "--light-scale" && i + 1 < a.size()) bo.lightScale = std::atoi(a[i + 1].c_str());
                if (a[i] == "--material-prefix" && i + 1 < a.size()) bo.materialPrefix = a[i + 1];
                if (a[i] == "--vertex-prefix" && i + 1 < a.size()) bo.vertexPrefix = a[i + 1];
                if (a[i] == "--normal-prefix" && i + 1 < a.size()) bo.normalPrefix = a[i + 1];
                if (a[i] == "--color-prefix" && i + 1 < a.size()) bo.colorPrefix = a[i + 1];
                if (a[i] == "--array-prefix" && i + 1 < a.size()) bo.vertexPrefix = bo.normalPrefix = bo.colorPrefix = a[i + 1];
                if (a[i] == "--tev-test" && i + 1 < a.size()) bo.tevTestPath = a[i + 1];
            }
            bool allEntries = false;
            std::set<int> pick;  // --entries 0,1
            for (size_t i = 3; i < a.size(); ++i) {
                allEntries |= a[i] == "--all-entries";
                if (a[i] == "--entries" && i + 1 < a.size()) {
                    allEntries = true;
                    std::stringstream ss(a[i + 1]);
                    std::string t;
                    while (std::getline(ss, t, ',')) if (!t.empty()) pick.insert(std::atoi(t.c_str()));
                }
            }
            BrresReport r;
            std::vector<Bytes> srcs;
            if (allEntries) {
                std::vector<BrresModel> list;
                srcs.reserve(d->models.size());
                auto want = [&](size_t i) { return d->models[i].model && (pick.empty() || pick.count(int(i))); };
                for (size_t i = 0; i < d->models.size(); ++i)
                    if (want(i)) srcs.push_back(d->entryData(int(i)));
                size_t k = 0;
                for (size_t i = 0; i < d->models.size(); ++i)
                    if (want(i)) list.push_back({d->models[i].model.get(), &srcs[k++], d->models[i].model->name});
                if (list.empty()) throw FormatError("--entries: no model entry with those numbers");
                if (list.size() > 1 && !bo.modelName.empty()) std::printf("  note: --name ignored with --all-entries (each MDL0 keeps its entry name)\n");
                bo.modelName.clear();
                r = exportBrresMulti(list, a[2], bo);
            } else {
                r = exportBrres(*d->models[e].model, d->entryData(e), a[2], bo);
            }
            std::printf("wrote %s: %d x MDL0 v9 (%d bones, %d objects, %d materials/shaders, up to %d TEV stages%s), "
                        "%d TEX0, %d PLT0, %d CHR0, %d SRT0, %d PAT0, %d CLR0, %d VIS0, %d SHP0\n", a[2].c_str(), r.models, r.bones,
                        r.objects, r.materials, r.maxStages, bo.gameShaders ? "" : ", plain materials", r.textures, r.palettes, r.chr0, r.srt0, r.pat0, r.clr0, r.vis0, r.shp0);
            std::printf("  geometry: %d triangles, %d vertex indices sent%s\n", r.triangles, r.facepoints, bo.triStrip ? (", " + std::to_string(r.strips) + " triangle strips").c_str() : " (triangle lists)");
            if (r.optimizedTextures || r.texturesKept)
                std::printf("  textures for Brawl: %d re-encoded (%zu -> %zu bytes), %d already optimal (kept)\n", r.optimizedTextures,
                            r.textureBytesBefore, r.textureBytesAfter, r.texturesKept);
            if (r.foldedUvs) std::printf("  %d triangle UV ranges moved into 0..1 (repeat / mirror wrapping no longer needed)\n", r.foldedUvs);
            if (r.extraUvLayers) std::printf("  %d extra UV layer array(s) (mesh UV layers no texture reference uses)\n", r.extraUvLayers);
            if (bo.lightScale > 1) std::printf("  lighting x%d on %d lit stage(s) (--light-scale 1 for the game's own levels)\n", bo.lightScale >= 4 ? 4 : 2, r.brightenedStages);
            if (r.weldedVertices) std::printf("  %d identical vertices merged\n", r.weldedVertices);
            if (r.degenerateRemoved) std::printf("  %d degenerate (zero-area) triangles removed\n", r.degenerateRemoved);
            if (r.duplicateTextures) std::printf("  %d duplicate texture(s) merged\n", r.duplicateTextures);
            for (auto& w : r.warnings) std::printf("  warning: %s\n", w.c_str());
            return 0;
        }
        if (cmd == "replace-texture") {
            need(6);
            auto d = Document::open(a[1]);
            int e = std::stoi(a[2]), t = std::stoi(a[3]);
            std::vector<uint8_t> rgba;
            int w, h;
            if (!readImage(a[4], rgba, w, h)) throw FormatError("cannot read image " + a[4]);
            bool keep = std::find(a.begin(), a.end(), "--keep-palette") != a.end();
            d->replaceImage(e, t, rgba, w, h, keep);
            d->save(a[5]);
            std::printf("texture %d of entry %d replaced, saved %s\n", t, e, a[5].c_str());
            return 0;
        }
        if (cmd == "replace-entry") {
            need(5);
            auto d = Document::open(a[1]);
            d->replaceEntry(std::stoi(a[2]), readFile(a[3]));
            d->save(a[4]);
            std::printf("saved %s\n", a[4].c_str());
            return 0;
        }
        if (cmd == "shaders") {
            need(3);
            auto d = Document::open(a[1]);
            fs::create_directories(a[2]);
            int n = 0;
            for (size_t e = 0; e < d->models.size(); ++e) {
                if (!d->models[e].model) continue;
                const Model& m = *d->models[e].model;
                for (size_t i = 0; i < m.materials.size(); ++i) {
                    tev::Program p = tev::build(m, &m.materials[i]);
                    std::string base = "e" + std::to_string(e) + "_mat" + std::to_string(i);
                    std::string nm = m.materials[i].name;
                    for (char& c : nm) if (!std::isalnum(uint8_t(c)) && c != '_') c = '_';
                    base += "_" + nm;
                    std::string lst = "// " + m.name + " / " + m.materials[i].name + "\n" + p.listing(m, &m.materials[i]);
                    std::string gl = p.glsl();
                    writeFile((fs::path(a[2]) / (base + ".tev.txt")).string(), Bytes(lst.begin(), lst.end()));
                    writeFile((fs::path(a[2]) / (base + ".frag.glsl")).string(), Bytes(gl.begin(), gl.end()));
                    ++n;
                }
            }
            std::printf("decompiled %d material shaders to %s\n", n, a[2].c_str());
            return 0;
        }
        if (cmd == "repack") {
            need(3);
            auto d = Document::open(a[1]);
            for (auto& e : d->fsys.entries) e.modified = true;
            d->save(a[2]);
            auto check = Document::open(a[2]);
            bool same = check->fsys.entries.size() == d->fsys.entries.size();
            for (size_t i = 0; same && i < d->fsys.entries.size(); ++i)
                same = check->fsys.entries[i].data == d->fsys.entries[i].data;
            std::printf("repacked to %s (%s)\n", a[2].c_str(), same ? "verified identical contents" : "MISMATCH");
            return same ? 0 : 2;
        }
        if (cmd == "bones") {
            need(2);
            auto d = Document::open(a[1]);
            int e = pickEntry(*d, entry);
            if (e < 0 || !d->models[size_t(e)].model) throw FormatError("no model entry");
            auto kindName = [](BoneKind k) {
                switch (k) { case BoneKind::HsdJoint: return "joint"; case BoneKind::SdrJoint: return "joint"; case BoneKind::SdrNull: return "null";
                             case BoneKind::SdrMesh: return "mesh"; default: return "other"; }
            };
            bool editing = a.size() > 2 && a[2].rfind("--", 0) != 0;
            if (!editing) {
                const Model& m = *d->models[size_t(e)].model;
                std::printf("entry %d: %zu bones\n", e, m.bones.size());
                std::function<void(int, int)> pr = [&](int b, int depth) {
                    const Bone& bn = m.bones[size_t(b)];
                    std::printf("%4d  %*s%s  (%s%s)\n", b, depth * 2, "", bn.name.c_str(), kindName(bn.kind), bn.hidden ? ", hidden" : "");
                    for (int c : bn.children) pr(c, depth + 1);
                };
                for (size_t i = 0; i < m.bones.size(); ++i) if (m.bones[i].parent < 0) pr(int(i), 0);
                return 0;
            }
            auto vec3 = [](const std::string& s) {
                Vec3 v;
                if (std::sscanf(s.c_str(), "%f,%f,%f", &v.x, &v.y, &v.z) != 3) throw FormatError("expected X,Y,Z: " + s);
                return v;
            };
            auto boneArg = [&](const std::string& key) {
                int b = findBone(*d->models[size_t(e)].model, key);
                if (b < 0) throw FormatError("no bone '" + key + "' (see: fsysview bones <file>)");
                return b;
            };
            int edits = 0;
            bool thisEntryOnly = false;
            for (auto& x : a) if (x == "--this-entry-only") thisEntryOnly = true;
            for (size_t i = 3; i < a.size(); ++i) {
                const std::string& o = a[i];
                if (o == "--entry") { ++i; continue; }
                if (o == "--this-entry-only") continue;
                BoneEdit be;
                auto arg = [&]() -> const std::string& { if (i + 1 >= a.size()) throw FormatError(o + " needs an argument"); return a[++i]; };
                if (o == "--move-up" || o == "--move-down") {
                    be.op = BoneEdit::Op::Reorder; be.bone = boneArg(arg()); be.delta = o == "--move-up" ? -1 : 1;
                } else if (o == "--move") {
                    be.op = BoneEdit::Op::Move; be.bone = boneArg(arg()); be.newParent = boneArg(arg());
                } else if (o == "--insert-parent") {
                    be.op = BoneEdit::Op::InsertParent; be.bone = boneArg(arg()); be.name = arg();
                    while (i + 1 < a.size()) {
                        const std::string& n = a[i + 1];
                        if (n == "--at") { ++i; be.trans = vec3(arg()); }
                        else if (n == "--rot") { ++i; Vec3 r = vec3(arg()); be.rot = r * (3.14159265358979f / 180.f); }
                        else if (n == "--scale") { ++i; be.scale = vec3(arg()); }
                        else if (n == "--at-bone") { ++i; be.atBone = true; }
                        else break;
                    }
                } else if (o == "--rename") { be.op = BoneEdit::Op::Rename; be.bone = boneArg(arg()); be.name = arg(); }
                else if (o == "--add") {
                    be.op = BoneEdit::Op::Add; be.bone = boneArg(arg()); be.name = arg();
                    while (i + 2 < a.size() + 1 && i + 1 < a.size()) {
                        const std::string& n = a[i + 1];
                        if (n == "--at") { ++i; be.trans = vec3(arg()); }
                        else if (n == "--rot") { ++i; Vec3 r = vec3(arg()); be.rot = r * (3.14159265358979f / 180.f); }
                        else if (n == "--scale") { ++i; be.scale = vec3(arg()); }
                        else break;
                    }
                } else if (o == "--duplicate" || o == "--duplicate-tree") {
                    be.op = BoneEdit::Op::Duplicate; be.bone = boneArg(arg()); be.withChildren = o == "--duplicate-tree";
                    if (i + 1 < a.size() && a[i + 1] == "--as") { ++i; be.name = arg(); }
                } else if (o == "--remove" || o == "--remove-delete") {
                    be.op = BoneEdit::Op::Remove; be.bone = boneArg(arg());
                    be.mode = o == "--remove" ? RemoveMode::MoveToParent : RemoveMode::DeleteParts;
                } else throw FormatError("unknown bones option " + o);
                BoneEditResult r = d->editBones(e, be, !thisEntryOnly);
                std::printf("%s\n", r.message.c_str());
                for (auto& w : r.warnings) std::printf("  note: %s\n", w.c_str());
                ++edits;
            }
            if (!edits) throw FormatError("no edits given");
            d->save(a[2]);
            std::printf("saved %s\n", a[2].c_str());
            return 0;
        }
#ifdef FSYSVIEW_GUI
        if (cmd == "render") {
            need(3);
            RenderOptions o;
            o.entry = entry; o.anim = anim; o.frame = frame; o.tpose = tpose && anim < 0;
            for (size_t i = 3; i < a.size(); ++i) {
                if (a[i] == "--size" && i + 2 < a.size()) { o.width = std::stoi(a[i + 1]); o.height = std::stoi(a[i + 2]); }
                if (a[i] == "--yaw" && i + 1 < a.size()) o.yaw = std::stof(a[i + 1]);
                if (a[i] == "--pitch" && i + 1 < a.size()) o.pitch = std::stof(a[i + 1]);
                if (a[i] == "--shiny") o.shiny = true;
                if (a[i] == "--skeleton") o.skeleton = true;
                if (a[i] == "--wire") o.wireframe = true;
            }
            return renderOffscreen(a[1], a[2], o);
        }
#endif
        usage();
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}

}  // namespace fv
