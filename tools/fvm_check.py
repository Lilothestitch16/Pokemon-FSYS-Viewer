#!/usr/bin/env python3
"""Checks a 3ds Max interchange file (.fvm) the way fsysview_import.ms uses it.

It reads the file exactly as the MaxScript does, then poses the meshes with
3ds Max Skin modifier math (v = sum w * boneWorld(t) * inverse(boneBind) * v_bind)
and compares the triangles with fsysview's own OBJ export of the same pose.

usage: fvm_check.py model.fvm reference.obj [--anim N --frame F | --rest]
  reference.obj: fsysview export <file> ref.obj [--anim N --frame F | --rest-pose]
Prints OK or the worst deviation. Needs numpy and scipy.
"""
import struct
import sys

import numpy as np
from scipy.spatial import cKDTree


class R:
    def __init__(self, d):
        self.d, self.o = d, 0

    def u8(self):
        v = self.d[self.o]; self.o += 1; return v

    def u16(self):
        v = struct.unpack_from("<H", self.d, self.o)[0]; self.o += 2; return v

    def u32(self):
        v = struct.unpack_from("<I", self.d, self.o)[0]; self.o += 4; return v

    def i32(self):
        v = struct.unpack_from("<i", self.d, self.o)[0]; self.o += 4; return v

    def f(self, n=1):
        v = struct.unpack_from("<%df" % n, self.d, self.o); self.o += 4 * n
        return v if n > 1 else v[0]

    def s(self):
        e = self.d.index(b"\0", self.o); v = self.d[self.o:e].decode("utf-8"); self.o = e + 1; return v


def mat(r):
    """Max matrix3 rows (X, Y, Z, T) -> 4x4 column-vector matrix."""
    v = r.f(12)
    m = np.eye(4)
    for row in range(4):
        m[0:3, row] = v[row * 3:row * 3 + 3]
    return m


def read_fvm(path):
    r = R(open(path, "rb").read())
    if r.d[:4] != b"FVM1":
        sys.exit("not an fvm file")
    r.o = 4
    out = dict(version=r.u32(), name=r.s(), game=r.s())
    out["images"] = [(r.s(), r.s(), r.u8()) for _ in range(r.u32())]
    mats = []
    for _ in range(r.u32()):
        mats.append(dict(name=r.s(), diffuse=r.f(4), ambient=r.f(3), specular=r.f(3), alpha=r.f(), xlu=r.u8(),
                         cutout=r.u8(), unlit=r.u8(), image=r.i32(), wrapS=r.u8(), wrapT=r.u8()))
    out["materials"] = mats
    bones = []
    for _ in range(r.u32()):
        bones.append(dict(name=r.s(), parent=r.i32(), bind=mat(r), rest=mat(r)))
    out["bones"] = bones
    meshes = []
    for _ in range(r.u32()):
        me = dict(name=r.s(), material=r.i32(), owner=r.i32(), hidden=r.u8())
        geo = []
        for _ in range(r.u32()):
            p = r.f(3)
            w = [(r.u16(), r.f()) for _ in range(r.u8())]
            geo.append((p, w))
        me["geo"] = geo
        me["uv"] = [r.f(2) for _ in range(r.u32())]
        me["hasColor"] = r.u8()
        me["color"] = [r.f(4) for _ in range(r.u32())]
        if out["version"] >= 2:
            me["normal"] = [r.f(3) for _ in range(r.u32())]
        tris = []
        for _ in range(r.u32()):
            g = (r.u32(), r.u32(), r.u32()); t = (r.u32(), r.u32(), r.u32())
            tris.append((g, t))
        me["tris"] = tris
        meshes.append(me)
    out["meshes"] = meshes
    anims = []
    nb = len(bones)
    for _ in range(r.u32()):
        name, fps, frames = r.s(), r.f(), r.u32()
        start = r.o
        r.o += frames * nb * 48
        anims.append(dict(name=name, fps=fps, frames=frames, start=start))
    out["anims"] = anims
    out["_r"] = r
    if r.o != len(r.d):
        sys.exit(f"trailing bytes: read {r.o} of {len(r.d)}")
    return out


def anim_frame(fv, a, f):
    r = fv["_r"]
    r.o = a["start"] + f * len(fv["bones"]) * 48
    return [mat(r) for _ in fv["bones"]]


def read_obj(path):
    v, tris = [], []
    for line in open(path):
        if line.startswith("v "):
            v.append([float(x) for x in line.split()[1:4]])
        elif line.startswith("f "):
            tris.append([int(x.split("/")[0]) - 1 for x in line.split()[1:4]])
    v = np.array(v)
    zup = np.stack([v[:, 0], -v[:, 2], v[:, 1]], 1)  # same conversion as the exporter
    return zup[np.array(tris)]


def main():
    fv = read_fvm(sys.argv[1])
    ref = read_obj(sys.argv[2])
    args = sys.argv[3:]
    if "--anim" in args:
        a = fv["anims"][int(args[args.index("--anim") + 1])]
        f = int(float(args[args.index("--frame") + 1]))
        world = anim_frame(fv, a, f)
        label = f"anim {a['name']} frame {f}"
    elif "--rest" in args:
        world = [b["rest"] for b in fv["bones"]]
        label = "rest pose"
    else:
        world = [b["bind"] for b in fv["bones"]]
        label = "bind pose"
    skin = [w @ np.linalg.inv(b["bind"]) for w, b in zip(world, fv["bones"])]
    tris = []
    for me in fv["meshes"]:
        P = []
        for p, ws in me["geo"]:
            q = np.zeros(3)
            for b, w in ws:
                q += w * (skin[b] @ np.array([p[0], p[1], p[2], 1.0]))[:3]
            P.append(q)
        P = np.array(P) if P else np.zeros((0, 3))
        for g, t in me["tris"]:
            tris.append(P[list(g)])
    tris = np.array(tris)
    print(f"{sys.argv[1]}: {len(fv['bones'])} bones, {len(fv['meshes'])} meshes, {len(tris)} triangles, "
          f"{len(fv['materials'])} materials, {len(fv['images'])} textures, {len(fv['anims'])} animations")
    if len(tris) != len(ref):
        sys.exit(f"FAIL triangle count {len(tris)} vs reference {len(ref)}")
    # every triangle must match a reference triangle (as a set of corners)
    key = lambda T: np.sort(T.reshape(len(T), 3, 3).mean(1), 0) if False else T.mean(1)
    tree = cKDTree(key(ref))
    d, idx = tree.query(key(tris), k=4)
    worst = 0.0
    for i, T in enumerate(tris):
        best = 1e9
        for j in idx[i]:
            R_ = ref[j]
            for rot in range(3):
                best = min(best, np.abs(np.roll(R_, rot, 0) - T).max(), np.abs(np.roll(R_[::-1], rot, 0) - T).max())
        worst = max(worst, best)
    scale = np.abs(ref).max()
    print(f"  {label}: worst corner deviation {worst:.5f} (model size {scale:.1f})")
    if worst > 1e-3 * max(1.0, scale):
        sys.exit("FAIL")
    print("  OK")


if __name__ == "__main__":
    main()
