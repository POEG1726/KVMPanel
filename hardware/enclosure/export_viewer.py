"""Meshes and the compact GLB for viewer.html; build.py drives it.

Node names are "group|label". Groups: shell, spacer, screen, bezel, cover, caps,
main, aux. Small parts (passives, ICs) become their bounding boxes; connectors,
switches, mics, the boards and the printed parts keep their real shape.
"""
import base64
import json
import shutil
import struct
from pathlib import Path

import numpy as np
from OCP.BRepTools import BRepTools

import enclosure as E

DETAILED = ('RJ45', 'HDMI', 'USB', 'TF-', 'CONN', 'SW-', 'MIC', 'PCB')


def mesh(shape, tol, ang=0.5):
    # drop any finer triangulation an STL export left on the shape, so the
    # viewer mesh depends only on tol
    BRepTools.Clean_s(shape.wrapped)
    verts, tris = shape.tessellate(tol, ang)
    v = np.array([(p.X, p.Y, p.Z) for p in verts], np.float32)
    return v, np.array(tris, np.uint32).reshape(-1)


def box_mesh(shape):
    b = shape.bounding_box()
    x0, y0, z0, x1, y1, z1 = b.min.X, b.min.Y, b.min.Z, b.max.X, b.max.Y, b.max.Z
    v = np.array([(x, y, z) for z in (z0, z1) for y in (y0, y1) for x in (x0, x1)], np.float32)
    f = [0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
         2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5]
    return v, np.array(f, np.uint32)


def board_mesh(n, s):
    """One placed board part -> ("group|label", (verts, indices))."""
    if n == 'Screen':
        return 'screen|Screen', mesh(s, 0.1)
    grp = 'aux' if n == 'AuxPCB' or s.bounding_box().center().X > E.X_SPLIT else 'main'
    label = n.split('~')[0]
    if grp == 'main' and s.bounding_box().max.Z > E.Z_SCR0 - 0.2:
        # pins and RJ45 posts through the top copper are cut below the spacer
        s = s & E.bx(-200, 200, -200, 200, -50, E.Z_SCR0 - 0.2)
    m = mesh(s, 0.08) if any(k in n for k in DETAILED) else box_mesh(s)
    return f'{grp}|{label}', m


def printed_meshes(shell, spacer, bezel, cover, caps):
    items = [('shell|shell', mesh(shell, 0.05)), ('spacer|spacer', mesh(spacer, 0.05)),
             ('bezel|bezel', mesh(bezel, 0.05))]
    # the cover splits at the seam so the rim left of it can take the frame colour
    sx = E.X_SPLIT + E.SEAM['rim'] + E.SEAM['w'] / 2
    left = E.bx(E.X_SPLIT - 1, sx, -100, 100, -50, 50)
    items.append(('cover|cover_rim', mesh(cover & left, 0.05)))
    items.append(('cover|cover', mesh(cover - left, 0.05)))
    items += [(f'caps|cap{i + 1}', mesh(c, 0.05)) for i, c in enumerate(caps)]
    return items


def write_glb(items, path):
    blob, views, accs, meshes, nodes = bytearray(), [], [], [], []
    for name, (v, idx) in items:
        for arr, target, kind in ((v, 34962, 'VEC3'), (idx, 34963, 'SCALAR')):
            while len(blob) % 4:
                blob.append(0)
            views.append(dict(buffer=0, byteOffset=len(blob), byteLength=arr.nbytes, target=target))
            blob += arr.tobytes()
            a = dict(bufferView=len(views) - 1, count=int(arr.size if kind == 'SCALAR' else len(arr)),
                     componentType=5125 if kind == 'SCALAR' else 5126, type=kind)
            if kind == 'VEC3':
                a['min'], a['max'] = v.min(0).tolist(), v.max(0).tolist()
            accs.append(a)
        meshes.append(dict(primitives=[dict(attributes=dict(POSITION=len(accs) - 2), indices=len(accs) - 1)]))
        nodes.append(dict(name=name, mesh=len(meshes) - 1))
    gltf = dict(asset=dict(version='2.0', generator='KVMPanel export_viewer'),
                scene=0, scenes=[dict(nodes=list(range(len(nodes))))], nodes=nodes,
                meshes=meshes, accessors=accs, bufferViews=views,
                buffers=[dict(byteLength=len(blob))])
    js = json.dumps(gltf, separators=(',', ':')).encode()
    js += b' ' * (-len(js) % 4)
    blob += b'\0' * (-len(blob) % 4)
    with open(path, 'wb') as f:
        f.write(struct.pack('<III', 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(blob)))
        f.write(struct.pack('<II', len(js), 0x4E4F534A) + js)
        f.write(struct.pack('<II', len(blob), 0x004E4942) + blob)


def write_viewer(items, out):
    """model.glb, model.json (the same bytes as base64: artifact hosting serves
    .json but not .glb) and index.html in out."""
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    glb = out / 'model.glb'
    write_glb(items, glb)
    (out / 'model.json').write_text(json.dumps(
        dict(format='glb-base64', data=base64.b64encode(glb.read_bytes()).decode())))
    shutil.copy(Path(__file__).with_name('viewer.html'), out / 'index.html')
    tris = sum(len(i[1][1]) // 3 for i in items)
    return f'{len(items)} nodes, {tris} triangles, {glb.stat().st_size / 1e6:.2f} MB -> {out}'
