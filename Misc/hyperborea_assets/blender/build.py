"""Build the three Hyperborean buildings as convex pieces. exec() inside Blender."""
import bpy, bmesh, math
from mathutils import Vector

import os
# run from Misc/hyperborea_assets/blender (or set HB_ROOT): textures are read from ../textures,
# the OBJs written to ../hyperborea and the renders to ../concept
ROOT = os.environ.get('HB_ROOT') or os.path.join(os.path.dirname(os.path.abspath(bpy.data.filepath or __file__)), '..')
TEX = os.path.join(ROOT, 'textures') + os.sep
OUT = os.path.join(ROOT, 'hyperborea') + os.sep
REN = os.path.join(ROOT, 'concept') + os.sep
MATS = ['hb_stone', 'hb_relief', 'hb_snow', 'hb_gold', 'hb_lapis', 'hb_dome']
ST, RE, SN, GO, LA, DO = MATS


def get_mat(name):
    m = bpy.data.materials.get(name)
    if m: return m
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    bsdf = next(n for n in nt.nodes if n.type == 'BSDF_PRINCIPLED')
    tc = nt.nodes.new('ShaderNodeTexCoord')
    mp = nt.nodes.new('ShaderNodeMapping')
    mp.inputs['Scale'].default_value = (1 / 128, 1 / 128, 1 / 128)
    im = nt.nodes.new('ShaderNodeTexImage')
    im.image = bpy.data.images.load(TEX + name + '.png', check_existing=True)
    im.projection = 'BOX'; im.projection_blend = 0.2
    im.interpolation = 'Closest'
    nt.links.new(tc.outputs['Object'], mp.inputs['Vector'])
    nt.links.new(mp.outputs['Vector'], im.inputs['Vector'])
    nt.links.new(im.outputs['Color'], bsdf.inputs['Base Color'])
    bsdf.inputs['Roughness'].default_value = 0.9
    return m


def get_coll(name):
    c = bpy.data.collections.get(name)
    if c:
        for o in list(c.objects):
            me = o.data
            bpy.data.objects.remove(o, do_unlink=True)
            if me.users == 0: bpy.data.meshes.remove(me)
    else:
        c = bpy.data.collections.new(name)
        bpy.context.scene.collection.children.link(c)
    return c


class B:
    """one building"""
    def __init__(self, coll):
        self.coll = get_coll(coll)
        self.names = set()

    def hull(self, name, pts, side=ST, top=None, bottom=None, slope=None):
        """convex hull of pts. top: material for faces with nz>0.9, slope: for 0.15<nz<=0.9"""
        assert name not in self.names, name
        self.names.add(name)
        bm = bmesh.new()
        for p in pts: bm.verts.new(p)
        r = bmesh.ops.convex_hull(bm, input=bm.verts)
        junk = [v for v in bm.verts if not v.link_faces]
        if junk: bmesh.ops.delete(bm, geom=junk, context='VERTS')
        bmesh.ops.dissolve_limit(bm, angle_limit=math.radians(0.3), verts=bm.verts, edges=bm.edges)
        bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
        bm.normal_update()
        used = []
        def slot(m):
            if m not in used: used.append(m)
            return used.index(m)
        for f in bm.faces:
            nz = f.normal.z
            m = side
            if nz > 0.9 and top: m = top
            elif 0.15 < nz <= 0.9 and slope: m = slope
            elif nz < -0.9 and bottom: m = bottom
            f.material_index = slot(m)
            f.smooth = False
        me = bpy.data.meshes.new(name)
        bm.to_mesh(me); bm.free()
        for m in used: me.materials.append(get_mat(m))
        ob = bpy.data.objects.new(name, me)
        self.coll.objects.link(ob)
        return ob

    def box(self, name, x0, y0, z0, x1, y1, z1, side=ST, top=None):
        pts = [(x, y, z) for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)]
        return self.hull(name, pts, side, top)

    def sq(self, name, h0, z0, h1, z1, side=ST, top=None, slope=None, cx=0, cy=0):
        """square frustum, half sizes h0 at z0, h1 at z1 (h1 = 0: pyramid)"""
        pts = []
        for h, z in ((h0, z0), (h1, z1)):
            if h <= 0: pts.append((cx, cy, z)); continue
            pts += [(cx + sx * h, cy + sy * h, z) for sx in (-1, 1) for sy in (-1, 1)]
        return self.hull(name, pts, side, top, slope=slope)

    def ring(self, name, n, r0, z0, r1, z1, side=ST, top=None, slope=None, cx=0, cy=0, rot=0.0):
        """n-sided frustum (circumradius r0 at z0, r1 at z1; r = 0: point)"""
        pts = []
        for r, z in ((r0, z0), (r1, z1)):
            if r <= 0: pts.append((cx, cy, z)); continue
            pts += [(cx + r * math.cos(rot + 2 * math.pi * i / n), cy + r * math.sin(rot + 2 * math.pi * i / n), z)
                    for i in range(n)]
        return self.hull(name, pts, side, top, slope=slope)

    def panel(self, name, c, out, w, z0, z1, d, mat, arch=0.0, inset=0.0):
        """flat plaque on a vertical wall: centre c (x, y) on the wall plane, unit outward dir `out` (x, y),
        width w, z0..z1, thickness d out of the wall (and 2 into it); arch > 0 adds a pointed top of that height
        (still convex: a house-shaped prism)"""
        ox, oy = out; tx, ty = -oy, ox
        prof = [(-w / 2, z0), (w / 2, z0), (w / 2, z1), (-w / 2, z1)]
        if arch: prof.append((0, z1 + arch))
        pts = []
        for s, z in prof:
            for dd in (-2 - inset, d):
                pts.append((c[0] + tx * s + ox * dd, c[1] + ty * s + oy * dd, z))
        return self.hull(name, pts, mat)


