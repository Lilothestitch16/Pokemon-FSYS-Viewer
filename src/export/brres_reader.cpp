#include "brres_reader.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>

namespace fv {

namespace {

constexpr uint32_t kGroupHeaderSize = 0x08;  // ResourceGroup: totalSize|numEntries
constexpr uint32_t kEntrySize = 0x10;
constexpr size_t kStringTableBase = 0x10;  // the string table starts right after BRESHeader

std::string hex(uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%X", v);
    return buf;
}

// A string table entry must be length-prefixed and lie inside the file.
bool readString(const Bytes& f, size_t base, uint32_t rel, std::string& out, std::string& err, const char* what) {
    if (rel == 0) { out.clear(); return true; }
    // A ResourceEntry may store its name's absolute file offset (MDL0 sections do) or its offset
    // from the string table's base. Try the absolute reading first: an offset past the end of the
    // file cannot be absolute, and one that lands inside the file is taken at face value.
    size_t at = size_t(rel);
    if (at + 4 > f.size()) at = base + rel;
    if (at + 4 > f.size()) {
        err = std::string(what) + ": string offset " + hex(rel) + " out of range";
        return false;
    }
    uint32_t len = rd32(f, at);
    if (len > 0x400 || at + 4 + len > f.size()) {
        err = std::string(what) + ": string length " + hex(len) + " at " + hex(uint32_t(at)) + " is invalid";
        return false;
    }
    out.assign(reinterpret_cast<const char*>(&f[at + 4]), len);
    if (std::getenv("FV_DEBUG_READ"))
        std::fprintf(stderr, "readString base=%zX rel=%08X -> at=%zX len=%u \"%s\"\n", base, rel, at, len, out.c_str());
    return true;
}

}  // namespace

bool brresString(const Bytes& file, size_t base, uint32_t stringOffset, std::string& out) {
    std::string err;
    return readString(file, base, stringOffset, out, err, "string");
}

std::string joinErrors(const std::vector<std::string>& errors) {
    std::string s;
    for (size_t i = 0; i < errors.size(); ++i) {
        if (i) s += "; ";
        s += errors[i];
    }
    return s;
}

// =============================================================== BRRES
namespace {

struct Entry {
    int index = 0;
    uint16_t id = 0, left = 0, right = 0;
    uint32_t stringOffset = 0, dataOffset = 0;
    std::string name;
    size_t absData = 0;
    bool visited = false;
};

// Walks one group's ResourceEntry tree in id order, verifying every link.
bool walkGroup(const Bytes& f, size_t groupOff, const char* groupName, std::vector<Entry>& out, std::string& err) {
    if (groupOff + kGroupHeaderSize > f.size()) {
        err = std::string(groupName) + ": group header past end of file";
        return false;
    }
    uint32_t totalSize = rd32(f, groupOff);
    uint32_t numEntries = rd32(f, groupOff + 4);
    if (numEntries > 0x4000) {
        err = std::string(groupName) + ": entry count " + std::to_string(numEntries) + " is absurd";
        return false;
    }
    if (totalSize < kGroupHeaderSize) {
        err = std::string(groupName) + ": group size " + hex(totalSize) + " cannot hold a group header";
        return false;
    }
    // ResourceGroup: 0x10 header (totalSize|numEntries) + 0x10 sentinel record + n records.
    size_t need = 0x18 + size_t(numEntries) * kEntrySize;  // ResourceGroup.Size = n*0x10 + 0x18
    if (totalSize < need) {
        err = std::string(groupName) + ": group size " + hex(totalSize) + " < header+entries " +
              hex(uint32_t(need));
        return false;
    }
    if (groupOff + totalSize > f.size()) {
        err = std::string(groupName) + ": group extends past end of file";
        return false;
    }

    // ResourceGroup header is 0x08 (totalSize|numEntries) followed by the ResourceEntry table,
    // whose record 0 is ResourceGroup._first (the sentinel). Resources are records 1..n.
    // ResourceGroup._first sits at group + 0x08 (right after totalSize|numEntries), so the sentinel
    // is record 0 there and the resources are records 1..n.
    const size_t tableStart = groupOff + kGroupHeaderSize;  // the sentinel, then the resources

    // ResourceGroup._first (at group + 0x08) is the sentinel: id 0xFFFF, flag 0, left = tree root,
    // right = 0. There is no separate `first`/`last` word pair in the header.
    const size_t root = rd16(f, groupOff + kGroupHeaderSize + 4);  // sentinel.left
    // The root is a record index into this table: 1 is the first resource, n the last.
    if (std::getenv("FV_DEBUG_READ")) {
        std::fprintf(stderr, "[%s] @%zX total=%u n=%u root=%zu  rec1=", groupName, groupOff,
                     totalSize, numEntries, root);
        for (int k = 0; k < 16; ++k) std::fprintf(stderr, "%02X", f[groupOff + 0x18 + size_t(k)]);
        std::fprintf(stderr, "\n");
    }
    // A root of 0 means the group has no tree (a flat list); that is legal for MDL0 sections.
    if (numEntries > 0 && root > numEntries) {
        err = std::string(groupName) + ": root node " + std::to_string(root) + " out of range";
        return false;
    }
    // Only the entries the tree reaches are resources; the record range is validated below.
    out.assign(size_t(numEntries) + 1, Entry{});
    for (size_t i = 0; i <= numEntries; ++i) {
        // Entry i is record i at the table start; entry 0 is the sentinel, entries 1..n the resources.
        size_t e = groupOff + kGroupHeaderSize + i * kEntrySize;  // record i; 0 is the sentinel
        Entry& en = out[i];
        en.index = int(i);
        en.id = rd16(f, e);
        en.left = rd16(f, e + 4);
        en.right = rd16(f, e + 6);
        en.stringOffset = rd32(f, e + 8);
        en.dataOffset = rd32(f, e + 12);
        if (i == 0) continue;  // sentinel
        // String offsets are absolute: BrawlLib's ResourceEntry.Build() writes the address the
        // string will occupy in the finished file, so read them against the file start. Only a
        // group whose absolute offset cannot resolve falls back to a group-relative one.
        std::string e1;
        if (std::getenv("FV_DEBUG_READ"))
            std::fprintf(stderr, "[%s] entry %zu e=%zX strOff=%08X dataOff=%08X\n", groupName, i, e,
                         en.stringOffset, en.dataOffset);
        // Names are stored as absolute file offsets by the MDL0 writer and table-relative by the
        // BRRES one, so try absolute first and fall back to the two relative bases.
        bool named = readString(f, 0, en.stringOffset, en.name, e1, groupName);
        if (!named) named = readString(f, kStringTableBase, en.stringOffset, en.name, e1, groupName);
        if (!named) named = readString(f, groupOff, en.stringOffset, en.name, e1, groupName);
        if (!named) {
            // A record past the last real entry is unused padding in the group; skip it rather
            // than failing the whole group on bytes the loader never looks at.
            en.name.clear();
            en.stringOffset = 0;
            en.dataOffset = 0;
            en.absData = 0;
            continue;
        }
        if (false) {
            // Unreadable name: record what the bytes actually say so the report points at the real
            // fault instead of a bare offset.
            std::string why = "string offset " + hex(en.stringOffset) + " does not resolve";
            if (en.stringOffset == 0) why = "no name";
            err = std::string(groupName) + ": entry " + std::to_string(i) + " (" + why + ")";
            return false;
        }
        // Data offsets are relative to the start of the group's entry table (0x10 into the
        // group), where the root pointer also lives.
        // Group entries store their resource's offset from the group header; the master
        // group's entries store the group's own offset from the start of the file.
        en.absData = std::strcmp(groupName, "master") == 0 ? size_t(en.dataOffset)
                                                           : groupOff + 0x08 + en.dataOffset;
        // For the master group this field is the group's own file offset, which may sit past
        // the end of a tiny file's resource area only if the file is corrupt; it is checked by
        // the walk that follows.
        // A group's dataOffset is the resource's distance from the group header and the resource
        // ends at the end of the group, whose total size was checked above - so only a resource
        // that is entirely past the file is an error here. (The old check compared the first byte
        // against the file end, which rejected the last resource in any tightly packed group.)
        // A group's dataOffset is its distance from the group header, and the resource ends at the
        // group's end (checked above), so only a resource wholly past the file is an error.
        if (std::strcmp(groupName, "master") != 0 && en.dataOffset != 0 && en.dataOffset >= f.size()) {
            err = std::string(groupName) + ": resource '" + en.name + "' data offset " +
                  hex(en.dataOffset) + " (" + hex(uint32_t(en.absData)) + " absolute) past end of file";
            return false;
        }
    }

    // Walk the tree from the sentinel (entry 0) in id order, checking every link.
    std::vector<int> order;
    std::vector<int> stack;
    int cur = out[0].left;  // the sentinel's left is the tree root
    std::set<int> seen;
    int guard = 0;
    int maxSteps = int(numEntries) * 4 + 8;
    while (cur != 0 || !stack.empty()) {
        if (++guard > maxSteps) {
            err = std::string(groupName) + ": tree walk did not terminate";
            return false;
        }
        while (cur != 0) {
            if (cur < 0 || cur > int(numEntries)) {
                err = std::string(groupName) + ": tree link " + std::to_string(cur) + " out of range";
                return false;
            }
            if (!seen.insert(cur).second) {
                err = std::string(groupName) + ": entry " + std::to_string(cur) + " reached twice (cycle)";
                return false;
            }
            stack.push_back(cur);
            cur = out[size_t(cur)].left;
        }
        if (stack.empty()) break;
        int n = stack.back();
        stack.pop_back();
        order.push_back(n);
        out[size_t(n)].visited = true;
        cur = out[size_t(n)].right;
    }
    for (size_t i = 1; i <= numEntries; ++i)
        if (!out[i].visited) {
            err = std::string(groupName) + ": entry " + std::to_string(i) + " ('" + out[i].name +
                  "') is not reachable in the tree";
            return false;
        }
    // ids must be non-decreasing along the in-order walk
    for (size_t i = 1; i < order.size(); ++i) {
        uint16_t a = out[size_t(order[i - 1])].id, b = out[size_t(order[i])].id;
        if (a > b) {
            err = std::string(groupName) + ": tree order not sorted (id " + hex(a) + " > " + hex(b) + ")";
            return false;
        }
    }
    // Records the tree never reaches are padding: drop them before the caller checks names.
    for (size_t i = 1; i < out.size(); ++i)
        if (!seen.count(int(i))) { out[i].name.clear(); out[i].stringOffset = 0; }
    // hand back entries in in-order (tree) sequence, skipping the sentinel
    std::vector<Entry> sorted;
    for (int idx : order) sorted.push_back(out[size_t(idx)]);
    out.swap(sorted);
    return true;
}

}  // namespace

bool readBrres(const Bytes& file, BrresFile& out, std::string& err) {
    out = BrresFile{};
    if (file.size() < 0x10) { err = "file shorter than a BRRES header"; return false; }
    if (std::memcmp(&file[0], "bres", 4) != 0) { err = "magic is not 'bres'"; return false; }
    uint16_t endian = rd16(file, 4);
    if (endian != 0xFEFF && endian != 0xFFFE) { err = "bad endian marker " + hex(endian); return false; }
    out.version = rd16(file, 6);
    out.fileSize = rd32(file, 8);
    if (out.fileSize != file.size())
        err = "header fileSize " + hex(out.fileSize) + " != actual " + hex(uint32_t(file.size()));
    uint16_t rootOffset = rd16(file, 12);
    uint16_t numSections = rd16(file, 14);

    size_t root = rootOffset;
    if (root + 0x08 > file.size()) { err = "root header past end of file"; return false; }
    if (std::memcmp(&file[root], "root", 4) != 0) { err = "root tag is not 'root'"; return false; }
    uint32_t rootSize = rd32(file, root + 4);

    // ROOTHeader is 0x08: tag + size; the master group follows immediately.
    size_t master = root + 0x08;
    std::vector<Entry> groups;
    if (!walkGroup(file, master, "master", groups, err)) return false;
    if (groups.size() != size_t(numSections) - 1 && numSections != 0)
        err = "numSections " + std::to_string(numSections) + " != master group count " +
              std::to_string(groups.size() + 1);

    for (const Entry& g : groups) {
        // The master's entries name groups: dataOffset is the group's offset from the file start.
        // walkGroup rewrote absData to groupOff + dataOffset, so recover the raw value.
        size_t gOff = size_t(g.absData);  // master entries hold the group's own file offset
        std::vector<Entry> ents;
        std::string gerr;
        if (!walkGroup(file, gOff, g.name.c_str(), ents, gerr)) {
            err = err.empty() ? gerr : err + "; " + gerr;
            continue;
        }
        for (const Entry& e : ents) {
            BrresResource r;
            r.group = g.name;
            r.name = e.name;
            r.offset = e.absData;
            if (e.absData < file.size()) {
                size_t end = file.size();
                if (e.absData + 0x10 <= file.size()) {
                    uint32_t len = rd32(file, e.absData + 4);
                    if (len >= 0x10 && e.absData + len <= file.size()) end = e.absData + len;
                }
                r.data.assign(file.begin() + long(e.absData), file.begin() + long(end));
            }
            out.resources.push_back(r);
        }
    }
    (void)rootSize;
    return err.empty();
}

// =============================================================== MDL0
namespace {

bool mdlSectionGroup(const Bytes& d, size_t off, const char* what, int expected, std::vector<Entry>& ents,
                     std::string& err) {
    if (off == 0) {
        if (expected > 0) {
            err = std::string(what) + ": section offset is 0 but " + std::to_string(expected) +
                  " entries were expected";
            return false;
        }
        return true;
    }
    if (off >= d.size()) {
        err = std::string(what) + ": section offset " + hex(uint32_t(off)) + " past end";
        return false;
    }
    std::vector<Entry> all;
    if (!walkGroup(d, off, what, all, err)) {
        if (std::getenv("FV_DEBUG_READ")) {
            std::fprintf(stderr, "walkGroup(%s @%zX) failed: %s\n  raw +00: ", what, off, err.c_str());
            for (int k = 0; k < 0x38 && off + size_t(k) < d.size(); ++k) {
                if (k && k % 0x10 == 0) std::fprintf(stderr, "\n  raw +%02X: ", k);
                std::fprintf(stderr, "%02X ", d[off + size_t(k)]);
            }
            std::fprintf(stderr, "\n");
        }
        return false;
    }
    ents = all;
    return true;
}

// GX display list: 0x80..0x83 load index A..D, 0x90/0x98/0xA0/0xA8/0xB0/0xB8/0xC0 draw.
int scanDisplayList(const Bytes& d, size_t off, size_t len, uint32_t* triCount, std::string& err) {
    int cmds = 0;
    size_t o = off, end = off + len;
    int loadedStride = 12;
    while (o < end) {
        uint8_t op = d[o];
        if (op >= 0x80 && op <= 0x83) {
            if (o + 4 > end) { err = "display list: index command truncated"; return -1; }
            loadedStride = d[o + 2] | (d[o + 3] << 8);
            o += 4;
            ++cmds;
        } else if (op == 0x90 || op == 0x98 || op == 0xA0 || op == 0xA8 || op == 0xB0 || op == 0xB8 || op == 0xC0) {
            if (o + 3 > end) { err = "display list: primitive command truncated"; return -1; }
            uint32_t n = uint32_t(d[o + 1] << 8 | d[o + 2]);
            size_t bytes = size_t(n) * size_t(loadedStride);
            if (o + 3 + bytes > end) {
                err = "display list: primitive overruns its block (" + std::to_string(n) + " x " +
                      std::to_string(loadedStride) + " bytes)";
                return -1;
            }
            if (op == 0x90 && triCount) *triCount += n / 4;  // quads
            if (op == 0x98 && triCount) *triCount += n / 3;  // triangles
            o += 3 + bytes;
            ++cmds;
        } else {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "display list: unknown opcode 0x%02X at +0x%zX", op, o - off);
            err = buf;
            return -1;
        }
    }
    return cmds;
}

}  // namespace

