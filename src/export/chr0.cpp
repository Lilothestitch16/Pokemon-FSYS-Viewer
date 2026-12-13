#include "chr0.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <vector>

#include "brres.h"

namespace fv {

namespace {

constexpr int kChr0Header = 0x28;
constexpr int kEntryBase = 8;      // stringOffset + code
constexpr int kEntrySlots = 9;     // Sx Sy Sz Rx Ry Rz Tx Ty Tz

enum AnimFormat : int { AF_None = 0, AF_I4 = 1, AF_I6 = 2, AF_I12 = 3, AF_L1 = 4, AF_L4 = 6 };

struct CurveData {
    bool exists = false;
    bool fixed = true;          // a single constant value
    float fixedValue = 0.f;
    std::vector<float> frames;  // per frame value (frameCount entries)
    float tangent = 0.f;        // constant tangent (Hermite slope, per frame)
    int format = AF_I12;
};

// Resamples a curve to one value per integer frame.
std::vector<float> sampleCurve(const Curve& c, int frames, float startFrame) {
    std::vector<float> out(size_t(frames), 0.f);
    if (c.keys.empty()) return out;
    for (int f = 0; f < frames; ++f) out[size_t(f)] = c.evaluate(startFrame + float(f));
    return out;
}

// Linear slope in value-per-frame between neighbours (central difference).
std::vector<float> slopes(const std::vector<float>& v) {
    std::vector<float> t(v.size(), 0.f);
    for (size_t i = 0; i < v.size(); ++i) {
        float a = i > 0 ? v[i] - v[i - 1] : 0.f;
        float b = i + 1 < v.size() ? v[i + 1] - v[i] : 0.f;
        if (i == 0) t[i] = b;
        else if (i + 1 == v.size()) t[i] = a;
        else t[i] = (a + b) * 0.5f;
    }
    return t;
}

bool allEqual(const std::vector<float>& v) {
    for (size_t i = 1; i < v.size(); ++i)
        if (v[i] != v[0]) return false;
    return true;
}

constexpr float kScaleError = 0.0005f;
constexpr float kTanError = 0.001f;
constexpr float kOneMinusEpsilon = 0.99999994f;

// Chooses the best span (max quantisation index) for a channel, mirroring
// AnimationConverter.EvalSpan.
int evalSpan(int maxSpan, int maxIterations, float base, float stride, const std::vector<float>& values,
             const std::vector<float>& tans, int tanScale) {
    float bestError = 3.4e38f;
    int bestSpan = maxSpan;
    for (int iter = 0; iter < maxIterations && maxSpan > 1; ++iter, --maxSpan) {
        float step = stride / float(maxSpan);
        float worst = -3.4e38f;
        bool ok = true;
        for (size_t i = 0; i < values.size() && ok; ++i) {
            // quantisation error of the stored value
            float q = (values[i] - base) / step + 0.5f;
            float err = std::fabs(values[i] - (base + float(int(q)) * step));
            if (err > kScaleError) {
                ok = false;
                break;
            }
            worst = std::max(worst, err);
            // tangent quantisation error
            float tv = tans[i] * float(tanScale);
            tv += tv < 0 ? -0.5f : 0.5f;
            if (std::fabs(float(int(tv)) / float(tanScale) - tans[i]) > kTanError) {
                ok = false;
                break;
            }
        }
        if (ok && worst < bestError) {
            bestError = worst;
            bestSpan = maxSpan;
        }
    }
    return bestSpan;
}

// Writes one keyframe block; returns the encoded bytes.
Bytes encodeBlock(const CurveData& ch, int frames, int firstFrame) {
    Bytes out;
    int keyCount = frames;
    int keyFrameRange = frames > 1 ? frames - 1 : 0;
    float frameScale = keyFrameRange == 0 ? 0.f : kOneMinusEpsilon / float(keyFrameRange);

    std::vector<float> tans = slopes(ch.frames);

    if (ch.format == AF_L4) {
        out.resize(size_t(frames) * 4);
        for (int i = 0; i < frames; ++i) wrf(out, size_t(i) * 4, ch.frames[size_t(i)]);
        return out;
    }
    if (ch.format == AF_I12) {
        out.resize(8 + size_t(keyCount) * 12);
        wr16(out, 0, uint16_t(keyCount));
        wr16(out, 2, 0);
        wrf(out, 4, frameScale);
        for (int i = 0; i < keyCount; ++i) {
            size_t o = 8 + size_t(i) * 12;
            wrf(out, o + 0, float(i));
            wrf(out, o + 4, ch.frames[size_t(i)]);
            wrf(out, o + 8, tans[size_t(i)]);
        }
        return out;
    }

    float mn = 3.4e38f, mx = -3.4e38f;
    for (float v : ch.frames) {
        mn = std::min(mn, v);
        mx = std::max(mx, v);
    }
    float stride = mx - mn;

    if (ch.format == AF_L1) {
        int span = evalSpan(255, 32, mn, stride, ch.frames, tans, 256);
        float step = stride / float(span);
        if (step == 0.f) step = 1.f;
        out.resize(alignUp(size_t(8 + frames), 4), 0);
        wrf(out, 0, step);
        wrf(out, 4, mn);
        for (int i = 0; i < frames; ++i) {
            float v = (ch.frames[size_t(i)] - mn) / step + 0.5f;
            out[8 + size_t(i)] = uint8_t(std::min(255.f, std::max(0.f, v)));
        }
        return out;
    }
    if (ch.format == AF_I4) {
        int span = evalSpan(4095, 32, mn, stride, ch.frames, tans, 32);
        float step = stride / float(span);
        if (step == 0.f) step = 1.f;
        out.resize(16 + size_t(keyCount) * 4);
        wr16(out, 0, uint16_t(keyCount));
        wr16(out, 2, 0);
        wrf(out, 4, frameScale);
        wrf(out, 8, step);
        wrf(out, 12, mn);
        for (int i = 0; i < keyCount; ++i) {
            float v = (ch.frames[size_t(i)] - mn) / step;
            v += v < 0 ? -0.5f : 0.5f;
            int stepVal = int(v) & 0xFFF;
            float tan = tans[size_t(i)] * 32.f;
            tan += tan < 0 ? -0.5f : 0.5f;
            int tanVal = std::max(-2048, std::min(2047, int(tan))) & 0xFFF;
            uint32_t w = (uint32_t(i & 0xFF) << 24) | (uint32_t(stepVal) << 12) | uint32_t(tanVal);
            wr32(out, 16 + size_t(i) * 4, w);
        }
        return out;
    }
    // AF_I6
    {
        int span = evalSpan(65535, 32, mn, stride, ch.frames, tans, 256);
        float step = stride / float(span);
        if (step == 0.f) step = 1.f;
        out.resize(alignUp(size_t(16 + keyCount * 6), 4), 0);
        wr16(out, 0, uint16_t(keyCount));
        wr16(out, 2, 0);
        wrf(out, 4, frameScale);
        wrf(out, 8, step);
        wrf(out, 12, mn);
        for (int i = 0; i < keyCount; ++i) {
            float v = (ch.frames[size_t(i)] - mn) / step;
            v += v < 0 ? -0.5f : 0.5f;
            uint16_t stepVal = uint16_t(std::max(0.f, std::min(65535.f, v)));
            float tan = tans[size_t(i)] * 256.f;
            tan += tan < 0 ? -0.5f : 0.5f;
            int16_t tanVal = int16_t(std::max(-32768, std::min(32767, int(tan))));
            size_t o = 16 + size_t(i) * 6;
            wr16(out, o + 0, uint16_t(i << 5));
            wr16(out, o + 2, stepVal);
            wr16(out, o + 4, uint16_t(tanVal));
        }
        return out;
    }
}

// Groups a bone's curves into scale (0), rotation (1), translation (2).
struct BoneGroups {
    CurveData ch[3][3];  // [group][axis]
};

}  // namespace

Bytes writeChr0(const Model& model, const Animation& anim, const Chr0Options& optIn) {
    Chr0Options opt = optIn;
    if (opt.name.empty()) opt.name = anim.name.empty() ? "anim" : anim.name;

    int frames = opt.frameCount > 0 ? opt.frameCount : int(std::lround(anim.frameCount));
    if (frames <= 0) frames = 1;
    if (frames > 65535) frames = 65535;
    float start = anim.startFrame;

    // ---- gather channels per bone ----
    std::vector<BoneGroups> bones(model.bones.size());
    std::vector<bool> touched(model.bones.size(), false);

    for (const BoneTrack& bt : anim.bones) {
        if (bt.bone < 0 || bt.bone >= int(model.bones.size())) continue;
        BoneGroups& g = bones[size_t(bt.bone)];
        touched[size_t(bt.bone)] = true;
        for (const Curve& c : bt.curves) {
            int group = -1, axis = -1;
            switch (c.channel) {
                case CH_SCAX: group = 0; axis = 0; break;
                case CH_SCAY: group = 0; axis = 1; break;
                case CH_SCAZ: group = 0; axis = 2; break;
                case CH_ROTX: group = 1; axis = 0; break;
                case CH_ROTY: group = 1; axis = 1; break;
                case CH_ROTZ: group = 1; axis = 2; break;
                case CH_TRAX: group = 2; axis = 0; break;
                case CH_TRAY: group = 2; axis = 1; break;
                case CH_TRAZ: group = 2; axis = 2; break;
                default: continue;  // quaternion channels are converted to euler below
            }
            CurveData& ch = g.ch[group][axis];
            ch.exists = true;
            ch.frames = sampleCurve(c, frames, start);
            ch.fixed = allEqual(ch.frames);
            ch.fixedValue = ch.frames.empty() ? 0.f : ch.frames[0];
        }
        // Quaternion channels: rebuild euler XYZ from the four curves.
        int qi[4] = {-1, -1, -1, -1};
        for (size_t ci = 0; ci < bt.curves.size(); ++ci) {
            int ch = bt.curves[ci].channel;
            if (ch == CH_QUATX) qi[0] = int(ci);
            else if (ch == CH_QUATY) qi[1] = int(ci);
            else if (ch == CH_QUATZ) qi[2] = int(ci);
            else if (ch == CH_QUATW) qi[3] = int(ci);
        }
        if (qi[0] >= 0 || qi[1] >= 0 || qi[2] >= 0 || qi[3] >= 0) {
            std::vector<float> q[4];
            for (int k = 0; k < 4; ++k)
                if (qi[k] >= 0) q[k] = sampleCurve(bt.curves[size_t(qi[k])], frames, start);
            for (int grp = 0; grp < 3; ++grp) {
                CurveData& ch = g.ch[1][grp];
                ch.exists = true;
                ch.frames.assign(size_t(frames), 0.f);
                for (int f = 0; f < frames; ++f) {
                    float x = qi[0] >= 0 ? q[0][size_t(f)] : 0.f;
                    float y = qi[1] >= 0 ? q[1][size_t(f)] : 0.f;
                    float z = qi[2] >= 0 ? q[2][size_t(f)] : 0.f;
                    float w = qi[3] >= 0 ? q[3][size_t(f)] : 1.f;
                    Mat4 m = Mat4::fromQuat(x, y, z, w);
                    // euler XYZ from the rotation matrix (R = Rz*Ry*Rx)
                    float sy = -m.at(2, 0);
                    sy = std::max(-1.f, std::min(1.f, sy));
                    float rx = std::atan2(m.at(2, 1), m.at(2, 2));
                    float ry = std::asin(sy);
                    float rz = std::atan2(m.at(1, 0), m.at(0, 0));
                    ch.frames[size_t(f)] = grp == 0 ? rx : grp == 1 ? ry : rz;
                }
                ch.fixed = allEqual(ch.frames);
                ch.fixedValue = ch.frames.empty() ? 0.f : ch.frames[0];
            }
        }
    }

    // ---- choose formats and sizes ----
    std::vector<int> boneList;
    for (size_t i = 0; i < touched.size(); ++i)
        if (touched[i]) boneList.push_back(int(i));
    if (boneList.empty()) {
        // no bone tracks: keep one entry so the resource is valid
        for (size_t i = 0; i < model.bones.size(); ++i) boneList.push_back(int(i));
        if (boneList.empty()) boneList.push_back(0);
    }

    struct EntryBuild {
        std::string name;
        uint32_t code = 0x3FE07F;
        std::vector<int32_t> slots = std::vector<int32_t>(kEntrySlots, 0);
        std::vector<int> slotFmt = std::vector<int>(kEntrySlots, AF_None);
        std::vector<size_t> slotSize = std::vector<size_t>(kEntrySlots, 0);
        Bytes data;  // concatenated blocks
    };
    std::vector<EntryBuild> entries;

    for (int bi : boneList) {
        EntryBuild eb;
        eb.name = bi < int(model.bones.size()) ? model.bones[size_t(bi)].name : "bone";
        BoneGroups& g = bones[size_t(std::min<size_t>(size_t(bi), bones.size() - 1))];

        uint32_t code = 0x3FE07F;  // AnimationCode.Default
        auto setBit = [&code](int b, bool v) {
            if (v) code |= (1u << b);
            else code &= ~(1u << b);
        };
        setBit(0, true);

        std::vector<int32_t> slots(kEntrySlots, 0);
        Bytes data;

        bool anyScale = false, anyRot = false, anyTrans = false;
        for (int grp = 0; grp < 3; ++grp)
            for (int ax = 0; ax < 3; ++ax) {
                CurveData& ch = g.ch[grp][ax];
                if (!ch.exists) continue;
                if (grp == 0) anyScale = true;
                if (grp == 1) anyRot = true;
                if (grp == 2) anyTrans = true;
            }

        // isotropic test for scale
        bool isotropic = true;
        for (int ax = 0; ax < 3; ++ax) {
            const CurveData& c = g.ch[0][ax];
            if (!c.exists) {
                isotropic = false;
                break;
            }
            if (c.frames != g.ch[0][0].frames) {
                isotropic = false;
                break;
            }
        }
        if (!anyScale) isotropic = true;

        // format per group
        int fmt[3] = {AF_I12, AF_I12, AF_I12};
        for (int grp = 0; grp < 3; ++grp) {
            bool any = false, allFixed = true;
            for (int ax = 0; ax < 3; ++ax) {
                const CurveData& c = g.ch[grp][ax];
                if (!c.exists) continue;
                any = true;
                if (!c.fixed) allFixed = false;
            }
            if (!any || allFixed) {
                fmt[grp] = AF_None;
                continue;
            }
            float frameSpan = float(frames) / float(frames);
            // Quantisation feasibility: only small integer formats if the data
            // is monotonic enough to survive the span search.
            bool scale = true;
            for (int ax = 0; ax < 3; ++ax) {
                const CurveData& c = g.ch[grp][ax];
                if (!c.exists || c.fixed) continue;
                float mn = 3.4e38f, mx = -3.4e38f;
                for (float v : c.frames) {
                    mn = std::min(mn, v);
                    mx = std::max(mx, v);
                }
                float stride = mx - mn;
                std::vector<float> t = slopes(c.frames);
                int span = evalSpan(4095, 8, mn, stride, c.frames, t, 32);
                if (span <= 1) scale = false;
            }
            if (scale && frames <= 256) fmt[grp] = AF_I4;
            else if (scale && frames <= 2048) fmt[grp] = AF_I6;
            else fmt[grp] = AF_I12;
            (void)frameSpan;
        }

        // write blocks in SRT order
        for (int grp = 0; grp < 3; ++grp) {
            bool any = false;
            for (int ax = 0; ax < 3; ++ax)
                if (g.ch[grp][ax].exists) any = true;
            if (!any) {
                // group absent: mark fixed so the loader leaves the bind pose
                for (int ax = 0; ax < 3; ++ax) setBit(13 + grp * 3 + ax, true);
                setBit(22 + grp, false);
                continue;
            }
            setBit(22 + grp, true);
            if (grp == 0) setBit(4, isotropic);
            if (grp == 1) setBit(5, false);
            if (grp == 2) setBit(6, false);

            // format bits
            int f = fmt[grp];
            if (grp == 0) {
                setBit(25, (f & 1) != 0);
                setBit(26, (f & 2) != 0);
            } else if (grp == 1) {
                setBit(27, (f & 1) != 0);
                setBit(28, (f & 2) != 0);
                setBit(29, (f & 4) != 0);
            } else {
                setBit(30, (f & 1) != 0);
                setBit(31, (f & 2) != 0);
            }

            int axes = (grp == 0 && isotropic) ? 1 : 3;
            for (int ax = 0; ax < axes; ++ax) {
                CurveData& ch = g.ch[grp][ax];
                if (!ch.exists) {
                    setBit(13 + grp * 3 + ax, true);
                    continue;
                }
                if (ch.fixed) {
                    setBit(13 + grp * 3 + ax, true);
                    float v;
                    std::memcpy(&v, &ch.fixedValue, 4);
                    uint32_t u;
                    std::memcpy(&u, &v, 4);
                    slots[size_t(grp * 3 + ax)] = int32_t(u);
                    continue;
                }
                setBit(13 + grp * 3 + ax, false);
                ch.format = f == AF_None ? AF_I12 : f;
                Bytes blk = encodeBlock(ch, frames, 0);
                int slot = grp * 3 + ax;
                eb.slotFmt[size_t(slot)] = ch.format;
                eb.slotSize[size_t(slot)] = blk.size();
                data.insert(data.end(), blk.begin(), blk.end());
            }
            if (grp == 0 && isotropic) {
                // Y/Z inherit X
                setBit(14, true);
                setBit(15, true);
            }
        }

        // Ignore flags
        if (!anyRot && !anyTrans) {
            setBit(2, true);
            setBit(1, !anyScale);
        } else {
            setBit(2, false);
            setBit(1, false);
        }
        setBit(3, !anyScale);

        eb.code = code;
        eb.slots = slots;
        eb.data = data;
        entries.push_back(eb);
    }

    // ---- lay out the resource ----
    size_t groupLen = 0x10 + (entries.size() + 2) * 0x10;  // ResourceGroup + root ptr + sentinel + entries
    size_t entryLen = entries.size() * (kEntryBase + kEntrySlots * 4);
    size_t dataLen = 0;
    for (const EntryBuild& e : entries) dataLen += e.data.size();

    std::vector<std::string> strings;
    auto addStr = [&strings](const std::string& s) {
        if (s.empty()) return;
        if (std::find(strings.begin(), strings.end(), s) == strings.end()) strings.push_back(s);
    };
    addStr(opt.name);
    for (const EntryBuild& e : entries) addStr(e.name);
    std::sort(strings.begin(), strings.end());
    size_t strLen = 0;
    for (const std::string& s : strings) strLen += alignUp(s.size() + 1, 4);

    size_t total = kChr0Header + groupLen + entryLen + dataLen;
    size_t strOffset = alignUp(total, 4);
    total = strOffset + strLen;

    Bytes out(total, 0);
    std::memcpy(&out[0], "CHR0", 4);
    wr32(out, 4, uint32_t(total));
    wr32(out, 8, 4);  // version 4
    wr32(out, 12, 0); // bresOffset
    wr32(out, 0x10, kChr0Header);
    wr32(out, 0x14, 0);  // stringOffset (patched)
    wr32(out, 0x18, 0);  // origPathOffset
    wr16(out, 0x1C, uint16_t(frames));
    wr16(out, 0x1E, uint16_t(entries.size()));
    wr32(out, 0x20, opt.loop ? 1 : 0);
    wr32(out, 0x24, 0);  // scalingRule

    // string table
    std::map<std::string, size_t> strPos;
    {
        size_t o = strOffset;
        for (const std::string& s : strings) {
            strPos[s] = o;  // the BRESString's length word (ResourceEntry.stringOffset points at it)
            wr32(out, o, uint32_t(s.size()));
            std::memcpy(&out[o + 4], s.data(), s.size());
            o += alignUp(s.size() + 1, 4);
        }
    }
    auto strAt = [&strPos](const std::string& s) -> size_t {
        auto it = strPos.find(s);
        return it == strPos.end() ? 0 : it->second;
    };
    wr32(out, 0x14, uint32_t(strAt(opt.name)));  // absolute offset of the BRESString

    // group header
    size_t group = kChr0Header;
    wr32(out, group, uint32_t(groupLen));
    wr32(out, group + 4, uint32_t(entries.size()));
    wr16(out, group + 8, entries.empty() ? 0 : 1);
    wr16(out, group + 10, uint16_t(entries.size()));
    size_t entTable = group + 0x08;  // the sentinel is ResourceGroup._first, at group + 0x08
    wr16(out, entTable, 0xFFFF);
    wr16(out, entTable + 4, entries.empty() ? 0 : 1);
    for (size_t i = 0; i < entries.size(); ++i) {
        size_t e = entTable + (i + 1) * 0x10;
        wr16(out, e, 0xFFFF);
        wr16(out, e + 2, uint16_t(i + 1));
        wr32(out, e + 8, uint32_t(strAt(entries[i].name)));
        wr32(out, e + 12, uint32_t(kChr0Header + groupLen + i * (kEntryBase + kEntrySlots * 4) - group));
    }

    // entries + data
    size_t entryStart = kChr0Header + groupLen;
    size_t dataStart = entryStart + entryLen;
    size_t cursor = dataStart;
    for (size_t i = 0; i < entries.size(); ++i) {
        const EntryBuild& e = entries[i];
        size_t at = entryStart + i * (kEntryBase + kEntrySlots * 4);
        size_t blockAt = cursor;
        wr32(out, at + 0, uint32_t(strAt(e.name)));  // absolute offset of the BRESString
        wr32(out, at + 4, e.code);
        for (int s = 0; s < kEntrySlots; ++s) {
            bool isFixed = ((e.code >> (13 + s)) & 1) != 0;
            uint32_t v;
            if (isFixed) {
                v = uint32_t(e.slots[size_t(s)]);
            } else {
                v = uint32_t(cursor - at);
                cursor += e.slotSize[size_t(s)];
            }
            wr32(out, at + 8 + size_t(s) * 4, v);
        }
        if (!e.data.empty()) std::memcpy(&out[blockAt], e.data.data(), e.data.size());
    }

    return out;
}

Bytes writeChr0Brres(const Model& model, const Chr0Options& opt) {
    std::vector<BresGroup> groups;
    BresGroup chrs;
    chrs.name = "CHR0";
    for (const Animation& a : model.anims) {
        Chr0Options o = opt;
        if (o.name.empty()) o.name = a.name;
        Bytes b = writeChr0(model, a, o);
        chrs.entries.push_back({o.name.empty() ? a.name : o.name, b});
    }
    if (!chrs.entries.empty()) groups.push_back(chrs);
    return writeBrres(groups, 0x0100);
}

}  // namespace fv
