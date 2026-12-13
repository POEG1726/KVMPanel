"""Studio renders of the enclosure with a dashboard frame on the screen. Blender drives it.

    blender -b --factory-startup -P hardware/enclosure/render.py -- [--views hero,front,back,exploded]
        [--glb build/enclosure/viewer/model.glb] [--out build/render/out] [--samples 256]
        [--screens build/dashboard-design/shots] [--size 2400x1500] [--cpu]

Input is the viewer GLB from build.py (node names "group|label", millimetres). The scene is scaled
to metres so lights and depth of field behave physically. Colours follow viewer.html (its PAINT
table and partColor rules). Cycles renders on the GPU through OptiX when there is one; --cpu uses
every core instead.
"""
import math
import re
import sys
from pathlib import Path

import bpy
from mathutils import Vector

ROOT = Path(__file__).resolve().parents[2]
SCREEN = (-100.0, 27.0, -6.0, 64.0)       # screen x0, x1, z0, z1 in mm (screen|Screen bounding box)
SCREEN_Y = -3.5                           # front face of the screen, mm; the front of the case faces -Y
CENTRE = Vector((-26.2, 0.0, 29.0)) / 1000

VIEWS = {
    # name: camera location relative to the centre (m), lens (mm), screen image, explode
    'hero': ((-0.20, -0.36, 0.17), 62, 'home-l.png', False),
    'front': ((0.0, -0.45, 0.05), 70, 'ai-l.png', False),
    'back': ((0.22, 0.34, 0.24), 62, None, False),
    'exploded': ((-0.30, -0.36, 0.20), 52, 'media-l.png', True),
}
# Exploded offsets along Y (m): negative moves toward the viewer.
EXPLODE = {'caps': -0.085, 'cover': -0.065, 'bezel': -0.070, 'screen': -0.048, 'spacer': -0.026,
           'aux': -0.040, 'main': 0.0, 'screws': 0.030, 'shell': 0.045}


def args():
    argv = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
    opts = {'views': 'hero,front,back,exploded', 'glb': 'build/enclosure/viewer/model.glb',
            'out': 'build/render/out', 'samples': '256', 'screens': 'build/dashboard-design/shots',
            'size': '2400x1500', 'cpu': False}
    i = 0
    while i < len(argv):
        key = argv[i].lstrip('-')
        if key == 'cpu':
            opts['cpu'] = True
            i += 1
        else:
            opts[key] = argv[i + 1]
            i += 2
    return opts