DIRS4 = [((0, -1), 'f'), ((1, 0), 'r'), ((0, 1), 'b'), ((-1, 0), 'l')]


# --------------------------------------------------------------------------------------------- stupa
def build_stupa():
    b = B('hb_stupa'); N = 12; P = 'stu_'
    rot = math.pi / N          # flat face towards -Y
    ap = math.cos(math.pi / N)  # apothem factor
    R = lambda name, r0, z0, r1, z1, **k: b.ring(P + name, N, r0, z0, r1, z1, rot=rot, **k)
    R('found', 160, -64, 160, 0)
    R('plinth', 160, 0, 160, 14, top=SN)
    R('plinth_snow', 160, 14, 148, 20, side=SN, top=SN, slope=SN)
    R('goldband', 150, 14, 150, 38, side=GO, top=SN)
    R('drum', 142, 36, 142, 136)
    R('cornice_band', 146, 128, 146, 142, side=RE)
    R('cornice', 146, 142, 158, 150)
    R('cornice_lip', 158, 150, 158, 160, top=SN)
    # dome: stacked frustum rings
    DR, DH, z0 = 152, 88, 160
    angs = [0, 18, 36, 52, 66, 78]
    for i in range(len(angs) - 1):
        a0, a1 = math.radians(angs[i]), math.radians(angs[i + 1])
        m = DO if i == 0 else SN
        R('dome%d' % i, DR * math.cos(a0), z0 + DH * math.sin(a0), DR * math.cos(a1), z0 + DH * math.sin(a1),
          side=m, top=SN, slope=m)
    ztop = z0 + DH * math.sin(math.radians(angs[-1]))   # ~246
    # shrinking rings
    z = math.floor(ztop) - 2
    rr = [66, 56, 46, 36]
    for i, r in enumerate(rr):
        R('tier%d_band' % i, r - 6, z, r - 6, z + 10, side=GO)
        R('tier%d_lip' % i, r, z + 8, r, z + 12, top=SN)
        R('tier%d_snow' % i, r, z + 12, r - 10, z + 16, side=SN, top=SN, slope=SN)
        z += 14
    z += 2
    # finial
    b.ring('detail_stu_fin_neck', 8, 12, z - 2, 12, z + 4, side=GO)
    b.ring('detail_stu_fin_bulb0', 8, 12, z + 4, 24, z + 16, side=GO)
    b.ring('detail_stu_fin_bulb1', 8, 24, z + 16, 22, z + 24, side=GO)
    b.ring('detail_stu_fin_bulb2', 8, 22, z + 24, 6, z + 36, side=GO)
    b.ring('detail_stu_fin_knob', 8, 9, z + 36, 9, z + 42, side=GO)
    b.ring('detail_stu_fin_spire', 8, 6, z + 42, 0, z + 64, side=GO)
    # niches on the drum faces + dentils under the cornice
    for i in range(N):
        a = -math.pi / 2 + 2 * math.pi * i / N
        out = (math.cos(a), math.sin(a))
        rw = 142 * ap
        c = (out[0] * rw, out[1] * rw)
        b.panel('detail_stu_niche%02d_frame' % i, c, out, 56, 38, 92, 3, ST, arch=20)
        b.panel('detail_stu_niche%02d_lapis' % i, c, out, 44, 38, 90, 5, LA, arch=16)
        b.panel('detail_stu_niche%02d_fig' % i, c, out, 32, 43, 85, 7, RE)
        rc = 146 * ap
        for j, s in enumerate((-22, 0, 22)):
            cc = (out[0] * rc - out[1] * s, out[1] * rc + out[0] * s)
            b.panel('detail_stu_dent%02d_%d' % (i, j), cc, out, 12, 118, 128, 4, ST)
    return b


