#!/usr/bin/env python3
"""Independent BRRES reader used to validate fsysview's Brawl export.

Parses BRES / MDL0 v9 / TEX0 / PLT0 / CHR0 v4 / PAT0 v3 from scratch, checks
structure (sizes, offsets, groups, patricia-tree lookup, display lists, TEV
registers) and rebuilds geometry so it can be compared to OBJ exports.

usage: brres_check.py file.brres [--obj rest.obj] [--anim CHR0_INDEX FRAME posed.obj]
"""
import math
import struct
import sys

ERR = []


def err(msg):
    ERR.append(msg)


def u8(d, o): return d[o]
def u16(d, o): return struct.unpack_from(">H", d, o)[0]
def s16(d, o): return struct.unpack_from(">h", d, o)[0]
def u32(d, o): return struct.unpack_from(">I", d, o)[0]
def s32(d, o): return struct.unpack_from(">i", d, o)[0]
def f32(d, o): return struct.unpack_from(">f", d, o)[0]


def name_at(d, o):
    if o <= 0 or o >= len(d):
        err(f"bad string offset {o:#x}")
        return "?"
    n = u32(d, o - 4)
    s = d[o:o + n]
    if d[o + n] != 0:
        err(f"string at {o:#x} not NUL terminated")
    return s.decode("ascii", "replace")


def group(d, at):
    """Returns {name: absolute data offset}; validates the patricia tree."""
    total, count = u32(d, at), u32(d, at + 4)
    if total != 0x18 + count * 0x10:
        err(f"group {at:#x}: size {total:#x} != {0x18 + count * 0x10:#x}")
    ents = []
    for i in range(count + 1):
        e = at + 8 + i * 0x10
        ents.append(dict(id=u16(d, e), left=u16(d, e + 4), right=u16(d, e + 6),
                         so=s32(d, e + 8), do=s32(d, e + 12)))
    if ents[0]["id"] != 0xFFFF:
        err(f"group {at:#x}: root id {ents[0]['id']:#x}")
    out = {}
    for i in range(1, count + 1):
        n = name_at(d, at + ents[i]["so"])
        out[n] = at + ents[i]["do"]
    # NW4R lookup: walk from root.left while ids decrease
    for n in out:
        prev, cur = 0, ents[0]["left"]
        while ents[cur]["id"] < ents[prev]["id"]:
            idv = ents[cur]["id"]
            ci, bit = idv >> 3, idv & 7
            c = n.encode()[ci] if ci < len(n) else 0
            prev, cur = cur, ents[cur]["right"] if (c >> bit) & 1 else ents[cur]["left"]
        found = name_at(d, at + ents[cur]["so"]) if cur else None
        if found != n:
            err(f"group {at:#x}: patricia lookup of {n!r} found {found!r}")
    return out


def check_header(d, at, tag, ver):
    if d[at:at + 4] != tag.encode():
        err(f"{at:#x}: expected {tag}, got {d[at:at+4]!r}")
    size, v, bo = u32(d, at + 4), u32(d, at + 8), s32(d, at + 12)
    if v != ver:
        err(f"{tag} at {at:#x}: version {v} != {ver}")
    if at + bo != 0:
        err(f"{tag} at {at:#x}: bres offset {bo}")
    if at + size > len(d):
        err(f"{tag} at {at:#x}: size {size:#x} overruns file")
    return size


# ------------------------------------------------------------------ matrices
def mat_mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def srt(s, r, t):
    rx, ry, rz = (math.radians(v) for v in r)
    cx, sx, cy, sy, cz, sz = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
    R = [[cy * cz, sx * sy * cz - cx * sz, cx * sy * cz + sx * sz],
         [cy * sz, sx * sy * sz + cx * cz, cx * sy * sz - sx * cz],
         [-sy, sx * cy, cx * cy]]
    return [[R[i][0] * s[0], R[i][1] * s[1], R[i][2] * s[2], t[i]] for i in range(3)] + [[0, 0, 0, 1]]


def xform(m, p, w=1.0):
    return [m[i][0] * p[0] + m[i][1] * p[1] + m[i][2] * p[2] + m[i][3] * w for i in range(3)]


def m34(d, o):
    return [[f32(d, o + (r * 4 + c) * 4) for c in range(4)] for r in range(3)] + [[0, 0, 0, 1]]


