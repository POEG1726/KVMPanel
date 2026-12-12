"""Build the KVMPanel enclosure: printed parts, STL, checks, assembly STEP, 3D viewer.

    python hardware/enclosure/build.py --step PCB2.step [--fast]
                                       [--assembly] [--no-viewer] [--jobs N] [--out build/enclosure]

Without --step only the printed parts are built and exported as STL. With the
JLCEDA STEP export (--step: KVMPanel board PCB2, with the Key board panelled in
as a strip) the boards and screen are placed, every
printed part is checked against them, and the viewer is written (the assembly
STEP too with --assembly).

Speed (all printed parts together take ~2 s; the board side took ~150 s):
- the placed boards (STEP import ~20 s) and their viewer meshes (~40 s) are
  cached in <out>/cache, keyed on the STEP files and the placing / meshing code;
- collision checks run in a process pool and are cached per printed part, so a
  part whose geometry did not change is not checked again;
- the board bounding boxes (~7 s) are cached with the boards;
- the assembly STEP (~25 s) is opt-in (--assembly), written by a pool worker
  while the others check collisions;
- --fast skips the board collision checks.
With warm caches and unchanged parts a full run takes a few seconds; a changed
part costs its own collision check (~1-8 s on 16 workers).
OCCT already runs each boolean multi-threaded (build123d sets SetRunParallel).
"""
import argparse
import hashlib
import inspect
import os
import pickle
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

from build123d import Compound, Location, Rot, export_step, export_stl

import enclosure as E
import export_viewer as V

PRINTED_TOL = 1e-3


def _digest(*items):
    return hashlib.sha1(repr(items).encode()).hexdigest()[:16]


def _stat(p):
    st = os.stat(p)
    return str(Path(p).resolve()), st.st_size, st.st_mtime_ns


def _src(*fns):
    return [inspect.getsource(f) for f in fns]


def boards_key(step):
    return _digest(_stat(step), _src(E.load_boards, E._leaves), E.KEY_X0, E.KEY_DY, E.KEY_L,
                   E.KEY_STRIP_X1, E.Z_AUX_TOP, E.PCB_T, E.AUX_T, E.SCR, E.Z_SCR0, E.Z_SCR1)


def _cached(path, make):
    if path.exists():
        return pickle.loads(path.read_bytes()), True
    obj = make()
    for old in path.parent.glob(path.name.split('_')[0] + '_*.pkl'):
        old.unlink()                     # one generation per kind is enough
    path.write_bytes(pickle.dumps(obj))
    return obj, False


# ---------------------------------------------------------------- pool workers
_W = {}


def _winit(parts_file, boards_file):
    _W['parts'] = pickle.loads(Path(parts_file).read_bytes())
    _W['boards'] = pickle.loads(Path(boards_file).read_bytes()) + E.housings()


def _collide_job(pairs):
    out = []
    for pi, bi in pairs:
        part, board = _W['parts'][pi][1], _W['boards'][bi][1]
        out.append((pi, bi, sum(abs((part & so).volume) for so in board.solids())))
    return out


def _mesh_job(idx):
    return [(i, V.board_mesh(*_W['boards'][i])) for i in idx]


def _centroid_job(idx):
    return [(i, V.centroid(_W['boards'][i][1])) for i in idx]


def _step_job(path):
    shapes = []
    screws = [(f'M3x{E.SCREW_L:g}_{i + 1}', E.screw(x, y)) for i, (x, y) in enumerate(E.AUX_HOLES)]
    for n, s in _W['parts'] + _W['boards'] + screws:
        s = s.moved(Location())
        s.label = n
        shapes.append(s)
    export_step(Compound(children=shapes), path)
    return path


