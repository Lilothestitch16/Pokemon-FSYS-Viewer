"""Compare fsysview's T-pose OBJ export with a reference COLLADA model:
skeleton (from a bone dump) and vertex positions (nearest-neighbour both ways)."""
import sys, xml.etree.ElementTree as ET
import numpy as np
from scipy.spatial import cKDTree
ns={'c':'http://www.collada.org/2005/11/COLLADASchema'}
dae, obj = sys.argv[1], sys.argv[2]
r=ET.parse(dae).getroot()
pts=[]
geo={g.get('id'):g for g in r.findall('.//c:geometry',ns)}
for c in r.findall('.//c:controller',ns):
    sk=c.find('c:skin',ns)
    B=np.array([float(x) for x in sk.find('c:bind_shape_matrix',ns).text.split()]).reshape(4,4)
    g=geo[sk.get('source')[1:]]
    vin=g.find('.//c:vertices/c:input[@semantic="POSITION"]',ns).get('source')[1:]
    fa=g.find(f'.//c:source[@id="{vin}"]/c:float_array',ns)
    P=np.array([float(x) for x in fa.text.split()]).reshape(-1,3)
    pts.append((B[:3,:3]@P.T).T+B[:3,3])
D=np.vstack(pts)
O=np.array([list(map(float,l.split()[1:4])) for l in open(obj) if l.startswith('v ')])
size=np.ptp(O,axis=0).max()
d1,_=cKDTree(O).query(D); d2,_=cKDTree(D).query(O)
print(f"{dae}: DAE {len(D)} verts, fsysview T-pose {len(O)} verts, model size {size:.1f}")
print(f"  DAE->ours  max {d1.max():.4f}  99.9% {np.percentile(d1,99.9):.4f}  mean {d1.mean():.5f}")
print(f"  ours->DAE  max {d2.max():.4f}  99.9% {np.percentile(d2,99.9):.4f}  mean {d2.mean():.5f}")
