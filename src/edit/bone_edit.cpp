#include "bone_edit.h"

#include <cstring>

#include "formats/pkx.h"

namespace fv {

int findBone(const Model& m, const std::string& key) {
    for (size_t i = 0; i < m.bones.size(); ++i)
        if (m.bones[i].name == key) return int(i);
    if (!key.empty() && key.find_first_not_of("0123456789") == std::string::npos) {
        long v = std::stol(key);
        if (v >= 0 && size_t(v) < m.bones.size()) return int(v);
    }
    return -1;
}

// Re-assembles a PKX around a DAT of a different size. Everything after the
// old (0x20-aligned) DAT is kept byte for byte behind the new one.
static Bytes pkxWithDat(const Bytes& pkx, const PkxInfo& p, const Bytes& dat) {
    size_t oldEnd = alignUp(p.datOffset + p.datSize, 0x20);
    Bytes out(pkx.begin(), pkx.begin() + long(p.datOffset));
    out.insert(out.end(), dat.begin(), dat.end());
    out.resize(alignUp(out.size(), 0x20), 0);
    if (oldEnd < pkx.size()) out.insert(out.end(), pkx.begin() + long(oldEnd), pkx.end());
    wr32(out, 0, uint32_t(dat.size()));
    return out;
}

BoneEditResult applyBoneEdit(Bytes& bytes, ModelFormat fmt, Game game, const Model& model, const BoneEdit& edit) {
    if (edit.op != BoneEdit::Op::Add || edit.bone >= 0) {
        if (edit.bone < 0 || size_t(edit.bone) >= model.bones.size()) throw FormatError("no such bone");
    }
    if ((edit.op == BoneEdit::Op::Rename || edit.op == BoneEdit::Op::Add || edit.op == BoneEdit::Op::InsertParent) && edit.name.empty())
        throw FormatError("a bone name is required");
    for (char c : edit.name)
        if (uint8_t(c) < 0x20) throw FormatError("bone names cannot contain control characters");
    if (edit.op == BoneEdit::Op::Add && edit.bone < 0) throw FormatError("choose the parent bone for the new bone");
    if (edit.op == BoneEdit::Op::Duplicate && model.bones[size_t(edit.bone)].parent < 0)
        throw FormatError("the root bone cannot be duplicated (a model has a single root); duplicate a bone below it");

    if (edit.op == BoneEdit::Op::Move) {
        const Model& m = model;
        if (edit.newParent < 0 || size_t(edit.newParent) >= m.bones.size()) throw FormatError("choose the new parent bone");
        if (m.bones[size_t(edit.bone)].parent < 0) throw FormatError("the root bone cannot be moved");
        if (edit.newParent == m.bones[size_t(edit.bone)].parent) throw FormatError(m.bones[size_t(edit.bone)].name + " is already under " + m.bones[size_t(edit.newParent)].name);
        for (int x = edit.newParent; x >= 0; x = m.bones[size_t(x)].parent)
            if (x == edit.bone) throw FormatError("a bone cannot be moved under itself or one of its own children");
    }
    if (edit.op == BoneEdit::Op::Reorder) {
        if (edit.delta != -1 && edit.delta != 1) throw FormatError("a bone moves up or down one place at a time");
        int p = model.bones[size_t(edit.bone)].parent;
        std::vector<int> sib;
        if (p >= 0) sib = model.bones[size_t(p)].children;
        else for (size_t i = 0; i < model.bones.size(); ++i) if (model.bones[i].parent < 0) sib.push_back(int(i));
        long at = long(std::find(sib.begin(), sib.end(), edit.bone) - sib.begin()) + edit.delta;
        if (at < 0) throw FormatError(model.bones[size_t(edit.bone)].name + " is already the first of its siblings");
        if (at >= long(sib.size())) throw FormatError(model.bones[size_t(edit.bone)].name + " is already the last of its siblings");
    }
    BoneEdit ed = edit;
    if (ed.op == BoneEdit::Op::InsertParent && ed.atBone) {
        Pose rest;
        restPose(model, rest);
        ed.trans = rest.local[size_t(ed.bone)].translation();
        ed.rot = {0, 0, 0};
        ed.scale = {1, 1, 1};
    }
    for (auto& b : model.bones)
        if (b.name == ed.name && ed.op != BoneEdit::Op::Remove && ed.op != BoneEdit::Op::Duplicate && ed.op != BoneEdit::Op::Move &&
            ed.op != BoneEdit::Op::Reorder)
            throw FormatError("a bone named '" + ed.name + "' already exists");
    BoneEditResult r;
    switch (fmt) {
        case ModelFormat::Sdr: {
            Bytes work = bytes;
            r = sdrBoneEdit(work, model, ed);
            bytes.swap(work);
            break;
        }
        case ModelFormat::Dat: {
            Bytes dat(bytes.begin(), bytes.begin() + long(std::min<size_t>(bytes.size(), rd32(bytes, 0))));
            r = hsdBoneEdit(dat, 0x20, model, ed);
            bytes.swap(dat);
            break;
        }
        case ModelFormat::Pkx: {
            PkxInfo p = probePkx(bytes, game);
            if (!p.valid) throw FormatError("not a PKX container");
            Bytes dat(bytes.begin() + long(p.datOffset), bytes.begin() + long(p.datOffset + p.datSize));
            r = hsdBoneEdit(dat, p.datOffset + 0x20, model, ed);
            Bytes out = pkxWithDat(bytes, p, dat);
            bytes.swap(out);
            break;
        }
    }
    return r;
}

}  // namespace fv