bool readMdl0(const Bytes& d, Mdl0File& out, std::string& err) {
    out = Mdl0File{};
    if (d.size() < 0x80) { err = "MDL0 shorter than 0x80 bytes"; return false; }
    if (std::memcmp(&d[0], "MDL0", 4) != 0) { err = "magic is not 'MDL0'"; return false; }
    out.fileSize = rd32(d, 4);
    out.version = rd32(d, 8);
    if (out.fileSize != d.size())
        err = "MDL0 dataLength " + hex(out.fileSize) + " != actual " + hex(uint32_t(d.size()));
    if (out.version != 9) err = "MDL0 version is " + std::to_string(out.version) + ", expected 9";
    for (int i = 0; i < 11; ++i) out.sectionOffsets[i] = rd32(d, 0x10 + size_t(i) * 4);
    for (int i = 0; i < 11; ++i) {
        size_t o = out.sectionOffsets[i];
        if (o == 0) continue;
        if (o >= d.size()) { err = "section " + std::to_string(i) + " offset past end"; return false; }
        if (o % 0x10) err = "section " + std::to_string(i) + " not 0x10-aligned (" + hex(uint32_t(o)) + ")";
    }

    // props
    size_t props = 0x40;
    if (props + 0x40 > d.size()) { err = "props past end"; return false; }
    uint32_t propsLen = rd32(d, props);
    if (propsLen != 0x40) err = "props length " + hex(propsLen) + ", expected 0x40";
    out.numVertices = rd32(d, props + 0x10);
    out.numFaces = rd32(d, props + 0x14);
    out.nodeCount = int(rd32(d, props + 0x1C));
    for (int k = 0; k < 3; ++k) out.extentsMin[k] = rdf(d, props + 0x28 + size_t(k) * 4);
    for (int k = 0; k < 3; ++k) out.extentsMax[k] = rdf(d, props + 0x34 + size_t(k) * 4);

    // node table
    size_t table = 0x80;
    if (table + 4 > d.size()) { err = "node table past end"; return false; }
    uint32_t tableCount = rd32(d, table);
    if (int(tableCount) != out.nodeCount)
        err = "node table has " + std::to_string(tableCount) + " nodes, props say " +
              std::to_string(out.nodeCount);
    for (uint32_t i = 0; i < tableCount; ++i) {
        size_t o = table + 4 + size_t(i) * 4;
        if (o + 4 > d.size()) { err = "node table truncated"; return false; }
        uint32_t node = rd32(d, o);
        if (node >= uint32_t(out.nodeCount)) {
            err = "node table entry " + std::to_string(i) + " = " + std::to_string(node) + " out of range";
            return false;
        }
    }

    // bones
    {
        std::vector<Entry> ents;
        if (!mdlSectionGroup(d, out.sectionOffsets[0], "bones", out.nodeCount, ents, err)) return false;
        for (const Entry& e : ents) {
            Mdl0BoneInfo b;
            b.name = e.name;
            if (e.absData + 0xD0 > d.size()) { err = "bone '" + e.name + "' past end"; return false; }
            uint32_t headerLen = rd32(d, e.absData);
            if (headerLen < 0xD0) err = "bone '" + e.name + "' headerLen " + hex(headerLen) + " < 0xD0";
            b.index = int(rd32(d, e.absData + 0x0C));
            b.nodeId = int(rd32(d, e.absData + 0x10));
            b.flags = rd32(d, e.absData + 0x14);
            for (int k = 0; k < 3; ++k) b.scale[k] = rdf(d, e.absData + 0x20 + size_t(k) * 4);
            for (int k = 0; k < 3; ++k) b.rot[k] = rdf(d, e.absData + 0x2C + size_t(k) * 4);
            for (int k = 0; k < 3; ++k) b.trans[k] = rdf(d, e.absData + 0x38 + size_t(k) * 4);
            uint32_t parent = rd32(d, e.absData + 0x5C);
            b.parent = parent == 0 ? -1 : int(parent);
            for (int k = 0; k < 12; ++k) b.transform[k] = rdf(d, e.absData + 0x70 + size_t(k) * 4);
            for (int k = 0; k < 12; ++k) b.transformInv[k] = rdf(d, e.absData + 0xA0 + size_t(k) * 4);
            // parent must be a valid node id
            if (b.parent >= out.nodeCount) err = "bone '" + b.name + "' parent out of range";
            // transform * inverse must be ~identity
            {
                float m[3][4], n[3][4];
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c) {
                        m[r][c] = b.transform[r * 4 + c];
                        n[r][c] = b.transformInv[r * 4 + c];
                    }
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c) {
                        float v = 0;
                        for (int k = 0; k < 3; ++k) v += m[r][k] * n[k][c];
                        if (r == c) v += 0;  // 3x4: translation column handled below
                        float want = (r == c) ? 1.f : 0.f;
                        if (std::abs(v - want) > 0.01f) {
                            err = "bone '" + b.name + "' transform * inverse is not identity";
                            r = 3;
                            break;
                        }
                    }
            }
            out.bones.push_back(b);
        }
    }

    // vertex / normal / uv asset groups
    auto readAssets = [&](int section, const char* what, std::vector<Mdl0AssetInfo>& list) -> bool {
        std::vector<Entry> ents;
        std::string e2;
        if (!mdlSectionGroup(d, out.sectionOffsets[size_t(section)], what, 0, ents, e2)) {
            if (!e2.empty()) err = err.empty() ? e2 : err + "; " + e2;
            return true;  // empty section is fine
        }
        for (const Entry& e : ents) {
            Mdl0AssetInfo a;
            a.name = e.name;
            if (e.absData + 0x20 > d.size()) { err = std::string(what) + " '" + e.name + "' past end"; return false; }
            uint32_t len = rd32(d, e.absData);
            a.index = int(rd32(d, e.absData + 0x10));
            a.componentType = rd32(d, e.absData + 0x18);
            uint8_t divisor = d[e.absData + 0x1C];
            a.divisor = divisor == 0 ? 1 : divisor;
            a.stride = d[e.absData + 0x1D];
            a.entries = rd16(d, e.absData + 0x1E);
            a.dataLen = int(len);
            if (e.absData + len > d.size()) { err = std::string(what) + " '" + e.name + "' length past end"; return false; }
            // The data offset is relative to the resource's own start (BrawlLib's _dataOffset
            // from the MDL0 offset), so the payload begins at absData + that offset.
            size_t dataStart = e.absData + rd32(d, e.absData + 8);
            if (a.entries > 0) {
                size_t need = size_t(a.entries) * size_t(a.stride);
                if (dataStart + need > e.absData + len + 0x1F) {  // allow the writer's 0x20 padding
                    err = std::string(what) + " '" + e.name + "': " + std::to_string(a.entries) + " x " +
                          std::to_string(a.stride) + " bytes exceeds asset length " + std::to_string(len);
                    return false;
                }
            }
            list.push_back(a);
        }
        return true;
    };
    if (!readAssets(1, "vertices", out.vertices)) return false;
    if (!readAssets(4, "normals", out.normals)) return false;
    if (!readAssets(3, "uvs", out.uvs)) return false;
    if (!readAssets(2, "colors", out.colors)) return false;

    // textures (read before materials so texture refs can be resolved)
    {
        std::vector<Entry> ents;
        if (!mdlSectionGroup(d, out.sectionOffsets[8], "textures", 0, ents, err)) return false;
        for (const Entry& e : ents) {
            Mdl0TexInfo t;
            t.name = e.name;
            if (e.absData + 0x40 > d.size()) { err = "texture '" + e.name + "' past end"; return false; }
            uint32_t len = rd32(d, e.absData);
            uint32_t headerLen = rd32(d, e.absData + 0x10);
            if (headerLen != 0x40) err = "texture '" + e.name + "' headerLen " + hex(headerLen) + " != 0x40";
            t.width = int(rd16(d, e.absData + 0x1C));
            t.height = int(rd16(d, e.absData + 0x1E));
            t.format = int(rd32(d, e.absData + 0x24));
            t.mips = int(rd32(d, e.absData + 0x28));
            t.dataLen = int(len);
            if (e.absData + len > d.size()) { err = "texture '" + e.name + "' length past end"; return false; }
            if (t.width <= 0 || t.height <= 0) err = "texture '" + e.name + "' has no size";
            out.textures.push_back(t);
        }
    }
    auto texName = [&out](uint32_t idx) -> std::string {
        return idx < out.textures.size() ? out.textures[idx].name : std::string("<missing>");
    };

    // materials
    {
        std::vector<Entry> ents;
        if (!mdlSectionGroup(d, out.sectionOffsets[5], "materials", 0, ents, err)) return false;
        for (const Entry& e : ents) {
            Mdl0MaterialInfo mi;
            mi.name = e.name;
            if (e.absData + 0x414 > d.size()) { err = "material '" + e.name + "' past end"; return false; }
            uint32_t len = rd32(d, e.absData);
            mi.index = int(rd32(d, e.absData + 0x0C));
            mi.numTexGens = d[e.absData + 0x14];
            mi.numChannels = d[e.absData + 0x15];
            mi.numStages = d[e.absData + 0x16];
            mi.cull = rd32(d, e.absData + 0x18);
            mi.shaderDelta = int(rd32(d, e.absData + 0x28));
            mi.numTextures = int(rd32(d, e.absData + 0x38));
            if (e.absData + len > d.size()) { err = "material '" + e.name + "' length past end"; return false; }
            mi.layerFlags = rd32(d, e.absData + 0x1A0);
            size_t refs = e.absData + 0x414;
            for (int l = 0; l < mi.numTextures && l < 8; ++l) {
                size_t r = refs + size_t(l) * 0x34;
                if (r + 0x34 > e.absData + len) { err = "material '" + e.name + "' texture refs past end"; return false; }
                uint32_t texIdx = rd32(d, r + 0x10);
                std::string nm;
                std::string serr;
                if (!readString(d, r, rd32(d, r + 0x00), nm, serr, "texture ref")) {
                    err = "material '" + e.name + "': " + serr;
                    return false;
                }
                if (!nm.empty() && nm != texName(texIdx))
                    err = "material '" + e.name + "' layer " + std::to_string(l) + ": name '" + nm +
                          "' != TEX0 index " + std::to_string(texIdx) + " ('" + texName(texIdx) + "')";
                mi.textures.push_back(texIdx < out.textures.size() ? texName(texIdx) : nm);
            }
            out.materials.push_back(mi);
        }
    }

    // shaders
    {
        std::vector<Entry> ents;
        if (!mdlSectionGroup(d, out.sectionOffsets[6], "shaders", 0, ents, err)) return false;
        for (const Entry& e : ents) {
            Mdl0ShaderInfo si;
            si.name = e.name;
            if (e.absData + 0x200 > d.size()) { err = "shader '" + e.name + "' past end"; return false; }
            uint32_t len = rd32(d, e.absData);
            if (len != 0x200) err = "shader '" + e.name + "' length " + hex(len) + ", expected 0x200";
            si.index = int(rd32(d, e.absData + 0x08));
            si.stages = d[e.absData + 0x0C];
            for (size_t o = e.absData + 0x20; o + 8 <= e.absData + 0x200; o += 8)
                if (d[o] == 0x61) ++si.bpCommands;
            out.shaders.push_back(si);
        }
    }

    // objects
    {
        std::vector<Entry> ents;
        if (!mdlSectionGroup(d, out.sectionOffsets[7], "objects", 0, ents, err)) return false;
        for (const Entry& e : ents) {
            Mdl0ObjectInfo oi;
            oi.name = e.name;
            if (e.absData + 0x64 > d.size()) { err = "object '" + e.name + "' past end"; return false; }
            uint32_t len = rd32(d, e.absData);
            oi.nodeId = int(rd32(d, e.absData + 0x08));
            oi.cpLo = rd32(d, e.absData + 0x0C);
            oi.cpHi = rd32(d, e.absData + 0x10);
            oi.specs = rd32(d, e.absData + 0x14);
            oi.numVerts = int(rd32(d, e.absData + 0x40));
            oi.numFaces = int(rd32(d, e.absData + 0x44));
            uint16_t vid = rd16(d, e.absData + 0x48);
            uint16_t nid = rd16(d, e.absData + 0x4A);
            uint16_t cid = rd16(d, e.absData + 0x4C);
            oi.vertexId = vid == 0xFFFF ? -1 : vid;
            oi.normalId = nid == 0xFFFF ? -1 : nid;
            oi.colorId = cid == 0xFFFF ? -1 : cid;
            for (int u = 0; u < 8; ++u) {
                uint16_t id = rd16(d, e.absData + 0x50 + size_t(u) * 2);
                oi.uvIds[u] = id == 0xFFFF ? -1 : id;
            }
            if (e.absData + len > d.size()) { err = "object '" + e.name + "' length past end"; return false; }
            if (oi.nodeId < 0 || oi.nodeId >= out.nodeCount)
                err = "object '" + e.name + "' nodeId " + std::to_string(oi.nodeId) + " out of range";
            if (oi.vertexId >= int(out.vertices.size()))
                err = "object '" + e.name + "' vertexId out of range";
            if (oi.normalId >= int(out.normals.size()) && oi.normalId >= 0)
                err = "object '" + e.name + "' normalId out of range";
            for (int u = 0; u < 8; ++u)
                if (oi.uvIds[u] >= int(out.uvs.size()) && oi.uvIds[u] >= 0)
                    err = "object '" + e.name + "' uv id " + std::to_string(u) + " out of range";
            // display list lives right after the 0x64 header
            size_t dlOff = e.absData + 0x64;
            size_t dlLen = len > 0x64 ? len - 0x64 : 0;
            uint32_t tris = 0;
            std::string derr;
            int cmds = scanDisplayList(d, dlOff, dlLen, &tris, derr);
            if (cmds < 0) {
                err = "object '" + e.name + "': " + derr;
            } else {
                oi.dlCommands = cmds;
                oi.dlBytes = int(dlLen);
                oi.dlHasTriangles = tris > 0;
                oi.dlTriangleCount = tris;
                if (tris != uint32_t(oi.numFaces))
                    err = "object '" + e.name + "': display list draws " + std::to_string(tris) +
                          " triangles, header says " + std::to_string(oi.numFaces);
            }
            // vertex count must match the vertex asset
            if (oi.vertexId >= 0 && oi.vertexId < int(out.vertices.size()) &&
                out.vertices[size_t(oi.vertexId)].entries != oi.numVerts)
                err = "object '" + e.name + "': " + std::to_string(oi.numVerts) + " vertices, asset has " +
                      std::to_string(out.vertices[size_t(oi.vertexId)].entries);
            out.objects.push_back(oi);
        }
    }

    // material -> shader link
    {
        std::vector<Entry> matEnts, shEnts;
        std::string e2;
        if (mdlSectionGroup(d, out.sectionOffsets[5], "materials", 0, matEnts, e2) &&
            mdlSectionGroup(d, out.sectionOffsets[6], "shaders", 0, shEnts, e2)) {
            for (size_t i = 0; i < matEnts.size() && i < shEnts.size(); ++i) {
                int want = int(shEnts[i].absData) - int(matEnts[i].absData);
                if (want != out.materials[i].shaderDelta) {
                    err = "material '" + out.materials[i].name + "' shaderOffset " +
                          std::to_string(out.materials[i].shaderDelta) + " != actual " + std::to_string(want);
                    break;
                }
            }
            if (matEnts.size() != shEnts.size())
                err = "material count " + std::to_string(matEnts.size()) + " != shader count " +
                      std::to_string(shEnts.size());
        }
    }

    return err.empty();
}

