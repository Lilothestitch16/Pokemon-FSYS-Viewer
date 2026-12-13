#!/usr/bin/env python3
"""Skins a .glb at one animation frame and compares it with an OBJ export of the same pose.
usage: gltf_pose_check.py model.glb ANIM_INDEX FRAME posed.obj"""
import json, struct, sys
import numpy as np
from scipy.spatial import cKDTree
glb = open(sys.argv[1], 'rb').read()
jl = struct.unpack_from('<I', glb, 12)[0]
J = json.loads(glb[20:20 + jl]); binoff = 20 + jl + 8
def acc(i):
    a = J['accessors'][i]; v = J['bufferViews'][a['bufferView']]
    n = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}[a['type']]
    dt = {5126: '<f4', 5123: '<u2', 5125: '<u4'}[a['componentType']]
    o = binoff + v.get('byteOffset', 0) + a.get('byteOffset', 0)
    return np.frombuffer(glb, dt, a['count'] * n, o).reshape(a['count'], n) if n > 1 else np.frombuffer(glb, dt, a['count'], o)
def quatm(q):
    x, y, z, w = q
    return np.array([[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)], [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)], [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]])
nodes = J['nodes']
TRS = [[np.array(n.get('translation', [0, 0, 0]), float), np.array(n.get('rotation', [0, 0, 0, 1]), float), np.array(n.get('scale', [1, 1, 1]), float)] for n in nodes]
an = J['animations'][int(sys.argv[2])]; frame = int(float(sys.argv[3]))
for ch in an['channels']:
    s = an['samplers'][ch['sampler']]; out = acc(s['output'])
    k = {'translation': 0, 'rotation': 1, 'scale': 2}[ch['target']['path']]
    TRS[ch['target']['node']][k] = np.array(out[frame], float)
parent = {}
for i, n in enumerate(nodes):
    for c in n.get('children', []): parent[c] = i
def local(i):
    t, q, s = TRS[i]; M = np.eye(4); M[:3, :3] = quatm(q / np.linalg.norm(q)) * s; M[:3, 3] = t; return M
W = {}
def world(i):
    if i not in W: W[i] = (world(parent[i]) @ local(i)) if i in parent else local(i)
    return W[i]
skin = J['skins'][0]; ibm = acc(skin['inverseBindMatrices']).reshape(-1, 4, 4).transpose(0, 2, 1)
JM = np.array([world(j) @ ibm[k] for k, j in enumerate(skin['joints'])])
meshes = []
for m in J['meshes']:
    a = m['primitives'][0]['attributes']
    P = acc(a['POSITION']); Jn = acc(a['JOINTS_0']).astype(int); Wt = acc(a['WEIGHTS_0'])
    Ph = np.hstack([P, np.ones((len(P), 1))])
    out = np.zeros((len(P), 3))
    for k in range(4): out += Wt[:, k:k+1] * np.einsum('nij,nj->ni', JM[Jn[:, k]], Ph)[:, :3]
    meshes.append(out)
G = np.vstack(meshes)
O = np.array([list(map(float, l.split()[1:4])) for l in open(sys.argv[4]) if l.startswith('v ')])
d1, _ = cKDTree(O).query(G); size = np.ptp(O, axis=0).max()
print(f"{sys.argv[1].split('/')[-1]} anim {sys.argv[2]} frame {frame}: max deviation {d1.max():.4f} ({100*d1.max()/size:.4f}% of size)")
