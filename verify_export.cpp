// Round-trip check: read the files the exporters wrote and report every
// structural problem, field by field.
#include <cstdio>
#include <string>
#include "export/brres_reader.h"
#include "util/binary.h"
using namespace fv;

static int failures = 0;
static void check(bool ok, const std::string& what, const std::string& detail) {
    std::printf("  [%s] %s%s%s\n", ok ? "ok" : "FAIL", what.c_str(),
                detail.empty() ? "" : " - ", detail.c_str());
    if (!ok) ++failures;
}

static void report(const std::string& label, bool ok, const std::string& err) {
    std::printf("%s: %s%s%s\n", label.c_str(), ok ? "valid" : "INVALID",
                err.empty() ? "" : " - ", err.c_str());
    if (!ok) ++failures;
}

int main(int argc, char** argv) {
    std::string dir = argc > 1 ? argv[1] : "testdata";
    // ---- BRRES with model ----
    {
        Bytes f = readFile(dir + "/cube.brres");
        BrresFile b;
        std::string err;
        bool ok = readBrres(f, b, err);
        report(dir + "/cube.brres", ok, err);
        std::printf("  version 0x%X, %zu resources\n", b.version, b.resources.size());
        for (const BrresResource& r : b.resources) {
            std::printf("  %-5s %-12s %6zu bytes @0x%zX\n", r.group.c_str(), r.name.c_str(),
                        r.data.size(), r.offset);
            if (r.data.size() >= 8) {
                std::string magic(reinterpret_cast<const char*>(r.data.data()), 4);
                check(magic == "MDL0" || magic == "TEX0" || magic == "CHR0", "magic of " + r.name, magic);
            }
        }
        for (const BrresResource& r : b.resources) {
            if (r.data.size() < 8 || std::string(reinterpret_cast<const char*>(r.data.data()), 4) != "MDL0") continue;
            Mdl0File m;
            std::string e2;
            bool mok = readMdl0(r.data, m, e2);
            report("  MDL0 '" + r.name + "'", mok, e2);
            std::printf("  version %u, %d nodes, %u verts, %u faces\n", m.version, m.nodeCount, m.numVertices,
                        m.numFaces);
            std::printf("  bones %zu, verts %zu, norms %zu, uvs %zu, mats %zu, shaders %zu, objects %zu, tex %zu\n",
                        m.bones.size(), m.vertices.size(), m.normals.size(), m.uvs.size(), m.materials.size(),
                        m.shaders.size(), m.objects.size(), m.textures.size());
            for (const Mdl0BoneInfo& bn : m.bones)
                std::printf("    bone %-8s node %d parent %d flags 0x%X\n", bn.name.c_str(), bn.nodeId, bn.parent,
                            bn.flags);
            for (const Mdl0MaterialInfo& mt : m.materials)
                std::printf("    mat  %-8s gens %d stages %d textures %d -> %s\n", mt.name.c_str(), mt.numTexGens,
                            mt.numStages, mt.numTextures, mt.textures.empty() ? "(none)" : mt.textures[0].c_str());
            for (const Mdl0ObjectInfo& ob : m.objects)
                std::printf("    obj  %-8s node %d verts %d faces %d tris-in-dl %u cmds %d\n", ob.name.c_str(),
                            ob.nodeId, ob.numVerts, ob.numFaces, ob.dlTriangleCount, ob.dlCommands);
        }
    }
    // ---- standalone MDL0 ----
    {
        Bytes f = readFile(dir + "/cube.mdl0");
        Mdl0File m;
        std::string err;
        bool ok = readMdl0(f, m, err);
        report(dir + "/cube.mdl0", ok, err);
    }
    // ---- standalone CHR0 ----
    {
        Bytes f = readFile(dir + "/wave.chr0");
        Chr0File c;
        std::string err;
        bool ok = readChr0(f, c, err);
        report(dir + "/wave.chr0", ok, err);
        std::printf("  version %u frames %d entries %d loop %d\n", c.version, c.numFrames, c.numEntries, c.loop ? 1 : 0);
        for (const Chr0EntryInfo& e : c.entries) {
            std::printf("    entry %-8s code 0x%06X exists S%d R%d T%d fmt S%d R%d T%d blocks %zu\n",
                        e.name.c_str(), e.code, e.exists[0], e.exists[1], e.exists[2], e.formats[0], e.formats[1],
                        e.formats[2], e.blockSizes.size());
            for (size_t i = 0; i < e.blockSizes.size(); ++i)
                std::printf("      block %zu: %d bytes\n", i, e.blockSizes[i]);
        }
    }
    // ---- BRRES of animations ----
    {
        Bytes f = readFile(dir + "/anims.brres");
        BrresFile b;
        std::string err;
        bool ok = readBrres(f, b, err);
        report(dir + "/anims.brres", ok, err);
        for (const BrresResource& r : b.resources) {
            Chr0File c;
            std::string e2;
            bool cok = readChr0(r.data, c, e2);
            report("  CHR0 '" + r.name + "'", cok, e2);
            if (cok) std::printf("  %d frames, %d entries\n", c.numFrames, c.numEntries);
        }
    }
    std::printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL CHECKS PASSED", failures,
                failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
