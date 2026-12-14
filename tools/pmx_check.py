"""Reads a PMX 2.0 file completely and checks it.

usage: python3 -I tools/pmx_check.py model.pmx [reference.obj]

Checks: header, every section parsed to the last byte, index ranges, weight
sums, material face counts, parents before children, morph targets; with an
OBJ export of the same pose, compares the vertex positions (z mirrored, file
order, PMX holds the meshes opaque first so the comparison is by nearest
point)."""
import struct, sys
import numpy as np

path = sys.argv[1]
b = open(path, 'rb').read()
o = 0


def rd(fmt):
    global o
    v = struct.unpack_from('<' + fmt, b, o)
    o += struct.calcsize('<' + fmt)
    return v if len(v) > 1 else v[0]


assert b[:4] == b'PMX ', b[:4]
o = 4
ver = rd('f')
n = rd('B')
g = list(rd(f'{n}B'))
enc, addUV, VI, TI, MI, BI, MO, RI = g[:8]
assert ver == 2.0 and enc in (0, 1)


def text():
    ln = rd('i')
    global o
    s = b[o:o + ln].decode('utf-16-le' if enc == 0 else 'utf-8')
    o += ln
    return s


def sidx(size):
    return rd({1: 'b', 2: 'h', 4: 'i'}[size])


def vidx(size):
    return rd({1: 'B', 2: 'H', 4: 'i'}[size])


name, name_en, comment, comment_en = text(), text(), text(), text()
nv = rd('i')
pos = np.zeros((nv, 3))
nrms = np.zeros((nv, 3))
wsum_bad = 0
nb_ref = []
for i in range(nv):
    pos[i] = rd('3f')
    nrm = rd('3f')
    nrms[i] = nrm
    assert abs(np.linalg.norm(nrm) - 1) < 1e-3 or np.linalg.norm(nrm) == 0, nrm
    rd('2f')
    for _ in range(addUV):
        rd('4f')
    t = rd('B')
    if t == 0:
        nb_ref.append(sidx(BI))
    elif t == 1:
        nb_ref += [sidx(BI), sidx(BI)]
        w = rd('f')
        wsum_bad += not (0 <= w <= 1)
    elif t == 2:
        nb_ref += [sidx(BI) for _ in range(4)]
        w = rd('4f')
        wsum_bad += abs(sum(w) - 1) > 1e-4
    else:
        raise SystemExit(f'weight type {t} not written by fsysview')
    rd('f')
nf = rd('i')
faces = [vidx(VI) for _ in range(nf)]
assert nf % 3 == 0 and max(faces) < nv
nt = rd('i')
texs = [text() for _ in range(nt)]
nm = rd('i')
face_total = 0
mats = []
for _ in range(nm):
    mn, men = text(), text()
    rd('4f'); rd('3f'); rd('f'); rd('3f'); rd('B'); rd('4f'); rd('f')
    ti, si = sidx(TI), sidx(TI)
    assert -1 <= ti < nt and -1 <= si < nt
    rd('B')
    shared = rd('B')
    if shared:
        rd('B')
    else:
        assert -1 <= sidx(TI) < nt
    memo = text()
    fc = rd('i')
    face_total += fc
    mats.append((mn, fc, memo))
assert face_total == nf, (face_total, nf)
nbones = rd('i')
for i in range(nbones):
    text(); text(); rd('3f')
    parent = sidx(BI)
    assert parent < i, f'bone {i} parent {parent}'
    rd('i')
    fl = rd('H')
    if fl & 1:
        assert -1 <= sidx(BI) < nbones
    else:
        rd('3f')
    if fl & 0x300:
        sidx(BI); rd('f')
    if fl & 0x400:
        rd('3f')
    if fl & 0x800:
        rd('3f'); rd('3f')
    if fl & 0x2000:
        rd('i')
    if fl & 0x20:
        raise SystemExit('IK not written by fsysview')
assert all(-1 <= x < nbones for x in nb_ref)
nmo = rd('i')
morph_names = []
for _ in range(nmo):
    mn = text(); text(); rd('B')
    t = rd('B')
    cnt = rd('i')
    for _ in range(cnt):
        if t == 1:
            assert vidx(VI) < nv; rd('3f')
        elif t == 8:
            assert -1 <= sidx(MI) < nm; rd('B'); rd('4f'); rd('3f'); rd('f'); rd('3f'); rd('4f'); rd('f'); rd('4f'); rd('4f'); rd('4f')
        else:
            raise SystemExit(f'morph type {t}')
    morph_names.append(mn)
nd = rd('i')
for _ in range(nd):
    text(); text(); rd('B')
    for _ in range(rd('i')):
        t = rd('B')
        assert (sidx(BI) < nbones) if t == 0 else (sidx(MO) < nmo)
assert rd('i') == 0 and rd('i') == 0
assert o == len(b), (o, len(b))
print(f'{path}: "{name}" {nv} vertices, {nf // 3} triangles, {nt} textures, {nm} materials, {nbones} bones, '
      f'{nmo} morphs, {nd} display frames; additional UVs {addUV}; bad weight sums {wsum_bad}; parsed {o} / {len(b)} bytes')
F = np.array(faces).reshape(-1, 3)
fn = np.cross(pos[F[:, 1]] - pos[F[:, 0]], pos[F[:, 2]] - pos[F[:, 0]])
agree = np.einsum('ij,ij->i', fn, nrms[F].sum(axis=1)) > 0
print(f'  winding: {agree.mean() * 100:.1f}% of the triangles are clockwise-front (Direct3D) with their vertex normals')
if len(sys.argv) > 2:
    from scipy.spatial import cKDTree
    O = np.array([list(map(float, l.split()[1:4])) for l in open(sys.argv[2]) if l.startswith('v ')])
    O[:, 2] = -O[:, 2]
    d1, _ = cKDTree(O).query(pos)
    d2, _ = cKDTree(pos).query(O)
    print(f'  vs OBJ (z mirrored): max {max(d1.max(), d2.max()):.6f}')