def material(name, color, rough, metal=0.0, coat=0.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    p = m.node_tree.nodes['Principled BSDF']
    p.inputs['Base Color'].default_value = (*color, 1)
    p.inputs['Roughness'].default_value = rough
    p.inputs['Metallic'].default_value = metal
    p.inputs['Coat Weight'].default_value = coat
    return m


def screen_material(image):
    m = bpy.data.materials.new('screen_image')
    m.use_nodes = True
    nt = m.node_tree
    p = nt.nodes['Principled BSDF']
    p.inputs['Base Color'].default_value = (0, 0, 0, 1)
    p.inputs['Roughness'].default_value = 0.06
    p.inputs['Emission Strength'].default_value = 1.6
    tex = nt.nodes.new('ShaderNodeTexImage')
    tex.image = bpy.data.images.load(str(image))
    tex.extension = 'EXTEND'
    nt.links.new(tex.outputs['Color'], p.inputs['Emission Color'])
    return m


def bezel_opening():
    """The visible window: cast from the screen centre outward, just in front of the screen face."""
    scene = bpy.context.scene
    depsgraph = bpy.context.evaluated_depsgraph_get()
    x0, x1, z0, z1 = SCREEN
    c = Vector(((x0 + x1) / 2000, (SCREEN_Y - 0.6) / 1000, (z0 + z1) / 2000))
    found = []
    for d in (Vector((-1, 0, 0)), Vector((1, 0, 0)), Vector((0, 0, -1)), Vector((0, 0, 1))):
        hit, loc, *_ = scene.ray_cast(depsgraph, c, d, distance=0.2)
        found.append(loc if hit else None)
    l, r, b, t = found
    return (l.x * 1000 if l else x0, r.x * 1000 if r else x1, b.z * 1000 if b else z0, t.z * 1000 if t else z1)


def screen_plane(image, opening):
    x0, x1, z0, z1 = opening
    w, h = (x1 - x0) / 1000, (z1 - z0) / 1000
    bpy.ops.mesh.primitive_plane_add(size=1)
    plane = bpy.context.object
    plane.name = 'screen_image'
    plane.scale = (w, h, 1)
    plane.rotation_euler = (math.pi / 2, 0, 0)  # normal toward -Y
    plane.location = ((x0 + x1) / 2000, SCREEN_Y / 1000 - 0.00002, (z0 + z1) / 2000)
    # Fill the window with the 16:9 frame, cropping the longer direction evenly.
    img = bpy.data.images.load(str(image), check_existing=True)
    ratio = (h / w) * (img.size[0] / img.size[1])
    cu, cv = (1.0, ratio) if ratio <= 1 else (1 / ratio, 1.0)
    for loop in plane.data.uv_layers.active.data:
        u, v = loop.uv
        loop.uv = (0.5 + (u - 0.5) * cu, 0.5 + (v - 0.5) * cv)
    plane.data.materials.append(screen_material(image))
    return plane


def srgb(hexcode):
    """'#rrggbb' to linear RGB, as Blender's base colour expects."""
    def lin(c):
        return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
    return tuple(lin(int(hexcode[i:i + 2], 16) / 255) for i in (1, 3, 5))


def viewer_paint():
    """Printed-part colours from viewer.html's PAINT table, so renders follow the viewer's defaults."""
    html = (ROOT / 'hardware/enclosure/viewer.html').read_text(encoding='utf-8')
    return dict(re.findall(r"\{k:'(\w+)', n:'[^']*', c:'(#[0-9a-fA-F]{6})', hit:", html))


def part_colour(group, label, paint):
    """(hex, metallic, roughness), mirroring partColor() in viewer.html."""
    if group == 'screws':
        return '#a9aeb4', 0.9, 0.3
    if label.startswith('HOUSING'):
        return '#1c1c1e', 0.0, 0.6
    if label.startswith('CABLE'):
        return '#3d6fd1', 0.0, 0.55
    if label.startswith('cover_rim'):
        return paint['rim'], 0.0, 0.6
    if label.startswith(('MainPCB', 'AuxPCB')):
        return '#1d6b45', 0.1, 0.6
    if re.match(r'(RJ45|HDMI|USB|TF|MIC)', label):
        return '#b9bec6', 0.85, 0.35
    if label.startswith('CONN'):
        return '#e3d6b6', 0.0, 0.6
    if label.startswith('SW'):
        return '#4a4d52', 0.3, 0.5
    if re.match(r'[RC]\d{4}', label):
        return '#b49c6c', 0.1, 0.6
    if group in ('main', 'aux'):
        return '#26282b', 0.2, 0.6
    if group == 'screen':
        return '#141a26', 0.4, 0.2
    key = {'cover': 'panel'}.get(group, group)
    return paint.get(key, '#f1f1ee'), 0.0, 0.6


def assign(obj, paint, cache):
    group, _, label = obj.name.partition('|')
    spec = part_colour(group, label, paint)
    if spec not in cache:
        hexcode, metal, rough = spec
        cache[spec] = material(f'{hexcode}_{metal}_{rough}', srgb(hexcode), rough, metal,
                               coat=1.0 if group == 'screen' else 0.0)
    obj.data.materials.clear()
    obj.data.materials.append(cache[spec])


def studio():
    world = bpy.data.worlds.new('studio')
    bpy.context.scene.world = world
    world.use_nodes = True
    bg = world.node_tree.nodes['Background']
    bg.inputs['Color'].default_value = (0.004, 0.0045, 0.005, 1)
    bg.inputs['Strength'].default_value = 1.0
    # A curved sweep behind and under the model.
    bpy.ops.mesh.primitive_plane_add(size=4, location=(CENTRE.x, CENTRE.y + 0.4, -0.0079))
    floor = bpy.context.object
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.subdivide(number_cuts=40)
    bpy.ops.object.mode_set(mode='OBJECT')
    for v in floor.data.vertices:
        if v.co.y > 0.1:
            t = v.co.y - 0.1
            v.co.z = t * t * 1.4
    floor.data.materials.append(material('sweep', (0.035, 0.037, 0.042), 0.55))
    bpy.ops.object.shade_smooth()

    def light(name, loc, power, size, color=(1, 1, 1)):
        bpy.ops.object.light_add(type='AREA', location=CENTRE + Vector(loc))
        l = bpy.context.object
        l.name = name
        l.data.energy = power
        l.data.size = size
        l.data.color = color
        direction = CENTRE - l.location
        l.rotation_euler = direction.to_track_quat('-Z', 'Y').to_euler()

    light('key', (-0.35, -0.30, 0.40), 14, 0.35, (1.0, 0.96, 0.92))
    light('fill', (0.40, -0.25, 0.10), 3.5, 0.5, (0.85, 0.9, 1.0))
    light('rim', (0.10, 0.45, 0.35), 10, 0.3, (0.8, 0.88, 1.0))


def camera(view):
    loc, lens, _, _ = VIEWS[view]
    cam = bpy.data.objects.get('cam')
    if cam is None:
        bpy.ops.object.camera_add()
        cam = bpy.context.object
        cam.name = 'cam'
        bpy.context.scene.camera = cam
    cam.location = CENTRE + Vector(loc)
    cam.rotation_euler = (CENTRE - cam.location).to_track_quat('-Z', 'Y').to_euler()
    cam.data.lens = lens
    cam.data.dof.use_dof = False  # keep the whole case sharp


def main():
    o = args()
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    bpy.ops.import_scene.gltf(filepath=str(ROOT / o['glb']))
    parts = [ob for ob in bpy.data.objects if ob.type == 'MESH']
    root = bpy.data.objects.new('root', None)
    scene.collection.objects.link(root)
    root.scale = (0.001, 0.001, 0.001)
    for ob in bpy.data.objects:
        if ob.parent is None and ob is not root:
            ob.parent = root

    paint, cache = viewer_paint(), {}
    print('PAINT', paint)
    for ob in parts:
        assign(ob, paint, cache)
        for poly in ob.data.polygons:
            poly.use_smooth = False
    studio()

    w, h = (int(x) for x in o['size'].split('x'))
    scene.render.engine = 'CYCLES'
    scene.render.resolution_x, scene.render.resolution_y = w, h
    scene.render.film_transparent = False
    # PBR Neutral keeps base colours close to their sRGB values, so the parts match the viewer.
    scene.view_settings.view_transform = 'Khronos PBR Neutral'
    cy = scene.cycles
    cy.samples = int(o['samples'])
    cy.use_denoising = True
    if o['cpu']:
        cy.device = 'CPU'
        scene.render.threads_mode = 'AUTO'
    else:
        prefs = bpy.context.preferences.addons['cycles'].preferences
        prefs.compute_device_type = 'OPTIX'
        prefs.get_devices()
        for d in prefs.devices:
            d.use = d.type == 'OPTIX'
        cy.device = 'GPU'
        cy.denoiser = 'OPTIX'

    out = ROOT / o['out']
    out.mkdir(parents=True, exist_ok=True)
    home = {ob.name: ob.location.copy() for ob in parts}
    opening = bezel_opening()
    print('OPENING mm', [round(v, 2) for v in opening])
    plane = None
    for view in o['views'].split(','):
        _, _, image, explode = VIEWS[view]
        for ob in parts:
            ob.location = home[ob.name].copy()
            if explode:
                ob.location.y += EXPLODE.get(ob.name.split('|')[0], 0.0) * 1000
        if plane is not None:
            bpy.data.objects.remove(plane)
            plane = None
        if image:
            plane = screen_plane(ROOT / o['screens'] / image, opening)
            if explode:
                plane.location.y += EXPLODE['screen']
        camera(view)
        scene.render.filepath = str(out / f'{view}.png')
        bpy.ops.render.render(write_still=True)
        print('RENDERED', scene.render.filepath)


main()
