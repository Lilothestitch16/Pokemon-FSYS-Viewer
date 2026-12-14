"""Checks a COLLADA file written by fsysview.

usage: python3 -I tools/dae_check.py model.dae reference.obj [frame]

 * loads it with pycollada (if installed) to catch structural errors;
 * skins every mesh itself (joint world matrices from the node hierarchy, or
   from the animation at <frame>, x inverse bind x weights) and compares the
   vertices with an OBJ export of the same pose (fsysview export ... .obj),
   vertex for vertex in file order."""
import sys, xml.etree.ElementTree as ET
import numpy as np

NS = {'c': 'http://www.collada.org/2005/11/COLLADASchema'}
dae, obj = sys.argv[1], sys.argv[2]
frame = int(sys.argv[3]) if len(sys.argv) > 3 else None

try:
    import collada
    d = collada.Collada(dae, ignore=[collada.common.DaeUnsupportedError])
    print(f"pycollada: {len(d.geometries)} geometries, {len(d.controllers)} controllers, "
          f"{len(d.materials)} materials, {len(d.images)} images, {len(d.animations)} animations")
except ImportError:
    print("pycollada not installed: structural load skipped")

r = ET.parse(dae).getroot()


def arr(src_id):
    s = r.find(f".//c:source[@id='{src_id}']", NS)
    return np.array([float(x) for x in s.find('c:float_array', NS).text.split()])


# animation output per joint id (frame f)
anim = {}
if frame is not None:
    for ch in r.findall('.//c:channel', NS):
        target = ch.get('target').split('/')[0]
        smp = r.find(f".//c:sampler[@id='{ch.get('source')[1:]}']", NS)
        out = smp.find("c:input[@semantic='OUTPUT']", NS).get('source')[1:]
        anim[target] = arr(out).reshape(-1, 4, 4)[frame]

world = {}


def walk(n, P):
    M = np.array([float(x) for x in n.find('c:matrix', NS).text.split()]).reshape(4, 4) if n.find('c:matrix', NS) is not None else np.eye(4)
    if n.get('id') in anim:
        M = anim[n.get('id')]
    W = P @ M
    if n.get('type') == 'JOINT':
        world[n.get('sid')] = W
    for c in n.findall('c:node', NS):
        walk(c, W)


for n in r.find('.//c:visual_scene', NS).findall('c:node', NS):
    walk(n, np.eye(4))

pts = []
for node in r.find('.//c:visual_scene', NS).findall('c:node', NS):
    ic = node.find('c:instance_controller', NS)
    if ic is None:
        continue
    ctrl = r.find(f".//c:controller[@id='{ic.get('url')[1:]}']", NS)
    sk = ctrl.find('c:skin', NS)
    geo = r.find(f".//c:geometry[@id='{sk.get('source')[1:]}']", NS)
    vin = geo.find('.//c:vertices/c:input[@semantic="POSITION"]', NS).get('source')[1:]
    P = arr(vin).reshape(-1, 3)
    B = np.array([float(x) for x in sk.find('c:bind_shape_matrix', NS).text.split()]).reshape(4, 4)
    jsrc = sk.find("c:joints/c:input[@semantic='JOINT']", NS).get('source')[1:]
    names = r.find(f".//c:source[@id='{jsrc}']/c:Name_array", NS).text.split()
    ibm = arr(sk.find("c:joints/c:input[@semantic='INV_BIND_MATRIX']", NS).get('source')[1:]).reshape(-1, 4, 4)
    vw = sk.find('c:vertex_weights', NS)
    wts = arr(vw.find("c:input[@semantic='WEIGHT']", NS).get('source')[1:])
    vc = [int(x) for x in vw.find('c:vcount', NS).text.split()]
    v = [int(x) for x in vw.find('c:v', NS).text.split()]
    assert len(vc) == len(P), (len(vc), len(P))
    k = 0
    for i, p in enumerate(P):
        acc = np.zeros(4)
        hp = B @ np.append(p, 1)
        tw = 0
        for _ in range(vc[i]):
            j, wi = v[k], v[k + 1]
            k += 2
            acc += wts[wi] * (world[names[j]] @ ibm[j] @ hp)
            tw += wts[wi]
        assert abs(tw - 1) < 1e-4, tw
        pts.append(acc[:3])
D = np.array(pts)
O = np.array([list(map(float, l.split()[1:4])) for l in open(obj) if l.startswith('v ')])
print(f"{dae}: {len(D)} skinned vertices, OBJ {len(O)}")
if len(D) == len(O):
    d = np.abs(D - O).max(axis=1)
    print(f"  max |dae - obj| {d.max():.6f}  mean {d.mean():.7f}  (model size {np.ptp(O, axis=0).max():.1f})")
