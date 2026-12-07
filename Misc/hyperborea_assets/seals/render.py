"""Render built MDLs for review, the way the engine draws them: palette skin with nearest filtering,
backface culling, fullbright colours (224-254) unlit.

    QUAKE_PALETTE=... blender -b --factory-startup --python render.py -- <out_dir> <model.mdl>[:az,el] ...

az/el in degrees (default 35,22): the camera's direction from the model, az measured from +X
(the model's front) toward +Y. Writes <out_dir>/<model>_<az>.png.
"""
import bpy, math, os, sys
sys.dont_write_bytecode = True
from mathutils import Vector
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'workshop_assets'))
import mdltool

args = sys.argv[sys.argv.index('--') + 1:]
out_dir, models = args[0], args[1:]
os.makedirs(out_dir, exist_ok=True)
pal = mdltool.load_palette(os.environ['QUAKE_PALETTE'])

for spec in models:
    path, _, view = spec.partition(':')
    az, el = (float(v) for v in view.split(',')) if view else (35.0, 22.0)
    bpy.ops.wm.read_factory_settings(use_empty=True)
    sc = bpy.context.scene
    m = mdltool.parse(path)
    name = os.path.splitext(os.path.basename(path))[0]
    sw, sh = m['sw'], m['sh']
    # skin and fullbright mask images (Blender images start at the bottom row)
    sk = m['skins'][0]
    import tempfile, struct, zlib
    def png(fn, rows):
        raw = b''.join(b'\0' + bytes(r) for r in rows)
        ch = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
        open(fn, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', sw, sh, 8, 2, 0, 0, 0))
                             + ch(b'IDAT', zlib.compress(raw)) + ch(b'IEND', b''))
    tmp = tempfile.mkdtemp()
    png(os.path.join(tmp, 'skin.png'), [[c for x in range(sw) for c in pal[sk[y * sw + x]]] for y in range(sh)])
    png(os.path.join(tmp, 'fb.png'), [[255 if sk[y * sw + x] >= 224 else 0 for x in range(sw) for _ in range(3)] for y in range(sh)])
    img = bpy.data.images.load(os.path.join(tmp, 'skin.png'))
    msk = bpy.data.images.load(os.path.join(tmp, 'fb.png'))
    msk.colorspace_settings.name = 'Non-Color'
    verts = m['frames'][0][1]
    me = bpy.data.meshes.new(name)
    # Quake winds clockwise from outside: reverse for Blender
    me.from_pydata(verts, [], [(t[1], t[3], t[2]) for t in m['tris']])
    uvl = me.uv_layers.new(name='UVMap')
    for pi, t in enumerate(m['tris']):
        for k, vi in enumerate((t[1], t[3], t[2])):
            s, tt = m['st'][vi][1], m['st'][vi][2]
            uvl.data[me.polygons[pi].loop_start + k].uv = ((s + 0.5) / sw, 1.0 - (tt + 0.5) / sh)
    for p in me.polygons: p.use_smooth = True
    ob = bpy.data.objects.new(name, me); sc.collection.objects.link(ob)
    mat = bpy.data.materials.new(name); mat.use_nodes = True
    mat.use_backface_culling = True
    nt = mat.node_tree
    bsdf = next(n for n in nt.nodes if n.type == 'BSDF_PRINCIPLED')
    t1 = nt.nodes.new('ShaderNodeTexImage'); t1.image = img; t1.interpolation = 'Closest'
    t2 = nt.nodes.new('ShaderNodeTexImage'); t2.image = msk; t2.interpolation = 'Closest'
    nt.links.new(t1.outputs['Color'], bsdf.inputs['Base Color'])
    nt.links.new(t1.outputs['Color'], bsdf.inputs['Emission Color'])
    nt.links.new(t2.outputs['Color'], bsdf.inputs['Emission Strength'])
    bsdf.inputs['Roughness'].default_value = 1.0
    try: bsdf.inputs['Specular IOR Level'].default_value = 0.0
    except KeyError: pass
    me.materials.append(mat)
    # light: a sun from above-front plus a dim cave ambient
    sun = bpy.data.objects.new('sun', bpy.data.lights.new('sun', 'SUN')); sc.collection.objects.link(sun)
    sun.data.energy = 3.0
    sun.rotation_euler = (math.radians(40), 0, math.radians(az + 30))
    world = bpy.data.worlds.new('w'); sc.world = world; world.use_nodes = True
    bg = world.node_tree.nodes['Background']; bg.inputs['Color'].default_value = (0.05, 0.06, 0.08, 1); bg.inputs['Strength'].default_value = 1.0
    # camera framing the bounds
    lo = Vector([min(v[i] for v in verts) for i in range(3)]); hi = Vector([max(v[i] for v in verts) for i in range(3)])
    c = (lo + hi) / 2; rad = (hi - lo).length / 2
    d = Vector((math.cos(math.radians(el)) * math.cos(math.radians(az)), math.cos(math.radians(el)) * math.sin(math.radians(az)), math.sin(math.radians(el))))
    cam = bpy.data.objects.new('cam', bpy.data.cameras.new('cam')); sc.collection.objects.link(cam)
    cam.data.lens = 50
    fov = 2 * math.atan(18 / 50)
    cam.location = c + d * (rad / math.sin(fov / 2) * 1.02)
    cam.rotation_euler = (-d).to_track_quat('-Z', 'Y').to_euler()
    sc.camera = cam
    for eng in ('BLENDER_EEVEE', 'BLENDER_EEVEE_NEXT'):
        try: sc.render.engine = eng; break
        except TypeError: pass
    sc.render.resolution_x = sc.render.resolution_y = 720
    sc.view_settings.view_transform = 'Standard'
    sc.render.filepath = os.path.join(out_dir, '%s_%d.png' % (name, int(az)))
    bpy.ops.render.render(write_still=True)
    import shutil; shutil.rmtree(tmp, ignore_errors=True)
    print('RENDERED', sc.render.filepath)