def export_bambu_3mf(parts, path, name, tol=0.01):
    """One object of several parts, each on its own filament, in Bambu Studio's 3MF layout
    (meshes in 3D/Objects, filament per part in Metadata/model_settings.config).
    parts: [(part name, shape, filament number from 1)]. The object is dropped on the
    plate centre of a 256 mm bed. No Application metadata: Bambu Studio 2.8 then reads the
    file as a plain 3MF and still keeps the parts and their filaments; marked as its own
    project without a project_settings.config, its CLI crashes on it."""
    import uuid
    import zipfile
    from xml.sax.saxutils import quoteattr

    def uid(*k):
        return str(uuid.uuid5(uuid.NAMESPACE_URL, '/'.join(map(str, (name,) + k))))

    meshes = [s.tessellate(tol, 0.2) for _, s, _ in parts]
    allv = [v for vs, _ in meshes for v in vs]
    cx = (min(v.X for v in allv) + max(v.X for v in allv)) / 2
    cy = (min(v.Y for v in allv) + max(v.Y for v in allv)) / 2
    z0 = min(v.Z for v in allv)
    objs, comps, cfg_parts = [], [], []
    for i, ((pname, _, fil), (vs, ts)) in enumerate(zip(parts, meshes), 1):
        vx = ''.join(f'<vertex x="{v.X - cx:.4f}" y="{v.Y - cy:.4f}" z="{v.Z - z0:.4f}"/>' for v in vs)
        tx = ''.join(f'<triangle v1="{a}" v2="{b}" v3="{c}"/>' for a, b, c in ts)
        objs.append(f'<object id="{i}" p:UUID="{uid("mesh", i)}" type="model"><mesh>'
                    f'<vertices>{vx}</vertices><triangles>{tx}</triangles></mesh></object>')
        comps.append(f'<component p:path="/3D/Objects/object_1.model" objectid="{i}" '
                     f'p:UUID="{uid("comp", i)}" transform="1 0 0 0 1 0 0 0 1 0 0 0"/>')
        cfg_parts.append(f'<part id="{i}" subtype="normal_part">'
                         f'<metadata key="name" value={quoteattr(pname)}/>'
                         '<metadata key="matrix" value="1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1"/>'
                         f'<metadata key="extruder" value="{fil}"/></part>')
    oid = len(parts) + 1
    ns = ('xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02" '
          'xmlns:BambuStudio="http://schemas.bambulab.com/package/2021" '
          'xmlns:p="http://schemas.microsoft.com/3dmanufacturing/production/2015/06" requiredextensions="p"')
    head = '<?xml version="1.0" encoding="UTF-8"?>\n'
    root = (f'{head}<model unit="millimeter" xml:lang="en-US" {ns}>'
            '<metadata name="BambuStudio:3mfVersion">1</metadata>'
            f'<resources><object id="{oid}" p:UUID="{uid("obj")}" type="model">'
            f'<components>{"".join(comps)}</components></object></resources>'
            f'<build p:UUID="{uid("build")}"><item objectid="{oid}" p:UUID="{uid("item")}" '
            'transform="1 0 0 0 1 0 0 0 1 128 128 0" printable="1"/></build></model>')
    sub = (f'{head}<model unit="millimeter" xml:lang="en-US" {ns}>'
           f'<metadata name="BambuStudio:3mfVersion">1</metadata>'
           f'<resources>{"".join(objs)}</resources><build/></model>')
    cfg = (f'{head}<config><object id="{oid}"><metadata key="name" value={quoteattr(name)}/>'
           f'<metadata key="extruder" value="{parts[0][2]}"/>{"".join(cfg_parts)}</object>'
           '<plate><metadata key="plater_id" value="1"/><metadata key="plater_name" value=""/>'
           '<metadata key="locked" value="false"/><model_instance>'
           f'<metadata key="object_id" value="{oid}"/><metadata key="instance_id" value="0"/>'
           '<metadata key="identify_id" value="1"/></model_instance></plate></config>')
    rel = 'http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel'
    files = {
        '[Content_Types].xml': f'{head}<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
        '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
        '<Default Extension="model" ContentType="application/vnd.ms-package.3dmanufacturing-3dmodel+xml"/>'
        '<Default Extension="config" ContentType="text/xml"/></Types>',
        '_rels/.rels': f'{head}<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        f'<Relationship Target="/3D/3dmodel.model" Id="rel-1" Type="{rel}"/></Relationships>',
        '3D/_rels/3dmodel.model.rels': f'{head}<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
        f'<Relationship Target="/3D/Objects/object_1.model" Id="rel-1" Type="{rel}"/></Relationships>',
        '3D/3dmodel.model': root,
        '3D/Objects/object_1.model': sub,
        'Metadata/model_settings.config': cfg,
    }
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        for n, t in files.items():
            z.writestr(n, t)
    return [(pname, _signed_volume(vs, ts)) for (pname, _, _), (vs, ts) in zip(parts, meshes)]


def _signed_volume(vs, ts):
    return sum(vs[a].dot(vs[b].cross(vs[c])) for a, b, c in ts) / 6