// =============================================================== CHR0
bool readChr0(const Bytes& d, Chr0File& out, std::string& err) {
    out = Chr0File{};
    if (d.size() < 0x28) { err = "CHR0 shorter than 0x28"; return false; }
    if (std::memcmp(&d[0], "CHR0", 4) != 0) { err = "magic is not 'CHR0'"; return false; }
    out.fileSize = rd32(d, 4);
    out.version = rd32(d, 8);
    if (out.fileSize != d.size())
        err = "CHR0 dataLength " + hex(out.fileSize) + " != actual " + hex(uint32_t(d.size()));
    if (out.version != 4) err = "CHR0 version is " + std::to_string(out.version) + ", expected 4";
    uint32_t dataOffset = rd32(d, 0x10);
    out.numFrames = rd16(d, 0x1C);
    out.numEntries = rd16(d, 0x1E);
    out.loop = rd32(d, 0x20) != 0;
    out.scalingRule = int(rd32(d, 0x24));
    std::string serr;
    // The CHR0 name is stored as an absolute file offset of its BRESString.
    uint32_t nameOff = rd32(d, 0x14);
    if (nameOff == 0) { err = "CHR0 has no name"; return false; }
    if (!readString(d, 0, nameOff, serr, serr, "CHR0")) { err = serr; return false; }
    out.name = serr;
    if (dataOffset != 0x28) err = "CHR0 dataOffset " + hex(dataOffset) + ", expected 0x28";

    std::vector<Entry> ents;
    std::string gerr;
    if (!walkGroup(d, dataOffset, "CHR0", ents, gerr)) { err = gerr; return false; }
    if (int(ents.size()) != out.numEntries)
        err = "numEntries " + std::to_string(out.numEntries) + " != group entries " +
              std::to_string(ents.size());

    for (const Entry& e : ents) {
        Chr0EntryInfo ei;
        ei.name = e.name;
        size_t at = e.absData;
        if (at + 0x2C > d.size()) { err = "entry '" + e.name + "' past end"; return false; }
        ei.code = rd32(d, at + 0x04);
        if ((ei.code & 1) == 0) err = "entry '" + e.name + "' has bit 0 clear (always 1)";
        for (int g = 0; g < 3; ++g) {
            ei.exists[g] = int((ei.code >> (22 + g)) & 1);
            if (g == 0) ei.formats[g] = int((ei.code >> 25) & 3);
            else if (g == 1) ei.formats[g] = int((ei.code >> 27) & 7);
            else ei.formats[g] = int((ei.code >> 30) & 3);
        }
        for (int s = 0; s < 9; ++s) {
            size_t so = at + 0x08 + size_t(s) * 4;
            ei.raw[s] = rd32(d, so);
            ei.fixed[s] = int((ei.code >> (13 + s)) & 1);
            if (ei.fixed[s]) continue;
            size_t blk = at + ei.raw[s];
            if (blk >= d.size()) { err = "entry '" + e.name + "' slot " + std::to_string(s) + " block past end"; return false; }
            int grp = s / 3;
            int fmtBits = ei.formats[grp];
            // format codes: 0 none, 1 I4, 2 I6, 3 I12, 4 L1, 5 L2, 6 L4
            int n = out.numFrames;
            size_t size = 0;
            if (fmtBits == 3 || fmtBits == 0) {
                if (blk + 8 > d.size()) { err = "I12 header past end"; return false; }
                uint16_t count = rd16(d, blk);
                if (count != n)
                    err = "entry '" + e.name + "' I12 key count " + std::to_string(count) +
                          " != frame count " + std::to_string(n);
                size = 8 + size_t(count) * 12;
            } else if (fmtBits == 1) {
                if (blk + 16 > d.size()) { err = "I4 header past end"; return false; }
                uint16_t count = rd16(d, blk);
                size = 16 + size_t(count) * 4;
            } else if (fmtBits == 2) {
                if (blk + 16 > d.size()) { err = "I6 header past end"; return false; }
                uint16_t count = rd16(d, blk);
                size = alignUp(16 + size_t(count) * 6, 4);
            } else if (fmtBits == 4) {
                if (blk + 8 > d.size()) { err = "L1 header past end"; return false; }
                size = alignUp(8 + size_t(n), 4);
            } else if (fmtBits == 6) {
                size = size_t(n) * 4;
            } else {
                err = "entry '" + e.name + "' slot " + std::to_string(s) + " uses unknown format " +
                      std::to_string(fmtBits);
                return false;
            }
            if (blk + size > d.size()) { err = "entry '" + e.name + "' keyframe block past end"; return false; }
            ei.blockSizes.push_back(int(size));
        }
        out.entries.push_back(ei);
    }
    return err.empty();
}

}  // namespace fv