# --------------------------------------------------------------------------------------------- tower
def build_tower():
    b = B('hb_tower'); P = 'tow_'
    b.box(P + 'found', -112, -112, -64, 112, 112, 0)
    b.sq(P + 'plinth', 112, 0, 112, 12, top=SN)
    b.sq(P + 'plinth_snow', 112, 12, 100, 18, side=SN, top=SN, slope=SN)
    # stories: (wall half size, z0, z1 of the wall), ledge above up to the next z0
    stories = [(96, 12, 100), (84, 120, 172), (74, 190, 236), (64, 254, 292)]
    tops = [120, 190, 254, 312]
    for i, (h, z0, z1) in enumerate(stories):
        nz = tops[i]
        nh = stories[i + 1][0] if i + 1 < len(stories) else 46
        b.sq(P + 's%d_wall' % i, h, z0, h, z1)
        b.sq(P + 's%d_band' % i, h + 4, z1 - 4, h + 4, z1 + 6, side=GO if i % 2 else RE)
        b.sq(P + 's%d_ledge' % i, h + 4, z1 + 6, h + 10, z1 + 12)
        b.sq(P + 's%d_lip' % i, h + 10, z1 + 12, h + 10, z1 + 16, top=SN)
        b.sq(P + 's%d_snow' % i, h + 10, z1 + 16, nh + 2, nz, side=SN, top=SN, slope=SN)
        # corner pilasters
        for sx in (-1, 1):
            for sy in (-1, 1):
                if i > 1: continue
                w = 10 if i == 0 else 8
                x, y = sx * (h + 2), sy * (h + 2)
                b.box('detail_tow_s%d_pil%d%d' % (i, sx > 0, sy > 0), x - w, y - w, z0, x + w, y + w, z1 - 4)
        for (out, dn) in DIRS4:
            ox, oy = out
            # dentils under the band
            nd = [4, 3, 3, 2][i]
            span = h - 22
            for j in range(nd):
                s = -span + 2 * span * j / (nd - 1)
                c = (ox * (h + 4) - oy * s, oy * (h + 4) + ox * s)
                b.panel('detail_tow_s%d_dent_%s%d' % (i, dn, j), c, out, 12, z1 - 14, z1 - 4, 4, ST)
            if i == 0:
                if dn == 'f':
                    c = (ox * h, oy * h)
                    b.panel('detail_tow_door_frame', c, out, 60, z0, 70, 6, ST, arch=24)
                    b.panel('detail_tow_door', c, out, 44, z0, 66, 8, LA, arch=18)
                    for s in (-62, 62):
                        cc = (ox * h - oy * s, oy * h + ox * s)
                        b.panel('detail_tow_s0_lap_%s%d' % (dn, s > 0), cc, out, 48, 28, 88, 2, LA)
                        b.panel('detail_tow_s0_fig_%s%d' % (dn, s > 0), cc, out, 36, 43, 85, 4, RE)
                else:
                    c = (ox * h, oy * h)
                    b.panel('detail_tow_s0_lap_%s' % dn, c, out, 150, 28, 88, 2, LA)
                    b.panel('detail_tow_s0_fig_%s' % dn, c, out, 136, 43, 85, 4, RE)
            else:
                # two pointed windows
                ww = [0, 22, 20, 18][i]; gap = [0, 24, 21, 18][i]
                wh = (z1 - z0) - 28
                for k, s in enumerate((-gap, gap)):
                    cc = (ox * h - oy * s, oy * h + ox * s)
                    b.panel('detail_tow_s%d_winf_%s%d' % (i, dn, k), cc, out, ww + 8, z0 + 4, z0 + 6 + wh, 3, ST, arch=14)
                    b.panel('detail_tow_s%d_win_%s%d' % (i, dn, k), cc, out, ww, z0 + 6, z0 + 6 + wh - 2, 5, LA, arch=10)
    # onion dome
    N = 10; z = 312; rot = math.pi / N
    b.ring(P + 'neck', N, 44, z - 2, 44, z + 10, side=GO, top=SN, rot=rot)
    prof = [(40, 10), (56, 24), (60, 40), (54, 56), (40, 70), (22, 82), (8, 92)]
    mats = [LA, DO, DO, SN, SN, SN]
    for i in range(len(prof) - 1):
        (r0, a), (r1, c) = prof[i], prof[i + 1]
        b.ring(P + 'onion%d' % i, N, r0, z + a, r1, z + c, side=mats[i], top=SN, slope=mats[i], rot=rot)
    z += 92
    b.ring('detail_tow_fin_neck', 8, 8, z - 2, 5, z + 8, side=GO)
    b.ring('detail_tow_fin_ball0', 8, 5, z + 8, 10, z + 14, side=GO)
    b.ring('detail_tow_fin_ball1', 8, 10, z + 14, 4, z + 22, side=GO)
    b.ring('detail_tow_fin_spire', 8, 4, z + 22, 0, z + 44, side=GO)
    return b


