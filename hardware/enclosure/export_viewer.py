"""Meshes and the compact GLB for viewer.html; build.py drives it.

Node names are "group|label". Groups: shell, spacer, screen, bezel, cover, caps,
screws, main, aux. Every part keeps its exported shape; main-board parts are cut
just below the spacer, as the pins are trimmed in assembly.

Parts of one package share one mesh: chip resistors, capacitors and inductors by
size (all 0402 alike, all 0603 alike), the rest by package type (SOT-23-3,
SOD-323, IND-SMD ...). The most common exported model of a package is meshed
once; every other part of it is a glTF node pointing at that mesh, turned by one
of the 24 axis-aligned rotations that best matches its bounding box and surface
centroid, centred on its own box and seated on the board face. A part that fits
no mesh of its package within FIT_TOL gets its own.
"""
import base64
import gzip
import itertools
import json
import re
import shutil
import struct
from collections import Counter
from pathlib import Path

import numpy as np
from OCP.BRepGProp import BRepGProp
from OCP.BRepTools import BRepTools
from OCP.GProp import GProp_GProps

import enclosure as E


def mesh(shape, tol, ang=0.5):
    # drop any finer triangulation an STL export left on the shape, so the
    # viewer mesh depends only on tol
    BRepTools.Clean_s(shape.wrapped)
    verts, tris = shape.tessellate(tol, ang)
    v = np.array([(p.X, p.Y, p.Z) for p in verts], np.float32)
    return v, np.array(tris, np.uint32).reshape(-1)


CLIP_Z = E.Z_SCR0 - 0.2          # main-board parts are cut here (pins trimmed)
FIT_TOL = 0.6                     # mm, summed box size error to share a mesh
CHIP = re.compile(r'^[RCL](0201|0402|0603|0805|1206|1210)')
PKG = re.compile(r'^[A-Z]+(?:-SMD|-TH)?(?:-\d+(?:-\d+)?)?')
_AXIS = [r for r in (np.diag(s)[list(p)] for p in itertools.permutations(range(3))
                     for s in itertools.product((1, -1), repeat=3))
         if round(np.linalg.det(r)) == 1]
_RZ45 = np.array([[1, -1, 0], [1, 1, 0], [0, 0, 2 ** 0.5]]) / 2 ** 0.5
ROTS = _AXIS + [_RZ45 @ r for r in _AXIS]       # parts may also sit at 45 deg on the board


def node_name(n, box):
    """("group|label") of a placed board part from its name and (min, max) box."""
    if n == 'Screen':
        return 'screen|Screen'
    grp = 'aux' if n == 'AuxPCB' or (box[0] + box[3]) / 2 > E.X_SPLIT else 'main'
    return f'{grp}|{n.split("~")[0]}'


def package_key(n, box):
    """Key of the parts that may share a mesh, or None for a part meshed alone
    (PCBs, screen, cables, and main-board parts cut at the spacer)."""
    if '~' not in n or (node_name(n, box).startswith('main') and box[5] > CLIP_Z):
        return None
    model = n.split('~')[1]
    m = CHIP.match(model)
    return 'chip' + m.group(1) if m else PKG.match(model).group(0)


def centroid(s):
    """Surface centroid: robust on the exported shells, which are not all closed."""
    p = GProp_GProps()
    BRepGProp.SurfaceProperties_s(s.wrapped, p)
    c = p.CentreOfMass()
    return c.X(), c.Y(), c.Z()


def sharing_candidates(names, boxes):
    """Indices whose centroid plan_instances needs: packages with two or more parts."""
    keys = [package_key(n, b) for n, b in zip(names, boxes)]
    count = Counter(k for k in keys if k)
    return [i for i, k in enumerate(keys) if k and count[k] > 1]


