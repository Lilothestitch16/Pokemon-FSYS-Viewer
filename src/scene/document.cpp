#include "document.h"
#include "import/import.h"

#include <cmath>
#include <filesystem>

#include "formats/gxtexture.h"
#include "formats/hsd.h"
#include "formats/pkx.h"
#include "formats/sdr.h"

namespace fv {

std::unique_ptr<Document> Document::open(const std::string& path) {
    auto doc = std::make_unique<Document>();
    doc->path = path;
    if (isImportable(path)) {
        // another tool's model: one pseudo-entry holding the converted model
        doc->imported = true;
        doc->isArchive = false;
        FsysEntry e;
        e.name = std::filesystem::path(path).filename().string();
        doc->fsys.entries.push_back(std::move(e));
        doc->models.resize(1);
        doc->models[0].entry = 0;
        doc->models[0].kind = EntryKind::Imported;
        doc->models[0].model = importModel(path, &doc->importNotes);
        return doc;
    }
    Bytes raw = readFile(path);
    if (raw.size() >= 4 && std::memcmp(raw.data(), "FSYS", 4) == 0) {
        doc->fsys = Fsys::load(raw);
        doc->game = doc->fsys.guessGame();
    } else {
        // Loose file: wrap as a single uncompressed pseudo-entry.
        doc->isArchive = false;
        FsysEntry e;
        e.name = std::filesystem::path(path).filename().string();
        e.data = std::move(raw);
        doc->fsys.entries.push_back(std::move(e));
    }
    doc->models.resize(doc->fsys.entries.size());
    for (size_t i = 0; i < doc->fsys.entries.size(); ++i) doc->reparse(int(i));
    if (doc->game == Game::Unknown)
        for (auto& m : doc->models)
            if (m.model && m.model->game != Game::Unknown) { doc->game = m.model->game; break; }
    return doc;
}

const char* Document::entryLabel(int e) const {
    switch (models[e].kind) {
        case EntryKind::Pkx: return "PKX model";
        case EntryKind::Dat: return "DAT model";
        case EntryKind::Sdr: return "SDR model";
        case EntryKind::Imported: return "imported model";
        default: return "data";
    }
}

void Document::reparse(int e) {
    if (imported) return;  // nothing to re-read: the model is not backed by entry bytes
    EntryModel& em = models[e];
    em.entry = e;
    em.error.clear();
    const Bytes& d = fsys.entries[e].data;
    auto model = std::make_unique<Model>();
    model->name = fsys.entries[e].name;
    model->game = game;
    try {
        PkxInfo pk = probePkx(d, game);
        if (game != Game::PBR && pk.valid) {
            em.kind = EntryKind::Pkx;
            loadPkx(d, game, *model);
        } else if (looksLikeSdr(d) && game != Game::Colosseum && game != Game::XD) {
            em.kind = EntryKind::Sdr;
            model->game = Game::PBR;
            loadSdr(d, *model);
        } else if (d.size() > 0x20 && rd32(d, 0) == d.size()) {
            em.kind = EntryKind::Dat;
            model->container = "HSD DAT";
            loadHsd(d, 0, *model);
        } else if (looksLikeSdr(d)) {
            em.kind = EntryKind::Sdr;
            model->game = Game::PBR;
            loadSdr(d, *model);
        } else {
            em.kind = EntryKind::None;
            em.model.reset();
            return;
        }
        model->computeBounds();
        model->mergeDuplicates(d);
        em.model = std::move(model);
    } catch (const std::exception& ex) {
        em.error = ex.what();
        em.model.reset();
    }
}

void Document::save(const std::string& outPath) {
    if (imported)
        throw FormatError("an imported model is not an archive: export it, or use Replace model in an opened .fsys");
    if (isArchive) writeFile(outPath, fsys.save());
    else writeFile(outPath, fsys.entries[0].data);
    for (auto& e : fsys.entries) e.modified = false;
    dirty = false;
}

double Document::readField(int e, const Field& f) const {
    const Bytes& d = fsys.entries[e].data;
    switch (f.type) {
        case FieldType::U8: return rd8(d, f.offset);
        case FieldType::S8: return rds8(d, f.offset);
        case FieldType::U16: case FieldType::Hex16: return rd16(d, f.offset);
        case FieldType::S16: return rds16(d, f.offset);
        case FieldType::U32: case FieldType::Hex32: return rd32(d, f.offset);
        case FieldType::F32: case FieldType::Angle: return rdf(d, f.offset);
        default: return rd32(d, f.offset);
    }
}

static void markDirty(Document& doc, int e) {
    doc.fsys.entries[e].modified = true;
    doc.dirty = true;
    doc.reparse(e);
}

void Document::writeField(int e, const Field& f, double v) {
    Bytes& d = fsys.entries[e].data;
    std::vector<size_t> at{f.offset};
    at.insert(at.end(), f.mirrors.begin(), f.mirrors.end());
    double primary = v;
    for (size_t o : at) {
        v = primary;
        if (f.mergeMask && o != f.offset) {  // a merged copy keeps its own bits outside the mask
            uint32_t old = f.type == FieldType::U8 ? rd8(d, o) : (f.type == FieldType::U16 || f.type == FieldType::Hex16) ? rd16(d, o) : rd32(d, o);
            v = double((old & ~f.mergeMask) | (uint32_t(primary) & f.mergeMask));
        }
        switch (f.type) {
        case FieldType::U8: wr8(d, o, uint8_t(std::clamp(v, 0.0, 255.0))); break;
        case FieldType::S8: wr8(d, o, uint8_t(int8_t(std::clamp(v, -128.0, 127.0)))); break;
        case FieldType::U16: case FieldType::Hex16: wr16(d, o, uint16_t(std::clamp(v, 0.0, 65535.0))); break;
        case FieldType::S16: wr16(d, o, uint16_t(int16_t(std::clamp(v, -32768.0, 32767.0)))); break;
        case FieldType::U32: case FieldType::Hex32: wr32(d, o, uint32_t(std::clamp(v, 0.0, 4294967295.0))); break;
        case FieldType::F32: case FieldType::Angle: wrf(d, o, float(v)); break;
        default: return;
        }
    }
    markDirty(*this, e);
}

void Document::readColor(int e, const Field& f, float c[4]) const {
    const Bytes& d = fsys.entries[e].data;
    int n = f.type == FieldType::RGB8 ? 3 : 4;
    for (int i = 0; i < 4; ++i) c[i] = i < n ? rd8(d, f.offset + i) / 255.f : 1.f;
}

void Document::writeColor(int e, const Field& f, const float c[4]) {
    Bytes& d = fsys.entries[e].data;
    int n = f.type == FieldType::RGB8 ? 3 : 4;
    std::vector<size_t> at{f.offset};
    at.insert(at.end(), f.mirrors.begin(), f.mirrors.end());
    for (size_t o : at)
        for (int i = 0; i < n; ++i) wr8(d, o + size_t(i), uint8_t(std::lround(std::clamp(c[i], 0.f, 1.f) * 255.f)));
    markDirty(*this, e);
}

void Document::replaceImage(int e, int image, const std::vector<uint8_t>& rgba, int w, int h, bool keepPalette) {
    Model* m = models[e].model.get();
    if (!m || image < 0 || size_t(image) >= m->images.size()) throw FormatError("no such image");
    const Image& im = m->images[image];
    if (!gx::isKnownFormat(im.format)) throw FormatError("image format cannot be encoded");
    Bytes& d = fsys.entries[e].data;
    std::vector<uint8_t> src = (w == im.width && h == im.height) ? rgba : gx::resize(rgba, w, h, im.width, im.height);
    std::vector<uint8_t> pal;
    if (gx::isPaletted(im.format) && im.palOffset && inRange(d, im.palOffset, im.palCount * 2))
    {
        int pf = im.palFormat < 0 ? 0 : im.palFormat;
        if (keepPalette) {
            pal = gx::decodePalette(&d[im.palOffset], im.palCount, pf);
        } else {
            // C14X2 palettes are huge; cap the quantiser at 256 colours
            int n = int(std::min<size_t>(im.palCount, 256));
            pal = gx::buildPalette(src, n);
            // keep alpha semantics of the TLUT format, then round-trip so
            // pixel matching uses exactly the colours the hardware will see
            Bytes enc = gx::encodePalette(pal, pf);
            std::memcpy(&d[im.palOffset], enc.data(), enc.size());
            pal = gx::decodePalette(enc.data(), size_t(n), pf);
        }
    }
    size_t off = im.dataOffset, used = 0;
    int lw = im.width, lh = im.height;
    for (int level = 0; level < im.mipLevels; ++level) {
        Bytes enc = gx::encode(im.format, src, lw, lh, pal.empty() ? nullptr : &pal);
        if (used + enc.size() > im.dataCapacity || !inRange(d, off, enc.size())) break;
        std::memcpy(&d[off], enc.data(), enc.size());
        off += enc.size();
        used += enc.size();
        if (lw == 1 && lh == 1) break;
        src = gx::halfSize(src, lw, lh);
        lw = std::max(1, lw / 2);
        lh = std::max(1, lh / 2);
    }
    markDirty(*this, e);
}

bool Document::setKeyValue(int e, const Curve& c, size_t key, float value) {
    Bytes& d = fsys.entries[e].data;
    bool ok = c.kind == CurveKind::HsdFobj ? hsdWriteKeyValue(d, c, key, value) : sdrWriteKeyValue(d, c, key, value);
    for (const Curve& mc : c.mirrors)
        if (key < mc.keys.size()) mc.kind == CurveKind::HsdFobj ? hsdWriteKeyValue(d, mc, key, value) : sdrWriteKeyValue(d, mc, key, value);
    if (ok) markDirty(*this, e);
    return ok;
}

void Document::replaceEntry(int e, const Bytes& raw) {
    fsys.entries[e].data = raw;
    markDirty(*this, e);
}

void Document::setBoneRest(int e, int bone, const Vec3& r, const Vec3& s, const Vec3& t) {
    Model* m = models[e].model.get();
    if (!m || bone < 0 || size_t(bone) >= m->bones.size()) return;
    const Bone& b = m->bones[bone];
    Bytes& d = fsys.entries[e].data;
    for (int i = 0; i < 3; ++i) {
        if (b.rotOffset) wrf(d, b.rotOffset + i * 4, r[i]);
        if (b.scaleOffset) wrf(d, b.scaleOffset + i * 4, s[i]);
        if (b.transOffset) wrf(d, b.transOffset + i * 4, t[i]);
    }
    markDirty(*this, e);
}

std::vector<int> Document::matchingSkeletons(int e) const {
    std::vector<int> v;
    const Model* a = models[size_t(e)].model.get();
    if (!a) return v;
    for (size_t i = 0; i < models.size(); ++i) {
        const Model* b = models[i].model.get();
        if (int(i) == e || !b || b->bones.size() != a->bones.size() || models[i].kind != models[size_t(e)].kind) continue;
        bool same = true;
        for (size_t k = 0; k < a->bones.size() && same; ++k)
            same = a->bones[k].name == b->bones[k].name && a->bones[k].parent == b->bones[k].parent;
        if (same) v.push_back(int(i));
    }
    return v;
}

BoneEditResult Document::editBones(int e, const BoneEdit& edit, bool alsoMatching) {
    if (imported) throw FormatError("bone editing changes game files: export the imported model, or open a game archive");
    std::vector<int> targets{e};
    if (alsoMatching) for (int i : matchingSkeletons(e)) targets.push_back(i);
    std::vector<Bytes> before;
    for (int t : targets) before.push_back(fsys.entries[size_t(t)].data);
    auto rollback = [&]() {
        for (size_t i = 0; i < targets.size(); ++i)
            if (fsys.entries[size_t(targets[i])].data != before[i]) { fsys.entries[size_t(targets[i])].data = before[i]; reparse(targets[i]); }
    };
    BoneEditResult first;
    for (size_t i = 0; i < targets.size(); ++i) {
        int t = targets[i];
        EntryModel& em = models[size_t(t)];
        if (!em.model) { rollback(); throw FormatError("the entry has no model"); }
        ModelFormat fmt = em.kind == EntryKind::Sdr ? ModelFormat::Sdr : em.kind == EntryKind::Pkx ? ModelFormat::Pkx : ModelFormat::Dat;
        BoneEditResult r;
        try {
            r = applyBoneEdit(fsys.entries[size_t(t)].data, fmt, game, *em.model, edit);
        } catch (...) {
            rollback();
            throw;
        }
        markDirty(*this, t);
        if (!models[size_t(t)].model) {  // the edited entry must still load
            std::string err = models[size_t(t)].error;
            rollback();
            throw FormatError("the edited model could not be read back (" + err + "); the edit was undone");
        }
        if (i == 0) first = r;
    }
    if (targets.size() > 1) {
        std::string list;
        for (size_t i = 1; i < targets.size(); ++i) list += (i > 1 ? ", " : "") + std::to_string(targets[i]);
        first.message += " (also in entry " + list + ")";
    }
    return first;
}

}  // namespace fv