def _box(shape):
    b = shape.bounding_box()
    return b.min.X, b.min.Y, b.min.Z, b.max.X, b.max.Y, b.max.Z


def _overlap(a, b):
    return all(a[i] <= b[i + 3] and b[i] <= a[i + 3] for i in range(3))


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--step')
    ap.add_argument('--out', default='build/enclosure')
    ap.add_argument('--fast', action='store_true', help='skip the board collision checks')
    ap.add_argument('--assembly', action='store_true', help='also write the assembly STEP')
    ap.add_argument('--no-viewer', action='store_true')
    ap.add_argument('--jobs', type=int, default=min(16, os.cpu_count() or 1))
    a = ap.parse_args()
    t0 = time.perf_counter()

    def log(msg):
        print(f'[{time.perf_counter() - t0:5.1f} s] {msg}', flush=True)

    out = Path(a.out)
    cache = out / 'cache'
    cache.mkdir(parents=True, exist_ok=True)

    shell, spc, bez, cov = E.rear_shell(), E.spacer(), E.bezel(), E.aux_cover()
    caps = [E.cap(x, y) for x, y in E.BUTTONS]
    screws = [E.screw(x, y) for x, y in E.AUX_HOLES]
    for n, p in (('rear_shell', shell), ('spacer', spc), ('bezel', bez), ('aux_cover', cov), ('cap', caps[0])):
        bb = p.bounding_box()
        print(f'{n}: valid={p.is_valid} volume={p.volume:.1f} size={bb.size.X:.2f}x{bb.size.Y:.2f}x{bb.size.Z:.2f}')
    parts = [('rear_shell', shell), ('spacer', spc), ('bezel', bez), ('aux_cover', cov)] + \
            [(f'cap{i + 1}', c) for i, c in enumerate(caps)]
    for i, (n1, p1) in enumerate(parts):           # printed parts must not overlap each other
        E.collisions(n1, p1, parts[i + 1:])
    # print orientation: shell on its back, spacer flat, bezel and cover face down, caps flange down
    flip = Rot(180, 0, 0)
    export_stl(shell, str(out / 'rear_shell.stl'))
    export_stl(spc, str(out / 'spacer.stl'))
    export_stl(bez.moved(flip), str(out / 'bezel.stl'))
    export_stl(cov.moved(flip), str(out / 'aux_cover.stl'))
    export_stl(E.cap(), str(out / 'button_cap_x5.stl'))
    # AMS: the cover's rim left of the seam on filament 1 (frame white), the button panel on 2
    rim, panel = E.aux_cover_split(cov)
    vols = export_bambu_3mf([('rim', rim.moved(flip), 1), ('panel', panel.moved(flip), 2)],
                            out / 'aux_cover.3mf', 'aux_cover')
    for (n, v), sh in zip(vols, (rim, panel)):
        assert abs(v - sh.volume) < 0.01 * sh.volume, (n, v, sh.volume)   # closed, normals out
    log('printed parts built, STL written')
    if not a.step:
        return

    bk = boards_key(a.step)
    boards_file = cache / f'boards_{bk}.pkl'
    def load():
        b = E.load_boards(a.step)
        for _, sh in b:
            sh.color = None              # STEP colours do not pickle
        return b
    boards, hit = _cached(boards_file, load)
    # bounding boxes of 257 detailed parts take ~7 s: once, cached with the boards
    board_boxes, _ = _cached(cache / f'boxes_{bk}.pkl', lambda: [_box(o) for _, o in boards])
    # bought parts placed in code (cheap): checked and shown with the boards
    extra = E.housings()
    boards = boards + extra
    board_boxes = board_boxes + [_box(o) for _, o in extra]
    bk = _digest(bk, [_box(o) for _, o in extra])
    log(f'boards {"from cache" if hit else "imported"} ({len(boards)} parts)')

    # viewer meshes of the boards
    mesh_src = _src(V.board_mesh, V.mesh, V.node_name, V.package_key, V.centroid, V._fit,
                    V.plan_instances, V.board_items)
    mesh_file = cache / f'meshes_{_digest(bk, len(boards), mesh_src, E.X_SPLIT, E.Z_SCR0, V.FIT_TOL)}.pkl'
    board_meshes = pickle.loads(mesh_file.read_bytes()) if mesh_file.exists() and not a.no_viewer else None

    # board collisions: per printed part, cached on its geometry
    coll = {}
    pairs = []
    if not a.fast:
        for pi, (n, p) in enumerate(parts):
            f = cache / f'coll-{n}_{_digest(bk, hashlib.sha1(pickle.dumps(p)).hexdigest())}.pkl'
            if f.exists():
                coll[pi] = pickle.loads(f.read_bytes())
                continue
            coll[pi] = (f, {})
            pb = _box(p)
            pairs += [(pi, bi) for bi, ob in enumerate(board_boxes) if _overlap(pb, ob)]

    need_mesh = not a.no_viewer and board_meshes is None
    if pairs or need_mesh or a.assembly:
        parts_file = cache / 'parts.pkl'
        parts_file.write_bytes(pickle.dumps(parts))
        jobs = a.jobs if pairs or need_mesh else 1          # STEP alone needs one worker
        with ProcessPoolExecutor(jobs, initializer=_winit,
                                 initargs=(str(parts_file), str(boards_file))) as ex:
            step_f = None if not a.assembly else ex.submit(_step_job, str(out / 'kvmpanel_enclosure_assembly.step'))
            n_chunks = 4 * a.jobs
            coll_fs = [ex.submit(_collide_job, pairs[k::n_chunks]) for k in range(n_chunks) if pairs[k::n_chunks]]
            names = [n for n, _ in boards]
            if need_mesh:   # centroids first: they decide which parts need a mesh of their own
                cand = V.sharing_candidates(names, board_boxes)
                cent_fs = [ex.submit(_centroid_job, cand[k::n_chunks]) for k in range(n_chunks) if cand[k::n_chunks]]
                plan = V.plan_instances(names, board_boxes, dict(r for f in cent_fs for r in f.result()))
                own = [i for i in range(len(boards)) if i not in plan]
                mesh_fs = [ex.submit(_mesh_job, own[k::n_chunks]) for k in range(n_chunks) if own[k::n_chunks]]
                log(f'{len(own)} meshes for {len(boards)} parts ({len(plan)} share one)')
            for fut in coll_fs:
                for pi, bi, v in fut.result():
                    if v > PRINTED_TOL:
                        coll[pi][1][bi] = v
            log(f'{len(pairs)} collision pairs checked on {jobs} workers')
            if need_mesh:
                got = dict(r for fut in mesh_fs for r in fut.result())
                board_meshes = V.board_items(names, board_boxes, plan, got)
                mesh_file.parent.mkdir(exist_ok=True)
                for old in cache.glob('meshes_*.pkl'):
                    old.unlink()
                mesh_file.write_bytes(pickle.dumps(board_meshes))
                log('board meshes built')
            if step_f:
                step_f.result()
                log('assembly STEP written')
    for pi, (n, _) in enumerate(parts):
        if pi not in coll:
            continue
        c = coll[pi]
        if isinstance(c, tuple):                 # fresh result: name it and cache it
            f, hits = c
            c = [(boards[bi][0], round(v, 4)) for bi, v in sorted(hits.items())]
            f.write_bytes(pickle.dumps(c))
            for old in cache.glob(f'coll-{n}_*.pkl'):
                if old != f:
                    old.unlink()
        print(f'{n}: {"OK" if not c else c}')
    if not a.fast:
        # FPC keep-outs: second fold at the main board's lower edge, run on the back to the plug
        fpc = [('FPC fold 2', E.bx(-100.0, -86.5, -2.0, 0.0, -1.2, E.Z_SCR1)),
               ('FPC on back', E.bx(-100.0, -86.5, -2.0, E.MIPI[1] + 2.0, -1.0, 0.0))]
        E.collisions('rear_shell vs FPC', shell, fpc)
        # screws: free in the shell, the counterbore and the board hole (the cover is the thread)
        aux_pcb = [b for b in boards if b[0] == 'AuxPCB']
        for i, sc in enumerate(screws):
            E.collisions(f'screw{i + 1} vs shell, AuxPCB', sc, [('rear_shell', shell)] + aux_pcb)
        # heatsink: clear of every part on the board (U3 keeps the pad gap), seated on the step
        E.collisions('heatsink vs boards', E.heatsink(), [b for b in boards if not b[0].startswith('HEATSINK')])

    if not a.no_viewer:
        items = V.printed_meshes(shell, spc, bez, cov, caps)
        items += [(f'screws|M3x{E.SCREW_L:g}', V.mesh(sc, 0.03)) for sc in screws]
        log(V.write_viewer(items + board_meshes, out / 'viewer'))
    log('done')


if __name__ == '__main__':
    main()