# --------------------------------------------------------------------------------------------- pyramid
def build_pyramid():
    b = B('hb_pyramid'); P = 'pyr_'
    b.box(P + 'found', -224, -224, -64, 224, 224, 0)
    # tiers: (bottom half, top half, z0, z1); a snow shoulder closes each one up to the next
    tiers = [(224, 224, 0, 50), (198, 184, 56, 88), (170, 156, 94, 120), (142, 128, 126, 150), (114, 100, 156, 170)]
    for i, (h0, h1, z0, z1) in enumerate(tiers):
        b.sq(P + 't%d_wall' % i, h0, z0, h1, z1)
        nh = tiers[i + 1][0] if i + 1 < len(tiers) else 96
        nz = tiers[i + 1][2] if i + 1 < len(tiers) else 176
        if i < len(tiers) - 1:
            b.sq(P + 't%d_snow' % i, h1 + 4, z1, nh - 2, nz, side=SN, top=SN, slope=SN)
        else:
            b.sq(P + 'platform', h1 + 4, z1, 96, 176, side=SN, top=SN, slope=SN)
        if i > 0:
            # frieze belt, just proud of the battered wall
            f = lambda z: h0 + (h1 - h0) * (z - z0) / (z1 - z0)
            za, zb = z0 + 4, z1 - 4
            b.sq('detail_pyr_t%d_belt' % i, f(za) + 3, za, f(zb) + 3, zb, side=GO if i % 2 == 0 else RE)
    b.sq(P + 't0_band', 228, 42, 228, 52, side=GO)
    # niches round the base tier (not behind the stair)
    for (out, dn) in DIRS4:
        ox, oy = out
        for j in range(7):
            s = -180 + 60 * j
            if dn == 'f' and abs(s) < 70: continue
            c = (ox * 224 - oy * s, oy * 224 + ox * s)
            b.panel('detail_pyr_niche_%s%d_frame' % (dn, j), c, out, 44, 2, 28, 3, ST, arch=12)
            b.panel('detail_pyr_niche_%s%d_lapis' % (dn, j), c, out, 34, 2, 26, 5, LA, arch=10)
            b.panel('detail_pyr_niche_%s%d_fig' % (dn, j), c, out, 20, 4, 30, 7, RE)
    # staircase up the -Y face: 11 steps of 16 x 24, the last one is the landing level with the platform (z 176)
    SW = 44
    for k in range(1, 12):
        yf = -120 - 24 * (11 - k)
        b.box(P + 'step%02d' % k, -SW, yf, 0, SW, -92, 16 * k, side=ST, top=SN)
    b.box(P + 'stair_found', -SW - 20, -372, -64, SW + 20, -224, 0)
    for sx in (-1, 1):
        x0, x1 = sorted((sx * SW, sx * (SW + 20)))
        pts = []
        for x in (x0, x1):
            pts += [(x, -372, 0), (x, -372, 24), (x, -360, 40), (x, -120, 192), (x, -80, 192), (x, -80, 0)]
        b.hull(P + 'balustrade%d' % (sx > 0), pts, side=ST, top=SN, slope=SN)
        b.box(P + 'newel%d' % (sx > 0), x0 - 2, -380, 0, x1 + 2, -356, 44, side=ST, top=SN)
        b.sq('detail_pyr_newel_cap%d' % (sx > 0), 10, 44, 0, 60, side=GO, slope=GO, cx=(x0 + x1) / 2, cy=-368)
    # shrine on the platform
    z = 176
    b.sq(P + 'shr_base', 50, z, 50, z + 8, top=SN)
    b.sq(P + 'shr_wall', 40, z + 8, 40, z + 70)
    b.sq(P + 'shr_band', 44, z + 60, 44, z + 72, side=GO)
    b.sq(P + 'shr_ledge', 44, z + 72, 54, z + 78)
    b.sq(P + 'shr_lip', 54, z + 78, 54, z + 83, top=SN)
    b.sq(P + 'shr_snow', 54, z + 83, 34, z + 90, side=SN, top=SN, slope=SN)
    b.sq(P + 'shr_wall2', 30, z + 90, 30, z + 108)
    b.sq(P + 'shr_ledge2', 30, z + 104, 40, z + 110)
    b.sq(P + 'shr_lip2', 40, z + 110, 40, z + 114, top=SN)
    b.sq(P + 'shr_roof', 40, z + 114, 12, z + 132, side=DO, top=SN, slope=DO)
    b.sq('detail_pyr_spire_base', 14, z + 130, 14, z + 138, side=GO)
    b.ring('detail_pyr_spire_knob', 8, 10, z + 138, 14, z + 146, side=GO, slope=GO)
    b.ring('detail_pyr_spire', 8, 14, z + 146, 0, z + 214, side=GO, slope=GO)
    for (out, dn) in DIRS4:
        ox, oy = out
        c = (ox * 40, oy * 40)
        if dn == 'f':
            b.panel('detail_pyr_shr_door_frame', c, out, 44, z + 8, z + 46, 5, ST, arch=14)
            b.panel('detail_pyr_shr_door', c, out, 32, z + 8, z + 44, 7, LA, arch=10)
        else:
            b.panel('detail_pyr_shr_lap_%s' % dn, c, out, 52, z + 12, z + 56, 2, LA)
            b.panel('detail_pyr_shr_fig_%s' % dn, c, out, 40, z + 14, z + 54, 4, RE)
        for k, s in enumerate((-36, 36)):
            cc = (ox * 42 - oy * s, oy * 42 + ox * s)
        # small windows in the upper stage
        c2 = (ox * 30, oy * 30)
        b.panel('detail_pyr_shr_win_%s' % dn, c2, out, 16, z + 92, z + 98, 3, LA, arch=5)
    for sx in (-1, 1):
        for sy in (-1, 1):
            x, y = sx * 41, sy * 41
            b.box('detail_pyr_shr_pil%d%d' % (sx > 0, sy > 0), x - 6, y - 6, z + 8, x + 6, y + 6, z + 60)
            # horn ornaments on the platform corners (two leaning convex pieces each)
            cx, cy = sx * 80, sy * 80
            p0 = [(cx + a, cy + c, z) for a in (-12, 12) for c in (-12, 12)]
            mx, my = cx + sx * 10, cy + sy * 10
            p1 = [(mx + a, my + c, z + 30) for a in (-8, 8) for c in (-8, 8)]
            tx, ty = cx + sx * 2, cy + sy * 2
            p2 = [(tx + a, ty + c, z + 58) for a in (-3, 3) for c in (-3, 3)]
            b.hull('detail_pyr_horn%d%d_a' % (sx > 0, sy > 0), p0 + p1, side=ST, top=SN, slope=SN)
            b.hull('detail_pyr_horn%d%d_b' % (sx > 0, sy > 0), p1 + p2, side=ST, top=SN, slope=SN)
    return b


