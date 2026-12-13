// Command-line front end: inspection, extraction, export, batch editing and
// headless rendering.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <iostream>

#include "app.h"
#include "export/brres.h"
#include "export/exporters.h"
#include "formats/gxtexture.h"
#include "scene/document.h"
#include "scene/tev.h"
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
        "  fsysview textures <file> <dir>          export every texture as PNG\n"
        "  fsysview export <file> <out.glb|.obj> [--entry N] [--anim N --frame F] [--tpose]\n"
        "                                          glTF 2.0 (skeleton, skin, materials, textures, animations) or OBJ\n"
        "  fsysview brawl <file> <out.brres> [--entry N] [--name NAME] [--tpose] [--no-anims]\n"
        "                  [--bone-prefix TEXT] [--material-prefix TEXT] [--tristrip]\n"
        "                  [--no-chr0] [--no-srt0] [--no-pat0] [--no-clr0] [--no-vis0] [--no-shp0] [--only chr0,srt0,...]\n"
        "                                          convert to Super Smash Bros. Brawl: MDL0 v9 (materials,\n"
        "                                          compiled TEV shaders), TEX0/PLT0, CHR0 v4, SRT0 v4,\n"
        "                                          PAT0 v3, CLR0 v3, VIS0 v3, SHP0 v3\n"
        "  fsysview replace-texture <file> <entry> <texture#> <image.png> <out>\n"
        "                                          re-encode a PNG into the texture's GX format (mips rebuilt,\n"
        "                                          palette regenerated unless --keep-palette)\n"
        "  fsysview replace-entry <file> <entry> <raw.bin> <out>\n"
        "                                          swap a whole decompressed entry and recompress\n"
        "  fsysview shaders <file> <dir>           decompile every material's shader: TEV stage listing\n"
        "                                          (.tev.txt) and the generated GLSL (.frag.glsl)\n"
        "  fsysview repack <file> <out>            rebuild/recompress the archive (round-trip test)\n"
#ifdef FSYSVIEW_GUI
        "  fsysview render <file> <out.png> [--entry N] [--anim N] [--frame F] [--size W H]\n"
        "                  [--yaw D] [--pitch D] [--shiny] [--skeleton] [--wire] [--tpose]\n"
#endif
    );
}

static int pickEntry(const Document& d, int requested) {
    if (requested >= 0) return requested;
    for (size_t i = 0; i < d.models.size(); ++i)
        if (d.models[i].model) return int(i);
    return -1;
}

int runCli(const std::vector<std::string>& a) {
    if (a.empty() || a[0] == "help" || a[0] == "-h" || a[0] == "--help") { usage(); return 0; }
    try {
        const std::string& cmd = a[0];
        auto need = [&](size_t n) { if (a.size() < n) { usage(); throw FormatError("missing arguments"); } };
        int entry = -1, anim = -1;
        float frame = 0;
        bool tpose = false;
        for (auto& s_ : a) if (s_ == "--tpose") tpose = true;
        for (size_t i = 1; i + 1 < a.size(); ++i) {
            if (a[i] == "--entry") entry = std::stoi(a[i + 1]);
            if (a[i] == "--anim") anim = std::stoi(a[i + 1]);
            if (a[i] == "--frame") frame = std::stof(a[i + 1]);
        }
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
            int total = 0;
            for (size_t i = 0; i < d->models.size(); ++i)
                if (d->models[i].model)
                    total += exportTextures(*d->models[i].model, a[2], "e" + std::to_string(i) + "_");
            std::printf("wrote %d textures to %s\n", total, a[2].c_str());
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
            if (ext == ".obj") {
                const Animation* an = anim >= 0 && size_t(anim) < m.anims.size() ? &m.anims[anim] : nullptr;
                exportObj(m, out, an, frame, tpose);
            } else {
                exportGltf(m, out, true, tpose);
            }
            std::printf("exported entry %d (%s) to %s\n", e, m.name.c_str(), out.c_str());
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
                if (a[i] == "--material-prefix" && i + 1 < a.size()) bo.materialPrefix = a[i + 1];
                if (a[i] == "--tev-test" && i + 1 < a.size()) bo.tevTestPath = a[i + 1];
            }
            BrresReport r = exportBrres(*d->models[e].model, d->entryData(e), a[2], bo);
            std::printf("wrote %s: MDL0 v9 (%d bones, %d objects, %d materials/shaders, up to %d TEV stages), "
                        "%d TEX0, %d PLT0, %d CHR0, %d SRT0, %d PAT0, %d CLR0, %d VIS0, %d SHP0\n", a[2].c_str(), r.bones,
                        r.objects, r.materials, r.maxStages, r.textures, r.palettes, r.chr0, r.srt0, r.pat0, r.clr0, r.vis0, r.shp0);
            std::printf("  geometry: %d vertex indices sent%s\n", r.facepoints, bo.triStrip ? (", " + std::to_string(r.strips) + " triangle strips").c_str() : " (triangle lists)");
            if (r.weldedVertices) std::printf("  %d identical vertices merged\n", r.weldedVertices);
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
#ifdef FSYSVIEW_GUI
        if (cmd == "render") {
            need(3);
            RenderOptions o;
            o.entry = entry; o.anim = anim; o.frame = frame; o.tpose = tpose;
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