# ---------------------------------------------------------------- MDL0
def parse_mdl0(d, at):
    size = check_header(d, at, "MDL0", 9)
    secs = [s32(d, at + 0x10 + 4 * i) for i in range(11)]
    name = name_at(d, at + s32(d, at + 0x3C))
    p = at + 0x40
    if u32(d, p) != 0x40 or s32(d, p + 4) != -0x40:
        err("MDL0 props header")
    num_nodes = u32(d, p + 0x1C)
    nt = at + 0x80
    if u32(d, nt) != num_nodes:
        err("node table count mismatch")
    node_bone = [s32(d, nt + 4 + 4 * i) for i in range(num_nodes)]
    G = [group(d, at + s) if s else {} for s in secs]
    model = dict(name=name, nodes=node_bone, size=size)
    # materials: flag 0x80000000 = XLU (translucent draw pass); with it the pixel
    # mode should blend (BP 0x41 bit 0)
    xlu = []
    for mname, mo in G[6].items():
        if u32(d, mo + 0x10) & 0x80000000:
            xlu.append(mname)
    model["xlu"] = sorted(xlu)
    if xlu:
        print(f"  XLU materials: {', '.join(sorted(xlu))}")

    # bones
    bones = {}
    for bname, bo in G[1].items():
        if u32(d, bo) != 0xD0 or bo + s32(d, bo + 4) != at:
            err(f"bone {bname} header")
        if name_at(d, bo + s32(d, bo + 8)) != bname:
            err(f"bone {bname} name")
        idx = u32(d, bo + 0xC)
        par = s32(d, bo + 0x5C)
        bones[idx] = dict(name=bname, at=bo, flags=u32(d, bo + 0x14),
                          s=[f32(d, bo + 0x20 + 4 * i) for i in range(3)],
                          r=[f32(d, bo + 0x2C + 4 * i) for i in range(3)],
                          t=[f32(d, bo + 0x38 + 4 * i) for i in range(3)],
                          parent_at=bo + par if par else None,
                          W=m34(d, bo + 0x70), Wi=m34(d, bo + 0xA0))
    at2idx = {b["at"]: i for i, b in bones.items()}
    for i, b in bones.items():
        b["parent"] = at2idx.get(b["parent_at"], -1) if b["parent_at"] else -1
    # rest world from SRT must equal stored matrix
    def world(i, local):
        m = local[i]
        p_ = bones[i]["parent"]
        return mat_mul(world(p_, local), m) if p_ >= 0 else m
    local = {i: srt(b["s"], b["r"], b["t"]) for i, b in bones.items()}
    worst, differs = 0, 0
    for i, b in bones.items():
        w = world(i, local)
        I = mat_mul(b["W"], b["Wi"])
        dw = 0
        for r in range(3):
            for c in range(4):
                dw = max(dw, abs(w[r][c] - b["W"][r][c]) / max(1, abs(b["W"][r][c])))
                worst = max(worst, abs(I[r][c] - (1 if r == c else 0)))
        differs += dw > 1e-3
    if worst > 1e-3:
        err(f"bone bind/inverse-bind mismatch {worst}")
    model["bone_matrix_err"] = worst
    model["bind_differs"] = differs
    model["bones"] = bones
    model["world"] = world

    # definitions
    infl = {}
    for dname, do in G[0].items():
        o = do
        while True:
            t = d[o]
            if t == 1: break
            if t == 2:
                bi, pn = u16(d, o + 1), u16(d, o + 3)
                if bi not in bones: err(f"NodeTree bad bone {bi}")
                elif bones[bi]["parent"] >= 0 and bones[bi]["parent"] != pn: err(f"NodeTree parent of {bi}")
                o += 5
            elif t == 3:
                nid, cnt = u16(d, o + 1), d[o + 3]
                ws = [(u16(d, o + 4 + 6 * k), f32(d, o + 6 + 6 * k)) for k in range(cnt)]
                if abs(sum(w for _, w in ws) - 1) > 1e-3: err(f"influence {nid} weights sum {sum(w for _,w in ws)}")
                if node_bone[nid] != -1: err(f"influence node {nid} not -1 in node table")
                infl[nid] = ws
                o += 4 + 6 * cnt
            elif t == 4:
                mi, oi, vb = u16(d, o + 1), u16(d, o + 3), u16(d, o + 5)
                if mi >= len(G[6]) or oi >= len(G[8]) or vb not in bones: err(f"draw entry {mi},{oi},{vb}")
                o += 8
            elif t == 5:
                o += 5
            else:
                err(f"definitions {dname}: bad tag {t} at {o:#x}")
                break
    model["infl"] = infl

    # arrays
    def arr(gi, hdr_len, comp_off):
        out = {}
        for an, ao in G[gi].items():
            idx = u32(d, ao + 0x10)
            fmt_type = u32(d, ao + 0x18)
            if gi == 4:  # colour
                cnt = u16(d, ao + 0x1E)
                data = ao + u32(d, ao + 8)
                out[idx] = [tuple(d[data + 4 * i:data + 4 * i + 4]) for i in range(cnt)]
                continue
            n = 3 if gi in (2, 3) else 2
            cnt = u16(d, ao + 0x1E)
            if fmt_type != 4: err(f"array {an}: type {fmt_type}")
            data = ao + u32(d, ao + 8)
            if u32(d, ao + 8) != hdr_len: err(f"array {an}: data offset")
            if data + cnt * 4 * n > ao + u32(d, ao): err(f"array {an}: overruns its size")
            out[idx] = [struct.unpack_from(">" + "f" * n, d, data + 4 * n * i) for i in range(cnt)]
            if gi == 2:
                mn = [f32(d, ao + 0x20 + 4 * k) for k in range(3)]
                for v in out[idx]:
                    if any(v[k] < mn[k] - 1e-4 for k in range(3)): err(f"array {an}: below min"); break
        return out
    vtx, nrm, clr, uv = arr(2, 0x40, 0), arr(3, 0x20, 0), arr(4, 0x20, 0) if G[4] else {}, arr(5, 0x40, 0) if G[5] else {}
    model['vtxnames'] = {n: vtx[u32(d, ao + 0x10)] for n, ao in G[2].items()}

    # materials + shaders
    mats = {}
    for mn_, mo in G[6].items():
        ln = u32(d, mo)
        idx = u32(d, mo + 0xC)
        ntex, nchan, nstage = d[mo + 0x14], d[mo + 0x15], d[mo + 0x16]
        so = mo + s32(d, mo + 0x28)
        if so not in G[7].values(): err(f"material {mn_}: shader offset")
        if u32(d, so) != 512 or d[so + 0xC] != nstage: err(f"material {mn_}: shader stages {d[so+0xC]} != {nstage}")
        if not 1 <= nstage <= 16: err(f"material {mn_}: stage count {nstage}")
        if u32(d, mo + 0x2C) != ntex: err(f"material {mn_}: texture count")
        refs = []
        for r in range(ntex):
            ro = mo + 0x414 + 0x34 * r
            tn = name_at(d, ro + s32(d, ro))
            refs.append(tn)
        dl = mo + u32(d, mo + 0x38)
        if dl + 0x180 != mo + ln: err(f"material {mn_}: display list not at end")
        # verify display list BP opcodes
        for k, reg in ((0, 0xF3), (5, 0x40), (10, 0xFE), (15, 0x41), (20, 0x42)):
            if d[dl + k] != 0x61 or d[dl + k + 1] != reg: err(f"material {mn_}: mode block reg {reg:#x}")
        for g in range(ntex):
            x = dl + 0xE0 + g * 18
            if d[x] != 0x10 or u16(d, x + 3) != 0x1040 + g or u16(d, x + 12) != 0x1050 + g:
                err(f"material {mn_}: texgen {g} XF")
        # shader stages
        for st in range(nstage):
            g = so + 0x80 + (st // 2) * 0x30
            if d[g] != 0x61 or d[g + 1] != 0xFE or d[g + 5] != 0x61 or d[g + 6] != 0xF6 + st // 2:
                err(f"shader {mn_}: stage group {st//2} header")
            co = g + 15 + (st & 1) * 5
            ao_ = g + 25 + (st & 1) * 5
            if d[co] != 0x61 or d[co + 1] != 0xC0 + 2 * st: err(f"shader {mn_}: colour env {st}")
            if d[ao_] != 0x61 or d[ao_ + 1] != 0xC1 + 2 * st: err(f"shader {mn_}: alpha env {st}")
            tref = int.from_bytes(d[g + 12:g + 15], "big") >> (12 if st & 1 else 0)
            if tref & 0x40 and (tref & 7) >= ntex: err(f"shader {mn_}: stage {st} samples map {tref&7} of {ntex}")
        mats[idx] = dict(name=mn_, refs=refs, stages=nstage)
    model["mats"] = mats

    # objects
    objs = []
    for on, oo in G[8].items():
        ln = u32(d, oo)
        node = s32(d, oo + 8)
        vlo, vhi = u32(d, oo + 0xC), u32(d, oo + 0x10)
        dsz, doff = u32(d, oo + 0x1C), oo + 0x18 + u32(d, oo + 0x20) + 10
        psz, poff = u32(d, oo + 0x28), oo + 0x24 + u32(d, oo + 0x2C)
        if poff + psz > oo + ln: err(f"object {on}: primitives overrun")
        if d[doff] != 0x08 or d[doff + 1] != 0x50 or u32(d, doff + 2) != vlo: err(f"object {on}: CP VCD lo")
        if d[doff + 6] != 0x08 or d[doff + 7] != 0x60 or u32(d, doff + 8) != vhi: err(f"object {on}: CP VCD hi")
        idx = u32(d, oo + 0x3C)
        nv, nf = u32(d, oo + 0x40), u32(d, oo + 0x44)
        vid, nid, cid = s16(d, oo + 0x48), s16(d, oo + 0x4A), s16(d, oo + 0x4C)
        uvids = [s16(d, oo + 0x50 + 2 * k) for k in range(8)]
        # decode display list
        attrs = []  # (kind, size)
        if vlo & 1: attrs.append(("pnm", 1))
        for k in range(8):
            if (vlo >> (1 + k)) & 1: attrs.append(("tm", 1))
        for kind, sh in (("pos", 9), ("nrm", 11), ("clr0", 13), ("clr1", 15)):
            v = (vlo >> sh) & 3
            if v: attrs.append((kind, {1: 0, 2: 1, 3: 2}[v]))
        for k in range(8):
            v = (vhi >> (2 * k)) & 3
            if v: attrs.append((f"uv{k}", {2: 1, 3: 2}[v]))
        o, end = poff, poff + psz
        mtx = [None] * 10
        verts = []
        tris = []
        faces = 0
        while o < end:
            op = d[o]
            if op == 0: o += 1; continue
            if op in (0x20, 0x28, 0x30):
                n_, a_ = u16(d, o + 1), u16(d, o + 3) & 0xFFF
                if op == 0x20:
                    if a_ % 12: err(f"object {on}: pos mtx addr {a_}")
                    mtx[a_ // 12] = n_
                if n_ >= len(node_bone): err(f"object {on}: matrix node {n_}")
                o += 5; continue
            if op in (0x90, 0x98):
                cnt = u16(d, o + 1); o += 3
                if op == 0x90 and cnt % 3: err(f"object {on}: triangle count")
                if op == 0x98 and cnt < 3: err(f"object {on}: strip shorter than 3")
                first = len(verts)
                for _ in range(cnt):
                    v = {}
                    for kind, sz in attrs:
                        v[kind] = d[o] if sz == 1 else u16(d, o)
                        o += sz
                    if "pnm" in v:
                        slot = v["pnm"] // 3
                        if v["pnm"] % 3 or mtx[slot] is None: err(f"object {on}: bad pnm {v['pnm']}")
                        v["node"] = mtx[slot]
                    else:
                        v["node"] = node
                    verts.append(v)
                seq = verts[first:]
                if op == 0x90:
                    faces += cnt // 3
                    tris.extend((seq[k], seq[k + 1], seq[k + 2]) for k in range(0, cnt, 3))
                else:
                    faces += cnt - 2
                    for k in range(cnt - 2):
                        tris.append((seq[k], seq[k + 1], seq[k + 2]) if k % 2 == 0 else (seq[k + 1], seq[k], seq[k + 2]))
                continue
            err(f"object {on}: unknown opcode {op:#x} at {o-oo:#x}")
            break
        if len(verts) != nv or faces != nf: err(f"object {on}: counts {len(verts)}/{nv} {faces}/{nf}")
        if vid not in vtx or nid not in nrm: err(f"object {on}: array ids")
        P = vtx.get(vid, [])
        for v in verts:
            if v["pos"] >= len(P): err(f"object {on}: index out of range"); break
            for k in range(8):
                if f"uv{k}" in v and v[f"uv{k}"] >= len(uv.get(uvids[k], [])): err(f"object {on}: uv index"); break
        rawtris = list(tris)  # facepoint dicts per triangle (positions and UV indices)
        vname = [n for n, ao in G[2].items() if u32(d, ao + 0x10) == vid]
        def canon(t):  # oriented triangle as (position, matrix node), rotation-normalised
            k = [(tuple(round(c, 5) for c in P[v["pos"]]) if v["pos"] < len(P) else v["pos"], v["node"]) for v in t]
            return min(tuple(k[i:] + k[:i]) for i in range(3))
        def area_zero(t):
            if any(v["pos"] >= len(P) for v in t): return False
            for i_ in range(3):  # two corners on the same node at the same place never separate
                u_, w_ = t[i_], t[(i_ + 1) % 3]
                if u_["node"] == w_["node"] and tuple(P[u_["pos"]]) == tuple(P[w_["pos"]]): return True
            if not (t[0]["node"] == t[1]["node"] == t[2]["node"]): return False
            a_, b_, c_ = (P[v["pos"]] for v in t)
            u = [b_[i] - a_[i] for i in range(3)]; w = [c_[i] - a_[i] for i in range(3)]
            n = [u[1]*w[2]-u[2]*w[1], u[2]*w[0]-u[0]*w[2], u[0]*w[1]-u[1]*w[0]]
            sc = max(sum(x*x for x in u), sum(x*x for x in w), 1e-12)
            return sum(x*x for x in n) ** 0.5 <= 1e-7 * sc
        # triangles that can cover pixels (zero-area ones on a single node never can)
        tri_set = sorted(canon(t) for t in tris if not area_zero(t))
        n_degenerate = sum(1 for t in tris if area_zero(t))
        objs.append(dict(name=on, index=idx, nuv=sum(1 for u in uvids if u >= 0), UV=[uv.get(u, []) if u >= 0 else None for u in uvids], rawtris=rawtris, verts=verts, P=P, N=nrm.get(nid, []), node=node, vname=vname[0] if vname else None,
                         tris=tri_set, degenerate=n_degenerate, prims=psz))
    model["objs"] = objs
    model["arrays"] = dict(vtx=len(vtx), nrm=len(nrm), clr=len(clr), uv=len(uv))
    model["tex_links"] = list(G[9].keys())
    model["plt_links"] = list(G[10].keys())
    return model


def pose_objects(model, local, shp=None, frame=0):
    bones = model["bones"]
    W = {i: model["world"](i, local) for i in bones}
    out = []
    for o in model["objs"]:
        pts = []
        for i, p in enumerate(o["P"]):
            pts.append(None)
        P = o["P"]
        if shp and o["vname"] in shp["entries"]:  # SHP0: base + sum w * (target - base)
            P = [list(p) for p in P]
            for tname, comp in shp["entries"][o["vname"]].items():
                w, T = eval_comp(comp, frame), model["vtxnames"][tname]
                for i in range(len(P)):
                    for k in range(3): P[i][k] += w * (T[i][k] - o["P"][i][k])
        for v in o["verts"]:
            n = v["node"]
            p = P[v["pos"]]
            if n >= 0 and model["nodes"][n] >= 0:
                q = xform(W[model["nodes"][n]], p)
            else:
                ws = model["infl"][n]
                q = [0, 0, 0]
                for bi, w in ws:
                    r = xform(W[bi], xform(bones[bi]["Wi"], p))
                    q = [q[k] + w * r[k] for k in range(3)]
            pts[v["pos"]] = q
        if any(p is None for p in pts): err(f"object {o['name']}: unreferenced array vertices")
        out.append([p for p in pts if p is not None])
    return out


# ---------------------------------------------------------------- CHR0
def parse_chr0(d, at):
    size = check_header(d, at, "CHR0", 4)
    name = name_at(d, at + s32(d, at + 0x14))
    frames, n = u16(d, at + 0x1C), u16(d, at + 0x1E)
    g = group(d, at + u32(d, at + 0x10))
    if len(g) != n: err("CHR0 entry count")
    tracks = {}
    for bn, eo in g.items():
        if name_at(d, eo + s32(d, eo)) != bn: err(f"CHR0 entry name {bn}")
        code = u32(d, eo + 4)
        comps = []
        slot = eo + 8
        for c in range(9):
            exists = (code >> (22 + c // 3)) & 1
            if not exists: comps.append(None); continue
            if (code >> (13 + c)) & 1:
                comps.append(("fixed", f32(d, slot)))
            else:
                fmt = (code >> (25 + 2 * (c // 3) + (c // 3))) & 0  # unused
                to = eo + u32(d, slot)
                cnt = u16(d, to)
                keys = [struct.unpack_from(">fff", d, to + 8 + 12 * k) for k in range(cnt)]
                if keys[0][0] != 0 or any(keys[k][0] >= keys[k + 1][0] for k in range(cnt - 1)):
                    err(f"CHR0 {name}/{bn}: key frames not increasing")
                if keys[-1][0] > frames - 1 + 1e-3: err(f"CHR0 {name}/{bn}: key past end")
                comps.append(("keys", keys))
            slot += 4
        fmts = ((code >> 25) & 3, (code >> 27) & 7, (code >> 30) & 3)
        if fmts != (3, 3, 3): err(f"CHR0 {bn}: formats {fmts}")
        tracks[bn] = comps
    return dict(name=name, frames=frames, tracks=tracks, size=size)


def eval_comp(c, f):
    if c[0] == "fixed": return c[1]
    keys = c[1]
    if f <= keys[0][0]: return keys[0][1]
    if f >= keys[-1][0]: return keys[-1][1]
    for k in range(len(keys) - 1):
        a, b = keys[k], keys[k + 1]
        if a[0] <= f <= b[0]:
            span = b[0] - a[0]
            t = (f - a[0]) / span
            t2, t3 = t * t, t * t * t
            return ((2 * t3 - 3 * t2 + 1) * a[1] + (t3 - 2 * t2 + t) * a[2] * span +
                    (-2 * t3 + 3 * t2) * b[1] + (t3 - t2) * b[2] * span)


# ---------------------------------------------------------------- PAT0
def parse_pat0(d, at, name):
    check_header(d, at, "PAT0", 3)
    if name_at(d, at + s32(d, at + 0x24)) != name: err("PAT0 name")
    frames, n, ntex, nplt = u16(d, at + 0x2C), u16(d, at + 0x2E), u16(d, at + 0x30), u16(d, at + 0x32)
    tt, pt, tp, pp = (at + u32(d, at + 0x14 + 4 * k) for k in range(4))
    texnames = [name_at(d, tt + s32(d, tt + 4 * i)) for i in range(ntex)]
    pltnames = [name_at(d, pt + s32(d, pt + 4 * i)) for i in range(nplt)]
    if tp != tt + 4 * ntex + 4 * nplt or pp != tp + 4 * ntex: err("PAT0 table layout")
    g = group(d, at + u32(d, at + 0x10))
    if len(g) != n: err("PAT0 entry count")
    out = {}
    for mat, eo in g.items():
        if name_at(d, eo + s32(d, eo)) != mat: err(f"PAT0 entry {mat} name")
        flags = u32(d, eo + 4)
        slot, tracks = eo + 8, {}
        for ref in range(8):
            f = (flags >> (4 * ref)) & 0xF
            if not f & 1: continue
            if f & 2: err("PAT0 fixed entries not expected"); slot += 4; continue
            to = eo + u32(d, slot); slot += 4
            cnt = u16(d, to)
            keys = [(f32(d, to + 8 + 8 * k), u16(d, to + 12 + 8 * k), u16(d, to + 14 + 8 * k)) for k in range(cnt)]
            if keys[0][0] != 0: err("PAT0 first key not at 0")
            for fr, ti, pi in keys:
                if ti >= ntex or (f & 8 and pi >= nplt): err(f"PAT0 {mat}: bad index")
            tracks[ref] = [(fr, texnames[ti], pltnames[pi] if f & 8 else None) for fr, ti, pi in keys]
        out[mat] = tracks
    return dict(name=name, frames=frames, tex=texnames, plt=pltnames, entries=out)


# ---------------------------------------------------------------- SRT0 / CLR0 / VIS0 / SHP0
def i12(d, o):
    cnt = u16(d, o)
    keys = [struct.unpack_from(">fff", d, o + 8 + 12 * k) for k in range(cnt)]
    if not keys or keys[0][0] != 0 or any(keys[k][0] >= keys[k + 1][0] for k in range(cnt - 1)):
        err(f"keyframes at {o:#x} not increasing from 0")
    return ("keys", keys)


def parse_srt0(d, at, name):
    check_header(d, at, "SRT0", 4)
    if name_at(d, at + s32(d, at + 0x14)) != name: err("SRT0 name")
    frames, n, mode = u16(d, at + 0x1C), u16(d, at + 0x1E), u32(d, at + 0x20)
    if mode != 0: err("SRT0 matrix mode not Maya")
    g = group(d, at + u32(d, at + 0x10))
    if len(g) != n: err("SRT0 entry count")
    out = {}
    for mat, eo in g.items():
        if name_at(d, eo + s32(d, eo)) != mat: err(f"SRT0 entry {mat} name")
        bits, ind = u32(d, eo + 4), u32(d, eo + 8)
        refs = [r for r in range(8) if bits >> r & 1]
        tracks = {}
        for i, r in enumerate(refs):
            te = eo + s32(d, eo + 12 + 4 * i)
            code = u32(d, te)
            if not code & 1: err("SRT0 code bit 0")
            has = [not code >> 1 & 1, not code >> 2 & 1, not code >> 3 & 1]
            comps = ([0, 1] if has[0] else []) + ([2] if has[1] else []) + ([3, 4] if has[2] else [])
            vals = {0: ("fixed", 1.0), 1: ("fixed", 1.0), 2: ("fixed", 0.0), 3: ("fixed", 0.0), 4: ("fixed", 0.0)}
            for k, c in enumerate(comps):
                slot = te + 4 + 4 * k
                vals[c] = ("fixed", f32(d, slot)) if code >> (5 + c) & 1 else i12(d, slot + u32(d, slot))
            tracks[r] = vals
        out[mat] = tracks
    return dict(name=name, frames=frames, entries=out)


def maya_srt(sx, sy, r, tx, ty):
    c, s_ = math.cos(math.radians(r)), math.sin(math.radians(r))
    sn, cs = 0.5 * s_ - 0.5, -0.5 * c
    return [sx * c, sx * s_, sx * (cs - sn - tx), -sy * s_, sy * c, sy * (cs + sn + ty) + 1.0]


def parse_clr0(d, at, name, frames_hint=None):
    check_header(d, at, "CLR0", 3)
    if name_at(d, at + s32(d, at + 0x14)) != name: err("CLR0 name")
    frames, n = u16(d, at + 0x1C), u16(d, at + 0x1E)
    g = group(d, at + u32(d, at + 0x10))
    if len(g) != n: err("CLR0 entry count")
    out = {}
    for mat, eo in g.items():
        if name_at(d, eo + s32(d, eo)) != mat: err(f"CLR0 entry {mat} name")
        flags = u32(d, eo + 4)
        o = eo + 8
        tg = {}
        for t in range(11):
            if not flags >> (2 * t) & 1: continue
            mask = u32(d, o)
            if flags >> (2 * t + 1) & 1: cols = [u32(d, o + 4)]
            else:
                base = o + 4 + s32(d, o + 4)
                if base + 4 * frames > len(d): err("CLR0 colours overrun")
                cols = [u32(d, base + 4 * k) for k in range(frames)]
            tg[t] = (mask, cols)
            o += 8
        out[mat] = tg
    return dict(name=name, frames=frames, entries=out)


def parse_vis0(d, at, name):
    check_header(d, at, "VIS0", 3)
    if name_at(d, at + s32(d, at + 0x14)) != name: err("VIS0 name")
    frames, n = u16(d, at + 0x1C), u16(d, at + 0x1E)
    g = group(d, at + u32(d, at + 0x10))
    if len(g) != n: err("VIS0 entry count")
    out = {}
    for bone, eo in g.items():
        if name_at(d, eo + s32(d, eo)) != bone: err(f"VIS0 entry {bone} name")
        fl = u32(d, eo + 4)
        if fl & 2: out[bone] = [bool(fl & 1)] * frames
        else: out[bone] = [bool(d[eo + 8 + (f >> 3)] & (0x80 >> (f & 7))) for f in range(frames)]
    return dict(name=name, frames=frames, entries=out)


def parse_shp0(d, at, name):
    check_header(d, at, "SHP0", 3)
    if name_at(d, at + s32(d, at + 0x18)) != name: err("SHP0 name")
    frames, nstr = u16(d, at + 0x20), u16(d, at + 0x22)
    lst = at + u32(d, at + 0x14)
    strings = [name_at(d, lst + s32(d, lst + 4 * i)) for i in range(nstr)]
    g = group(d, at + u32(d, at + 0x10))
    out = {}
    for base, eo in g.items():
        if name_at(d, eo + s32(d, eo + 4)) != base: err(f"SHP0 entry {base} name")
        ni, n, fixed, io = s16(d, eo + 8), s16(d, eo + 10), u32(d, eo + 12), u32(d, eo + 16)
        if strings[ni] != base: err("SHP0 name index")
        if io != 0x14 + 4 * n: err("SHP0 indices offset")
        targets = {}
        for k in range(n):
            tname = strings[s16(d, eo + io + 2 * k)]
            slot = eo + 0x14 + 4 * k
            targets[tname] = ("fixed", f32(d, slot)) if fixed >> k & 1 else i12(d, slot + s32(d, slot))
        out[base] = targets
    return dict(name=name, frames=frames, entries=out, strings=strings)


# ---------------------------------------------------------------- OBJ reference
def read_obj(path):
    objs, cur = [], None
    for line in open(path):
        if line.startswith("o "):
            cur = []
            objs.append(cur)
        elif line.startswith("v "):
            cur.append(tuple(map(float, line.split()[1:4])))
    return objs


def compare(model, posed, ref_path, label):
    """Each exported object must lie on one OBJ object: every posed vertex must
    coincide with a vertex of it (objects may hold fewer, merged vertices)."""
    import numpy as np
    from scipy.spatial import cKDTree
    ref = [np.array(o) for o in read_obj(ref_path) if o]
    allp = np.vstack(ref)
    scale = float(np.ptp(allp, axis=0).max())
    worst = 0.0
    for oi, pts in enumerate(posed):
        P = np.array(pts)
        best = None
        for r in ref:
            if len(r) < len(P): continue
            e = float(cKDTree(r).query(P)[0].max())
            if best is None or e < best: best = e
        if best is None:
            err(f"{label}: object {model['objs'][oi]['name']} has no OBJ counterpart")
            continue
        worst = max(worst, best)
    rel = worst / scale if scale else worst
    print(f"  {label}: {len(posed)} objects matched, max vertex error {worst:.5f} ({rel*100:.4f}% of model size)")
    if rel > 2e-3: err(f"{label}: geometry error {rel*100:.3f}% of model size")


def parse_mdl0_file(path):
    d = open(path, "rb").read()
    folders = group(d, u16(d, 0xC) + 8)
    return parse_mdl0(d, list(group(d, folders["3DModels(NW4R)"]).values())[0])


# ---------------------------------------------------------------- main
def main():
    path = sys.argv[1]
    d = open(path, "rb").read()
    if d[:4] != b"bres" or u16(d, 4) != 0xFEFF: err("BRES magic/BOM")
    if u32(d, 8) != len(d): err(f"BRES size {u32(d,8)} != {len(d)}")
    nsec = u16(d, 0xE)
    root = u16(d, 0xC)
    if d[root:root + 4] != b"root": err("root tag")
    folders = group(d, root + 8)
    model, chrs, texs, plts, pats = None, [], {}, {}, []
    models = []
    srts, clrs, viss, shps = [], [], [], []
    count = 1
    for fn, fo in folders.items():
        for name, so in group(d, fo).items():
            count += 1
            if so % 0x20: err(f"{name}: sub-file not 0x20 aligned")
            if fn == "3DModels(NW4R)":
                models.append(parse_mdl0(d, so))
                if models[-1]["name"] != name: err(f"MDL0 {name}: name")
            elif fn == "Textures(NW4R)":
                check_header(d, so, "TEX0", 1)
                if name_at(d, so + s32(d, so + 0x14)) != name: err(f"TEX0 {name}: name")
                texs[name] = (u16(d, so + 0x1C), u16(d, so + 0x1E), u32(d, so + 0x20), u32(d, so + 0x24))
            elif fn == "Palettes(NW4R)":
                check_header(d, so, "PLT0", 1)
                plts[name] = (u32(d, so + 0x18), u16(d, so + 0x1C))
            elif fn == "AnmChr(NW4R)": chrs.append(parse_chr0(d, so))
            elif fn == "AnmTexPat(NW4R)":
                pats.append(parse_pat0(d, so, name))
            elif fn == "AnmTexSrt(NW4R)": srts.append(parse_srt0(d, so, name))
            elif fn == "AnmClr(NW4R)": clrs.append(parse_clr0(d, so, name))
            elif fn == "AnmVis(NW4R)": viss.append(parse_vis0(d, so, name))
            elif fn == "AnmShp(NW4R)": shps.append(parse_shp0(d, so, name))
            else: err(f"unknown folder {fn}")
    if count != nsec: err(f"section count {nsec} != {count}")
    if not models: err("no MDL0")
    if len(models) > 1:
        # every MDL0: texture references resolve; animations bind by name to each model
        for mo in models:
            for m in mo["mats"].values():
                for r in m["refs"]:
                    if r not in texs: err(f"{mo['name']}: material {m['name']}: texture {r} missing")
            for t in mo["tex_links"]:
                if t not in texs: err(f"{mo['name']}: texture link {t} missing")
            for sr in [parse_srt0(d, 0, '')] if False else []: pass
            print(f"  MDL0 '{mo['name']}': {len(mo['bones'])} bones, {len(mo['objs'])} objects, {len(mo['mats'])} materials, "
                  f"textures {sorted(set(r for m in mo['mats'].values() for r in m['refs']))}")
        bn0 = [b['name'] for b in models[0]['bones'].values()]
        for mo in models[1:]:
            if [b['name'] for b in mo['bones'].values()] != bn0: print(f"  note: MDL0 '{mo['name']}' has a different skeleton")
    model = models[0]
    for p_ in pats:
        for mat, tracks in p_["entries"].items():
            mm = [m for m in model["mats"].values() if m["name"] == mat]
            if not mm: err(f"PAT0 material {mat} missing")
            for ref, keys in tracks.items():
                print(f"  PAT0 {p_['name']} {mat} ref {ref}: " + ", ".join(f"{fr:g}:{t}" for fr, t, _ in keys))
                if mm and ref >= len(mm[0]["refs"]): err("PAT0 ref out of range")
                for _, t, pl in keys:
                    if t not in texs: err(f"PAT0 texture {t} missing")
    print(f"{path}: {len(d)} bytes, MDL0 '{model['name']}' {len(model['bones'])} bones, {len(model['objs'])} objects, "
          f"{len(model['mats'])} materials, {len(model['infl'])} influences, {len(texs)} TEX0, {len(plts)} PLT0, "
          f"{len(chrs)} CHR0, {len(pats)} PAT0, {len(srts)} SRT0, {len(clrs)} CLR0, {len(viss)} VIS0, {len(shps)} SHP0")
    matnames = {m['name']: m for m in model['mats'].values()}
    for sr in srts:
        for mat, tr in sr['entries'].items():
            if mat not in matnames: err(f"SRT0 material {mat} missing")
            elif max(tr) >= len(matnames[mat]['refs']): err(f"SRT0 {mat}: texture ref out of range")
    for c in clrs:
        for mat in c['entries']:
            if mat not in matnames: err(f"CLR0 material {mat} missing")
    bonenames = {b['name'] for b in model['bones'].values()}
    for v in viss:
        for bn in v['entries']:
            if bn not in bonenames: err(f"VIS0 bone {bn} missing")
    for sh in shps:
        for s_ in sh['strings']:
            if s_ not in model['vtxnames']: err(f"SHP0 vertex set {s_} missing from MDL0")
    model['shp'] = {x['name']: x for x in shps}
    model['srt'], model['clr'], model['vis'] = srts, clrs, viss
    print("  UV arrays per object: " + ", ".join(f"{o['name']} {o['nuv']}" for o in model["objs"]))
    print(f"  bind * inverse-bind error {model['bone_matrix_err']:.2e}; {model['bind_differs']} bones bound away from their rest pose")
    for m in model["mats"].values():
        for r in m["refs"]:
            if r not in texs: err(f"material {m['name']}: texture {r} missing")
    for t in model["tex_links"]:
        if t not in texs: err(f"texture link {t} missing")

    rest_local = {i: srt(b["s"], b["r"], b["t"]) for i, b in model["bones"].items()}
    args = sys.argv[2:]
    i = 0
    while i < len(args):
        if args[i] == "--obj":
            compare(model, pose_objects(model, rest_local), args[i + 1], "rest pose")
            i += 2
        elif args[i] == "--same-tris":  # every object draws exactly the triangles (and facing) of another export
            other = parse_mdl0_file(args[i + 1])
            o2 = {o['name']: o for o in other['objs']}
            n_t = n_b1 = n_b2 = 0
            for o in model['objs']:
                ref = o2.get(o['name'])
                if ref is None: err(f"--same-tris: {o['name']} missing in {args[i + 1]}"); continue
                if o['tris'] != ref['tris']: err(f"--same-tris: {o['name']} triangles differ ({len(o['tris'])} vs {len(ref['tris'])})")
                n_t += len(o['tris']); n_b1 += o['prims']; n_b2 += ref['prims']
            nd1 = sum(o['degenerate'] for o in model['objs']); nd2 = sum(o['degenerate'] for o in other['objs'])
            print(f"  same visible triangles as {args[i + 1].split('/')[-1]}: {n_t}; zero-area triangles {nd1} vs {nd2}; display lists {n_b1} vs {n_b2} bytes")
            i += 2
        elif args[i] == "--anim":
            ci, frame, ref = int(args[i + 1]), float(args[i + 2]), args[i + 3]
            ch = chrs[ci]
            byname = {b["name"]: k for k, b in model["bones"].items()}
            local = dict(rest_local)
            for bn, comps in ch["tracks"].items():
                k = byname[bn]
                b = model["bones"][k]
                vals = [eval_comp(c, frame) if c else None for c in comps]
                s = [vals[j] if vals[j] is not None else b["s"][j] for j in range(3)]
                r = [vals[3 + j] if vals[3 + j] is not None else b["r"][j] for j in range(3)]
                t = [vals[6 + j] if vals[6 + j] is not None else b["t"][j] for j in range(3)]
                local[k] = srt(s, r, t)
            compare(model, pose_objects(model, local, model['shp'].get(ch['name']), frame), ref, f"CHR0 '{ch['name']}' frame {frame}")
            i += 4
        else:
            i += 1
    if ERR:
        print(f"  {len(ERR)} ERRORS")
        for e in ERR[:40]: print("   -", e)
        sys.exit(1)
    print("  OK")


if __name__ == "__main__":
    main()