def setup_scene():
    for n in ('Cube',):
        o = bpy.data.objects.get(n)
        if o: bpy.data.objects.remove(o, do_unlink=True)
    sc = bpy.context.scene
    l = bpy.data.objects.get('Light')
    if l:
        l.data.type = 'SUN'; l.data.energy = 3.0
        l.rotation_euler = (math.radians(55), 0, math.radians(-35))
    w = sc.world or bpy.data.worlds.new('World'); sc.world = w
    w.use_nodes = True
    bg = next(n for n in w.node_tree.nodes if n.type == 'BACKGROUND')
    bg.inputs[0].default_value = (0.22, 0.22, 0.22, 1); bg.inputs[1].default_value = 1.0
    sc.view_settings.view_transform = 'Standard'
    sc.render.resolution_x, sc.render.resolution_y = 1200, 900
    cam = bpy.data.objects.get('Camera')
    if cam: cam.data.clip_start = 4; cam.data.clip_end = 20000
    for a in bpy.context.screen.areas if bpy.context.screen else []:
        if a.type == 'VIEW_3D':
            a.spaces[0].clip_start = 4; a.spaces[0].clip_end = 20000


def show(name, nofound=False):
    for n in ('hb_stupa', 'hb_tower', 'hb_pyramid'):
        c = bpy.data.collections.get(n)
        if c:
            for o in c.objects: o.hide_viewport = o.hide_render = (n != name or (nofound and 'found' in o.name)); o.hide_set(False)