def _fit(rep, inst):
    """Best rotation taking rep's part onto inst's, or None. Both (box, centroid).
    A box of size d turned by r spans |r| d, for any rotation."""
    (rb, rc), (ib, ic) = rep, inst
    rlo, rhi, ilo, ihi = (np.array(v) for v in (rb[:3], rb[3:], ib[:3], ib[3:]))
    rd, idm, rmid = rhi - rlo, ihi - ilo, (rlo + rhi) / 2
    ro, io = np.array(rc) - rmid, np.array(ic) - (ilo + ihi) / 2
    best = None
    for r in ROTS:
        err = np.abs(np.abs(r) @ rd - idm).sum()
        if err <= FIT_TOL:
            score = err + 2 * np.abs(r @ ro - io).sum()
            if best is None or score < best[0]:
                best = (score, r)
    if best is None:
        return None
    r = best[1]
    lo, hi = r @ rmid - np.abs(r) @ rd / 2, r @ rmid + np.abs(r) @ rd / 2
    t = (ilo + ihi) / 2 - (lo + hi) / 2
    # seat on the board face: main board z 0..PCB_T, Key board just below the view origin
    mid = E.PCB_T / 2 if (ilo[0] + ihi[0]) / 2 <= E.X_SPLIT else (E.Z_AUX_TOP + E.Z_AUX_BOT) / 2
    t[2] = ilo[2] - lo[2] if (ilo[2] + ihi[2]) / 2 > mid else ihi[2] - hi[2]
    m = np.eye(4)
    m[:3, :3], m[:3, 3] = r, t
    return best[0], m.T.reshape(-1).tolist()      # glTF matrices are column-major


def plan_instances(names, boxes, cents):
    """{instance index: (mesh owner index, glTF matrix)}; cents maps index -> centroid."""
    model = {i: names[i].split('~')[1] for i in cents}
    count = Counter(model.values())
    groups = {}
    for i in sorted(cents, key=lambda i: (-count[model[i]], i)):   # most common model first
        groups.setdefault(package_key(names[i], boxes[i]), []).append(i)
    plan = {}
    for members in groups.values():
        reps = []
        for i in members:
            fits = [(f, j) for j in reps if (f := _fit((boxes[j], cents[j]), (boxes[i], cents[i])))]
            if fits:
                (_, m), j = min(fits, key=lambda x: x[0][0])
                plan[i] = (j, m)
            else:
                reps.append(i)
    return plan


def board_mesh(n, s):
    """Mesh of one placed board part, main-board parts cut below the spacer."""
    if n == 'Screen':
        return mesh(s, 0.1)
    if node_name(n, (*s.bounding_box().min, *s.bounding_box().max)).startswith('main') \
            and s.bounding_box().max.Z > CLIP_Z:
        # pins and RJ45 posts through the top copper are cut below the spacer
        s = s & E.bx(-200, 200, -200, 200, -50, CLIP_Z)
    return mesh(s, 0.05)


def board_items(names, boxes, plan, meshes):
    """Viewer items: (name, (verts, indices)) for meshed parts and
    (name, {'geo': owner's arrays, 'matrix': [16]}) for parts sharing a mesh."""
    out = []
    for i, n in enumerate(names):
        j, m = plan.get(i, (i, None))
        out.append((node_name(n, boxes[i]), meshes[i] if m is None else dict(geo=meshes[j], matrix=m)))
    return out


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
    """items: (name, (verts, indices)) or (name, {'geo': (verts, indices), 'matrix': [16]});
    items with the same arrays object share one glTF mesh."""
    blob, views, accs, meshes, nodes, mesh_of = bytearray(), [], [], [], [], {}
    for name, p in items:
        geo, mat = (p['geo'], p['matrix']) if isinstance(p, dict) else (p, None)
        node = dict(name=name) if mat is None else dict(name=name, matrix=mat)
        if id(geo) in mesh_of:
            nodes.append(dict(node, mesh=mesh_of[id(geo)]))
            continue
        v, idx = geo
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
        mesh_of[id(geo)] = len(meshes) - 1
        nodes.append(dict(node, mesh=len(meshes) - 1))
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
    """model.glb, model.json (the GLB gzipped, as base64: artifact hosting serves
    .json but not .glb) and index.html in out."""
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    glb = out / 'model.glb'
    write_glb(items, glb)
    gz = gzip.compress(glb.read_bytes(), 9, mtime=0)
    (out / 'model.json').write_text(json.dumps(
        dict(format='glb-gzip-base64', data=base64.b64encode(gz).decode())))
    shutil.copy(Path(__file__).with_name('viewer.html'), out / 'index.html')
    geos = [p['geo'] if isinstance(p, dict) else p for _, p in items]
    shown = sum(len(g[1]) // 3 for g in geos)
    stored = sum(len(g[1]) // 3 for g in {id(g): g for g in geos}.values())
    return (f'{len(items)} nodes, {shown} triangles shown, {stored} stored, '
            f'GLB {glb.stat().st_size / 1e6:.2f} MB, gzip {len(gz) / 1e6:.2f} MB -> {out}')
