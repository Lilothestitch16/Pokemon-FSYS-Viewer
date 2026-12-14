"""Checks SMD files written by fsysview.

usage: python3 -I tools/smd_check.py reference.smd pose.obj [animation.smd frame] [--y-up]

Parses the reference SMD (nodes, skeleton, triangles), checks the weights and
indices, then skins the triangle vertices itself: the bind skeleton is the
reference's time 0, the posed skeleton is the animation SMD's frame (or the
reference again), Euler XYZ (R = Rz Ry Rx). The result is compared with an OBJ
export of the same pose, by nearest point (SMD has no shared vertex list)."""
import sys
import numpy as np
from scipy.spatial import cKDTree

args = [a for a in sys.argv[1:] if not a.startswith('--')]
yup = '--y-up' in sys.argv
ref, obj = args[0], args[1]
anim = args[2] if len(args) > 2 else None
frame = int(args[3]) if len(args) > 3 else 0


def sections(path):
    out, cur, name = {}, None, None
    for line in open(path):
        t = line.strip()
        if not t:
            continue
        if name is None:
            if t in ('nodes', 'skeleton', 'triangles', 'vertexanimation'):
                name, cur = t, []
            elif t.startswith('version'):
                assert t == 'version 1', t
            continue
        if t == 'end':
            out[name], name = cur, None
            continue
        cur.append(t)
    assert name is None, f'{path}: section {name} not ended'
    return out


def frames(skel):
    fr, cur = {}, None
    for t in skel:
        if t.startswith('time '):
            cur = int(t.split()[1]); fr[cur] = {}
        else:
            v = t.split()
            fr[cur][int(v[0])] = list(map(float, v[1:7]))
    return fr


def rot(rx, ry, rz):
    cx, sx, cy, sy, cz, sz = np.cos(rx), np.sin(rx), np.cos(ry), np.sin(ry), np.cos(rz), np.sin(rz)
    Rx = np.array([[1, 0, 0], [0, cx, -sx], [0, sx, cx]])
    Ry = np.array([[cy, 0, sy], [0, 1, 0], [-sy, 0, cy]])
    Rz = np.array([[cz, -sz, 0], [sz, cz, 0], [0, 0, 1]])
    return Rz @ Ry @ Rx


def worlds(nodes, fr):
    W = {}
    for i, par in nodes:
        M = np.eye(4)
        px, py, pz, rx, ry, rz = fr[i]
        M[:3, :3] = rot(rx, ry, rz)
        M[:3, 3] = [px, py, pz]
        W[i] = W[par] @ M if par >= 0 else M
    return W


R = sections(ref)
nodes = []
for t in R['nodes']:
    i = int(t.split()[0]); par = int(t.rsplit(None, 1)[1]); nodes.append((i, par))
    assert par < i, f'node {i} parent {par} comes later'
bind = worlds(nodes, frames(R['skeleton'])[0])
pose = bind
if anim:
    A = sections(anim)
    assert [t for t in A['nodes']] == R['nodes'], 'animation nodes differ from the reference'
    fa = frames(A['skeleton'])
    assert sorted(fa) == list(range(len(fa))), 'frames not continuous'
    assert all(len(f) == len(nodes) for f in fa.values()), 'a frame misses bones'
    pose = worlds(nodes, fa[frame])
skin = {i: pose[i] @ np.linalg.inv(bind[i]) for i, _ in nodes}

tri = R['triangles']
assert len(tri) % 4 == 0
pts, bad = [], 0
mats = set()
for k in range(0, len(tri), 4):
    mats.add(tri[k])
    for line in tri[k + 1:k + 4]:
        v = line.split()
        p = np.array(list(map(float, v[1:4])) + [1.0])
        n = int(v[9]) if len(v) > 9 else 0
        links = [(int(v[10 + 2 * j]), float(v[11 + 2 * j])) for j in range(n)]
        if not links:
            links = [(int(v[0]), 1.0)]
        if abs(sum(w for _, w in links) - 1) > 1e-4:
            bad += 1
        q = sum(w * (skin[b] @ p) for b, w in links)
        pts.append(q[:3])
P = np.array(pts)
if not yup:
    P = np.stack([P[:, 0], P[:, 2], -P[:, 1]], 1)  # Z-up back to the game's Y-up
O = np.array([list(map(float, l.split()[1:4])) for l in open(obj) if l.startswith('v ')])
d1, _ = cKDTree(O).query(P)
d2, _ = cKDTree(P).query(O)
print(f'{ref}: {len(nodes)} bones, {len(tri) // 4} triangles, {len(mats)} materials, weight sums off: {bad}')
print(f'  {"frame " + str(frame) + " of " + anim if anim else "bind pose"}: max distance to the OBJ {max(d1.max(), d2.max()):.6f} '
      f'(model size {np.ptp(O, axis=0).max():.1f})')