def export(name):
    show(name)
    bpy.ops.object.select_all(action='DESELECT')
    c = bpy.data.collections[name]
    for o in c.objects: o.select_set(True)
    bpy.context.view_layer.objects.active = c.objects[0]
    bpy.ops.wm.obj_export(filepath=OUT + name + '.obj', export_selected_objects=True, forward_axis='Y', up_axis='Z',
                          apply_modifiers=True, export_materials=True, export_uv=False, export_normals=False)
    return len(c.objects)


def render(name, d=(-0.75, -1.0, 0.42)):
    from mathutils import Vector
    show(name, True)
    sc = bpy.context.scene
    pts = [o.matrix_world @ Vector(c) for o in bpy.data.collections[name].objects if not o.hide_render for c in o.bound_box]
    lo = Vector([min(p[i] for p in pts) for i in range(3)]); hi = Vector([max(p[i] for p in pts) for i in range(3)])
    ctr = (lo + hi) / 2; rad = (hi - lo).length / 2
    cam = bpy.data.objects['Camera']; cam.data.lens = 60; cam.data.sensor_width = 36
    dv = Vector(d).normalized()
    half = math.atan(36 * 0.75 / 2 / 60)   # vertical half fov at 4:3
    cam.location = ctr + dv * (rad / math.sin(half) * (1.12 if name == 'hb_tower' else 0.9 if name == 'hb_pyramid' else 1.0))
    cam.rotation_euler = (-dv).to_track_quat('-Z', 'Y').to_euler()
    cam.data.clip_start = 8; cam.data.clip_end = 20000
    sc.camera = cam
    sc.render.resolution_x, sc.render.resolution_y, sc.render.resolution_percentage = 1200, 900, 100
    sc.render.image_settings.file_format = 'PNG'
    sc.render.film_transparent = False
    sc.render.filepath = REN + name + '_render.png'
    bpy.ops.render.render(write_still=True)
