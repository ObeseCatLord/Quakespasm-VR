#!/usr/bin/env python3
"""
Seal statues and the seal mural stele for the Hyperborean ice caves.

    QUAKE_PALETTE=/path/to/palette.lmp python3 build_seals.py [statue_seal statue_iceseal mural_seal]

For each model this writes, into a folder of the same name next to this script, the mesh
(`<name>.obj`, Quake units and axes: +X forward, +Y left, +Z up), the skin (`skin.png`, painted
directly in palette colours), the fullbright mask (`fullbright.png`) and `spec.json`, then builds
`Misc/vq_pak/progs/hyperborea/<name>.mdl` with `Misc/workshop_assets/mdltool.py`.

Geometry is made of lofted tubes (the seal bodies and flippers) and stacked boxes (plinths,
pedestal, stele). Every patch knows the world position and normal of each of its skin pixels, so the
painters work from the surface, not from UV space: plinth bands and glyph panels by model-space
position, the seals' eyes, whiskers and collars by arc length along the body and angle around it.
Colours 224-254 are fullbright; a pixel is marked fullbright exactly when its colour is one of them.
"""
import json, math, os, random, subprocess, sys
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..', '..'))
MDLTOOL = os.path.join(ROOT, 'Misc', 'workshop_assets', 'mdltool.py')
OUT_MDL = os.path.join(ROOT, 'Misc', 'vq_pak', 'progs', 'hyperborea')
PALF = os.environ.get('QUAKE_PALETTE')
if '--palette' in sys.argv:
    i = sys.argv.index('--palette'); PALF = sys.argv[i + 1]; del sys.argv[i:i + 2]
assert PALF, 'set QUAKE_PALETTE to gfx/palette.lmp from your own id1/pak0.pak'
_raw = open(PALF, 'rb').read()
PAL = [tuple(_raw[i * 3:i * 3 + 3]) for i in range(256)]

# ramps, dark -> light
STONE = [173, 172, 171, 170, 169, 168, 167, 166, 165, 164]      # warm grey-brown
GREY = [4, 5, 6, 7, 8, 9, 10, 11, 12]
RED = [66, 68, 70, 72, 74, 76, 78]
GOLD = [25, 27, 29, 31, 107, 108, 109]
ICE = [41, 43, 45, 47]                                           # lit by the world
ICE_FB = [244, 245, 246, 254]                                    # fullbright ice
GLYPH = [244, 245, 246]
# the seal statue: greys and warm browns merged by brightness, so the noise reads as weathering
SEALSTONE = sorted([5, 6, 7, 8, 9, 10, 11, 12] + [170, 169, 168, 167, 166, 165, 164, 163], key=lambda i: sum(PAL[i]))

LIGHT = (0.35, 0.25, 0.9)


# ------------------------------------------------------------------------------------------ vectors
def add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def mul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def norm(a):
    l = math.sqrt(dot(a, a)) or 1.0
    return (a[0] / l, a[1] / l, a[2] / l)
def lerp(a, b, t): return tuple(a[i] + (b[i] - a[i]) * t for i in range(len(a)))
def dist(a, b): return math.sqrt(dot(sub(a, b), sub(a, b)))
LDIR = norm(LIGHT)
def lit(n):
    """0..1 brightness for a model-space normal"""
    return max(0.0, min(1.0, 0.5 + 0.42 * dot(n, LDIR)))


# ------------------------------------------------------------------------------------------ model
class Model:
    def __init__(self, name, width, seed=1):
        self.name, self.W = name, width
        self.pix = {}                    # (x, y) -> palette index
        self.V, self.vmap, self.UV, self.uvmap, self.T = [], {}, [], {}, []
        self.sky = [0] * width
        self.rng = random.Random(seed)

    # atlas: skyline packing into a fixed width, the height grows as needed
    def alloc(self, w, h):
        w, h = max(int(math.ceil(w)), 2), max(int(math.ceil(h)), 2)
        assert w <= self.W, (self.name, w)
        best = None
        for x in range(0, self.W - w + 1):
            y = max(self.sky[x:x + w])
            if best is None or y < best[1]:
                best = (x, y)
        x, y = best
        for i in range(x, x + w):
            self.sky[i] = y + h
        return (x, y, w, h)

    def put(self, x, y, idx):
        assert 0 <= idx < 255, idx
        self.pix[(x, y)] = idx

    def pick(self, ramp, lvl, noise=0.25):
        i = lvl * (len(ramp) - 1) + (self.rng.random() - 0.5) * noise * 2.2
        return ramp[min(max(int(round(i)), 0), len(ramp) - 1)]

    def vert(self, p, grp):
        k = (round(p[0], 3), round(p[1], 3), round(p[2], 3), grp)
        if k not in self.vmap:
            self.vmap[k] = len(self.V); self.V.append(tuple(p))
        return self.vmap[k]

    def uvi(self, u, v):
        k = (round(u, 3), round(v, 3))
        if k not in self.uvmap:
            self.uvmap[k] = len(self.UV); self.UV.append(k)
        return self.uvmap[k]

    def tri(self, pts, uvs, out_ref, grp):
        """pts: 3 positions; uvs: 3 skin pixel coords; out_ref: a point inside the solid"""
        n = cross(sub(pts[1], pts[0]), sub(pts[2], pts[0]))
        if dot(n, n) < 1e-10:
            return
        c = mul(add(add(pts[0], pts[1]), pts[2]), 1 / 3)
        order = (0, 1, 2) if dot(n, sub(c, out_ref)) >= 0 else (0, 2, 1)
        self.T.append([(self.vert(pts[i], grp), self.uvi(*uvs[i])) for i in order])

    # ---- patches
    def quad_patch(self, corners, density, painter, grp, inside, rect=None, flipu=False):
        """corners p00 p10 p11 p01 (u along p00->p10, v along p00->p01; v=0 is the top row of the rect).
        painter(world, normal, u, v) -> palette index."""
        p00, p10, p11, p01 = corners
        w = max(dist(p00, p10), dist(p01, p11)) * density
        h = max(dist(p00, p01), dist(p10, p11)) * density
        if rect is None:
            rect = self.alloc(w + 0.5, h + 0.5)
        x0, y0, rw, rh = rect
        nrm = norm(cross(sub(p10, p00), sub(p01, p00)))
        if dot(nrm, sub(lerp(p00, p11, 0.5), inside)) < 0:
            nrm = mul(nrm, -1)
        for iy in range(rh):
            for ix in range(rw):
                u = ix / (rw - 1); v = iy / (rh - 1)
                wp = lerp(lerp(p00, p10, u), lerp(p01, p11, u), v)
                self.put(x0 + ix, y0 + iy, painter(wp, nrm, 1 - u if flipu else u, v))
        uv = lambda u, v: (x0 + u * (rw - 1), y0 + v * (rh - 1))
        self.tri([p00, p10, p11], [uv(0, 0), uv(1, 0), uv(1, 1)], inside, grp)
        self.tri([p00, p11, p01], [uv(0, 0), uv(1, 1), uv(0, 1)], inside, grp)
        return rect

    def tube(self, path, sides, density, painter, grp, phase=0.0, caps=(True, True)):
        """path: [(centre, ra, rb, hint)], ring point = c + ra cos(a) A + rb sin(a) B with A from hint
        (a vector, or 'H' for horizontal and perpendicular to the path), B = t x A.
        painter(world, normal, s, a) with s the arc length from the start."""
        n = len(path)
        cs = [p[0] for p in path]
        ts = []
        for i in range(n):
            a = cs[max(i - 1, 0)]; b = cs[min(i + 1, n - 1)]
            ts.append(norm(sub(b, a)))
        frames = []
        for i, (c, ra, rb, hint) in enumerate(path):
            t = ts[i]
            h = norm(cross((0, 0, 1), t)) if hint == 'H' else hint
            A = norm(sub(h, mul(t, dot(h, t))))
            B = cross(t, A)
            frames.append((A, B))
        S = [0.0]
        for i in range(1, n):
            S.append(S[-1] + dist(cs[i - 1], cs[i]))
        L = S[-1]
        circ = max(2 * math.pi * math.sqrt((p[1] ** 2 + p[2] ** 2) / 2) for p in path)
        rect = self.alloc(L * density + 2, circ * density)
        x0, y0, rw, rh = rect
        ang = lambda j: phase + 2 * math.pi * j / sides
        def ring_pt(i, j):
            c, ra, rb, _ = path[i]; A, B = frames[i]; a = ang(j)
            return add(c, add(mul(A, ra * math.cos(a)), mul(B, rb * math.sin(a))))
        # paint: columns map to arc length, rows to angle
        for ix in range(rw):
            s = min(max((ix - 1) / (rw - 3) * L, 0.0), L)
            k = max(i for i in range(n - 1) if S[i] <= s) if n > 1 else 0
            f = (s - S[k]) / max(S[k + 1] - S[k], 1e-6)
            c = lerp(cs[k], cs[k + 1], f)
            ra = path[k][1] + (path[k + 1][1] - path[k][1]) * f
            rb = path[k][2] + (path[k + 1][2] - path[k][2]) * f
            A = norm(lerp(frames[k][0], frames[k + 1][0], f)); B = norm(lerp(frames[k][1], frames[k + 1][1], f))
            for iy in range(rh):
                a = phase + iy / (rh - 1) * 2 * math.pi
                wp = add(c, add(mul(A, ra * math.cos(a)), mul(B, rb * math.sin(a))))
                nn = norm(add(mul(A, rb * math.cos(a)), mul(B, ra * math.sin(a))))
                self.put(x0 + ix, y0 + iy, painter(wp, nn, s, a % (2 * math.pi)))
        uv = lambda i, j: (x0 + 1 + S[i] / L * (rw - 3), y0 + j / sides * (rh - 1))
        for i in range(n - 1):
            for j in range(sides):
                q = [ring_pt(i, j), ring_pt(i + 1, j), ring_pt(i + 1, j + 1), ring_pt(i, j + 1)]
                quv = [uv(i, j), uv(i + 1, j), uv(i + 1, j + 1), uv(i, j + 1)]
                ref = lerp(cs[i], cs[i + 1], 0.5)
                self.tri([q[0], q[1], q[2]], [quv[0], quv[1], quv[2]], ref, grp)
                self.tri([q[0], q[2], q[3]], [quv[0], quv[2], quv[3]], ref, grp)
        for end, i, dirn in ((0, 0, -1), (1, n - 1, 1)):
            if not caps[end]:
                continue
            tip = add(cs[i], mul(ts[i], dirn * min(path[i][1], path[i][2]) * 0.6))
            ref = cs[i] if n < 2 else lerp(cs[i], cs[i - dirn], 0.5)
            ux = x0 + (0 if end == 0 else rw - 1)
            for j in range(sides):
                self.tri([ring_pt(i, j), ring_pt(i, j + 1), tip],
                         [(uv(i, j)[0], uv(i, j)[1]), (uv(i, j + 1)[0], uv(i, j + 1)[1]), (ux, y0 + (j + 0.5) / sides * (rh - 1))],
                         ref, grp)
        return rect

    def stack(self, levels, density, painter, prefix, cx=0.0, cy=0.0, top=True, bottom=False, top_painter=None):
        """stacked rectangular rings: levels [(z, hx, hy)]; every face its own smoothing group (hard edges).
        painter(world, normal, u, v, level_index, side)"""
        corners = lambda z, hx, hy: [(cx + hx, cy - hy, z), (cx + hx, cy + hy, z), (cx - hx, cy + hy, z), (cx - hx, cy - hy, z)]
        for li in range(len(levels) - 1):
            z0, hx0, hy0 = levels[li]; z1, hx1, hy1 = levels[li + 1]
            if z1 - z0 < 1e-6 and abs(hx1 - hx0) < 1e-6:
                continue
            lo, hi = corners(z0, hx0, hy0), corners(z1, hx1, hy1)
            inside = (cx, cy, (z0 + z1) / 2)
            for sd in range(4):
                a, b = sd, (sd + 1) % 4
                # top-left, top-right, bottom-right, bottom-left as seen from outside
                quad = [hi[a], hi[b], lo[b], lo[a]]
                self.quad_patch(quad, density, lambda w, n, u, v, li=li, sd=sd: painter(w, n, u, v, li, sd),
                                '%s_%d_%d' % (prefix, li, sd), inside)
        if top:
            z, hx, hy = levels[-1]
            c = corners(z, hx, hy)
            tp = top_painter or (lambda w, n, u, v: painter(w, n, u, v, len(levels) - 1, 4))
            self.quad_patch([c[2], c[1], c[0], c[3]], density, tp, prefix + '_top', (cx, cy, z - 1))
        if bottom:
            z, hx, hy = levels[0]
            c = corners(z, hx, hy)
            self.quad_patch(c, density, lambda w, n, u, v: painter(w, n, u, v, -1, 5), prefix + '_bot', (cx, cy, z + 1))

    # ---- output
    def save(self, fullbright_ok=True):
        d = os.path.join(HERE, self.name); os.makedirs(d, exist_ok=True)
        H = max(self.sky)
        H = (H + 7) // 8 * 8
        assert H <= 480, (self.name, 'skin too tall', H)
        im = Image.new('RGB', (self.W, H), PAL[STONE[3]])
        mask = Image.new('L', (self.W, H), 0)
        for (x, y), idx in self.pix.items():
            im.putpixel((x, y), PAL[idx])
            if idx >= 224:
                mask.putpixel((x, y), 255)
        im.save(os.path.join(d, 'skin.png'))
        spec = {'frames': [self.name + '.obj'], 'frame_names': ['base'], 'skins': ['skin.png']}
        if any(i >= 224 for i in self.pix.values()):
            mask.save(os.path.join(d, 'fullbright.png')); spec['fullbright'] = 'fullbright.png'
        with open(os.path.join(d, 'spec.json'), 'w') as f:
            json.dump(spec, f, indent=1)
        with open(os.path.join(d, self.name + '.obj'), 'w') as f:
            f.write('# %s: generated by build_seals.py (Quake units, +X forward, +Z up)\n' % self.name)
            for p in self.V:
                f.write('v %.4f %.4f %.4f\n' % p)
            for u, v in self.UV:
                f.write('vt %.6f %.6f\n' % (u / self.W, 1.0 - v / H))
            for t in self.T:
                f.write('f %s\n' % ' '.join('%d/%d' % (vi + 1, ti + 1) for vi, ti in t))
        os.makedirs(OUT_MDL, exist_ok=True)
        subprocess.check_call([sys.executable, MDLTOOL, 'build', os.path.join(d, 'spec.json'),
                               os.path.join(OUT_MDL, self.name + '.mdl'), '--palette', PALF])
        xs = list(zip(*self.V))
        print('%-16s %4d tris, skin %dx%d, bounds %s' % (self.name, len(self.T), self.W, H,
              [(round(min(a), 1), round(max(a), 1)) for a in xs]))


# ------------------------------------------------------------------------------------------ patterns
KEY = ["xxxxxxx.",     # Greek key (meander), period 8
       "x.....x.",
       "x.xxx.x.",
       "x.x...x.",
       "x.xxxxx.",
       "x.......",
       "xxxxxxxx"]

def meander(px, py):
    """True where a 7-row key band (py 0..6) is gold"""
    return KEY[py][px % 8] == 'x'

GLYPHS = [  # 5x7 cuneiform-ish runes for the ice seal pedestal
    ["..x..", ".xxx.", "x.x.x", "..x..", "..x..", ".x.x.", "x...x"],
    ["xxxxx", "x...x", "..x..", ".xxx.", "..x..", "x...x", "xxxxx"],
    ["x...x", ".x.x.", "..x..", "xxxxx", "..x..", ".x.x.", "x...x"],
    [".xxx.", "x...x", "x.x.x", "x.x.x", "x...x", ".xxx.", "..x.."],
    ["x.x.x", "x.x.x", "xxxxx", "..x..", "..x..", ".xxx.", "x...x"],
    ["..x..", ".x.x.", "x...x", ".x.x.", "..x..", "..x..", "xxxxx"],
    ["xxx..", "..x..", "..xxx", "....x", "..xxx", "..x..", "xxx.."],
    [".x.x.", "xxxxx", ".x.x.", ".x.x.", "xxxxx", ".x.x.", ".x.x."],
]


# ------------------------------------------------------------------------------------------ seals
# Body features are placed on the body tube by arc length s (from the tail) and angle a around it:
# a = 0 is the seal's left (+Y), pi/2 its back (dorsal), pi its right, 3pi/2 its belly / throat.
def arcs(spine):
    S = [0.0]
    for i in range(1, len(spine)):
        S.append(S[-1] + dist(spine[i - 1][0], spine[i][0]))
    return S

def adiff(a, b):
    return (a - b + math.pi) % (2 * math.pi) - math.pi

def shade(m, ramp, l, rim_ramp, noise=0.3):
    """stone: one ramp. ice: the lit side in fullbright colours, the shadow side in lit ones"""
    if rim_ramp:
        if l > 0.36: return m.pick(rim_ramp, (l - 0.36) / 0.6, noise)
        return m.pick(ramp, l / 0.36, noise)
    return m.pick(ramp, l, noise)

def seal_painter(m, ramp, feats, rim_ramp=None, crack=False):
    """feats: dict with
       eyes  [(s, a, radius_in_units, local_radius)]   dark pupil, rim ring
       nose  s threshold: beyond it the muzzle tip is dark
       whisk [(s, a, r, R)]                            dotted whisker pads
       mouth (s0, s1, a, width)                        dark line under the muzzle
       collar (s0, s1)                                 red and gold band
       dark, rim: palette indices for pupils / eye rims"""
    dark, rimc = feats.get('dark', 0), feats.get('rim', 3)
    def p(w, n, s, a):
        for s0, a0, r, R in feats.get('eyes', ()):
            d = math.hypot(s - s0, adiff(a, a0) * R)
            if d < r * 0.62: return dark
            if d < r: return rimc
        if s > feats.get('nose', 1e9): return dark
        mo = feats.get('mouth')
        if mo and mo[0] <= s <= mo[1] and abs(adiff(a, mo[2])) * 6 < mo[3]: return rimc
        for s0, a0, r, R in feats.get('whisk', ()):
            ds, da = s - s0, adiff(a, a0) * R
            if math.hypot(ds, da) < r:
                if (int(ds * 1.6 + 50) + int(da * 1.6 + 50)) % 3 == 0: return rimc
                return shade(m, ramp, lit(n) * 0.8 + 0.2, rim_ramp, 0.15)
        co = feats.get('collar')
        if co and co[0] <= s <= co[1]:
            f = (s - co[0]) / (co[1] - co[0])
            if f < 0.2 or f > 0.8: return m.pick(GOLD, 0.3 + 0.65 * lit(n), 0.2)
            if int(a / (2 * math.pi) * 30) % 3 == 0: return m.pick(GOLD, 0.55 + 0.4 * lit(n), 0.1)
            return m.pick(RED, 0.25 + 0.7 * lit(n), 0.25)
        l = lit(n)
        if crack and m.rng.random() < 0.05: return ICE_FB[0]
        return shade(m, ramp, l, rim_ramp)
    return p

def flipper_painter(m, ramp, rim_ramp=None, toes_from=None):
    def p(w, n, s, a):
        l = lit(n)
        if toes_from is not None and s > toes_from and int((a / (2 * math.pi)) * 20) % 4 == 0:
            l -= 0.3
        return shade(m, ramp, l, rim_ramp)
    return p

def seal_body(m, spine, ramp, feats, flippers, density=1.5, rim_ramp=None, crack=False):
    m.tube(spine, 10, density, seal_painter(m, ramp, feats, rim_ramp, crack), 'body', phase=math.pi / 10)
    for k, (path, toes) in enumerate(flippers):
        L = arcs(path)[-1]
        m.tube(path, 6, density, flipper_painter(m, ramp, rim_ramp, L * toes), 'flip%d' % k, phase=math.pi / 6)

def mirror_y(path):
    return [((c[0], -c[1], c[2]), ra, rb, h if h == 'H' else (h[0], -h[1], h[2])) for c, ra, rb, h in path]


def plinth_painter(m, band, key_band=True, glyph_panels=None, base_ramp=STONE):
    """band: (z0, z1) red band with a gold key on the plinth's main block"""
    def p(w, n, u, v, li, side):
        z = w[2]
        l = lit(n)
        if side < 4 and band and band[0] <= z < band[1]:
            row = int((band[1] - z) / (band[1] - band[0]) * 9)
            if row == 0 or row == 8: return m.pick(GOLD, 0.5 + 0.4 * l, 0.15)
            col = int((w[1] if side in (0, 2) else w[0]) + 1000)
            if key_band and meander(col, min(row - 1, 6)): return m.pick(GOLD, 0.45 + 0.5 * l, 0.15)
            return m.pick(RED, 0.25 + 0.5 * l, 0.25)
        if glyph_panels and side < 4:
            g = glyph_panels(w, n, u, v, li, side)
            if g is not None: return g
        # weathered stone: blocky courses, darker toward the ground
        lvl = 0.25 + 0.6 * l + (0.08 if (int(w[0] / 6) + int(w[1] / 6) + int(z / 5)) % 3 == 0 else 0)
        if z < 4: lvl -= 0.15
        return m.pick(base_ramp, lvl, 0.35)
    return p


def statue_seal():
    """a stone seal sitting up on a square plinth, red-and-gold collar, gold medallion on its chest"""
    m = Model('statue_seal', 320, seed=11)
    Z = 36.0      # plinth top
    X = 6.0       # seal shift forward on the plinth
    S = lambda x, z: (x + X, 0.0, z + Z)
    Y = (0, 1, 0)
    spine = [
        (S(-34, 4), 4.0, 3.0, Y),      # 0 tail
        (S(-26, 8), 11.0, 7.0, Y),
        (S(-16, 14), 18.0, 13.0, Y),   # 2 hips
        (S(-5, 20), 22.0, 18.5, Y),
        (S(3, 28), 22.5, 19.0, Y),     # 4 belly
        (S(6, 39), 20.5, 17.0, Y),
        (S(7, 49), 16.5, 14.0, Y),     # 6 chest
        (S(7, 56), 13.0, 11.5, Y),     # 7 neck
        (S(7, 60), 13.8, 12.2, Y),     # 8 collar ridge
        (S(7, 64), 12.5, 11.0, Y),
        (S(9, 71), 13.0, 12.0, Y),     # 10 back of the head
        (S(14, 76), 12.5, 11.0, Y),
        (S(21, 76.5), 9.0, 8.0, Y),    # 12 muzzle
        (S(26, 75.5), 6.5, 6.0, Y),
        (S(29.5, 74.5), 3.8, 3.8, Y),  # 14 nose
    ]
    A = arcs(spine)
    feats = dict(
        eyes=[(A[11] + 3.0, 0.75, 3.0, 11.0), (A[11] + 3.0, math.pi - 0.75, 3.0, 11.0)],
        nose=A[14] - 0.4,
        whisk=[(A[12] + 2.5, -0.3, 3.4, 8.0), (A[12] + 2.5, math.pi + 0.3, 3.4, 8.0)],
        mouth=(A[12] + 0.5, A[14], 1.5 * math.pi, 1.4),
        collar=(A[7] + 1.0, A[9] - 1.0),
        dark=1, rim=3)
    fl = [
        ((X + 9, 14.0, Z + 32), 8.0, 5.0, (1, 0, 0)),
        ((X + 15, 17.5, Z + 16), 7.5, 3.8, (1, 0, 0)),
        ((X + 20, 18.5, Z + 4), 7.5, 2.8, (1, 0, 0)),
        ((X + 27, 19.0, Z + 1.8), 7.0, 2.0, (0, 1, 0)),
        ((X + 33, 19.5, Z + 1.4), 5.5, 1.4, (0, 1, 0)),
    ]
    hind = [
        ((X - 30, 3.0, Z + 4), 5.0, 2.5, 'H'),
        ((X - 38, 10.0, Z + 2.2), 7.0, 1.6, 'H'),
        ((X - 45, 17.0, Z + 1.5), 8.5, 1.2, 'H'),
    ]
    seal_body(m, spine, SEALSTONE, feats, [(fl, 0.75), (mirror_y(fl), 0.75), (hind, 0.6), (mirror_y(hind), 0.6)], density=1.6)
    # medallion on the chest: a short octagonal boss
    mc = (X + 21.0, 0.0, Z + 50.0); mr = 6.0
    face_n = norm((1.0, 0.0, -0.1))
    def medal(w, n, s, a):
        r = dist(w, mc) / mr
        if r < 0.25: return m.pick(RED, 0.8, 0.1)
        if r < 0.4: return m.pick(GOLD, 0.95, 0.05)
        if 0.6 < r < 0.75: return m.pick(GOLD, 0.2, 0.1)
        return m.pick(GOLD, 0.4 + 0.55 * lit(n), 0.2)
    m.tube([(sub(mc, mul(face_n, 4.0)), mr, mr, (0, 1, 0)), (mc, mr, mr, (0, 1, 0))], 8, 2.0, medal, 'medal',
           phase=math.pi / 8, caps=(False, True))
    levels = [(0, 46, 34), (6, 46, 34), (9, 40, 29), (30, 40, 29), (33, 44, 33), (36, 44, 33)]
    m.stack(levels, 1.0, plinth_painter(m, (20, 29)), 'plinth', bottom=True)
    m.save()


def statue_iceseal():
    """a glowing ice seal lying on a stone pedestal carved with fullbright glyph panels"""
    m = Model('statue_iceseal', 320, seed=23)
    Z = 38.0
    X = 2.0
    S = lambda x, z: (x + X, 0.0, z + Z)
    Y = (0, 1, 0)
    spine = [
        (S(-38, 4), 3.5, 2.5, Y),      # 0 tail
        (S(-31, 6), 8.5, 5.0, Y),
        (S(-21, 9), 14.0, 9.0, Y),
        (S(-9, 12), 17.0, 12.0, Y),
        (S(3, 14), 17.0, 12.5, Y),
        (S(13, 17), 13.5, 10.5, Y),    # 5 shoulders
        (S(19, 22), 10.0, 8.8, Y),
        (S(23, 28), 9.5, 9.0, Y),      # 7 back of the head
        (S(28, 32), 9.5, 8.5, Y),
        (S(34, 33), 7.0, 6.2, Y),      # 9 muzzle
        (S(38.5, 32), 4.8, 4.4, Y),
        (S(41.5, 31.2), 2.6, 2.6, Y),  # 11 nose
    ]
    A = arcs(spine)
    feats = dict(
        eyes=[(A[8] + 3.0, 0.8, 2.2, 9.0), (A[8] + 3.0, math.pi - 0.8, 2.2, 9.0)],
        nose=A[11] - 0.8,
        whisk=[(A[9] + 2.0, -0.35, 2.8, 6.0), (A[9] + 2.0, math.pi + 0.35, 2.8, 6.0)],
        mouth=(A[9] + 0.5, A[11], 1.5 * math.pi, 1.2),
        dark=220, rim=244)
    fl = [
        ((X + 12, 10.0, Z + 9), 5.5, 3.5, 'H'),
        ((X + 18, 19.0, Z + 3), 6.0, 2.2, 'H'),
        ((X + 23, 26.0, Z + 1.4), 6.0, 1.3, 'H'),
    ]
    hind = [
        ((X - 34, 2.5, Z + 3.5), 4.0, 2.2, 'H'),
        ((X - 40, 7.5, Z + 2.0), 5.5, 1.4, 'H'),
        ((X - 45, 12.5, Z + 1.4), 7.0, 1.0, 'H'),
    ]
    seal_body(m, spine, ICE, feats, [(fl, 0.6), (mirror_y(fl), 0.6), (hind, 0.6), (mirror_y(hind), 0.6)],
              density=1.6, rim_ramp=ICE_FB, crack=True)

    # pedestal with glyph panels on its main block
    levels = [(0, 44, 30), (5, 44, 30), (8, 39, 25), (31, 39, 25), (34, 43, 29), (38, 43, 29)]
    glyph_rng = random.Random(5)
    layout = {}
    def panels(w, n, u, v, li, side):
        if li != 2: return None
        along = w[1] if side in (0, 2) else w[0]
        half = 25 if side in (0, 2) else 39
        z = w[2]
        if not (11 <= z < 29 and -half + 3 <= along < half - 3):
            return None
        ez = min(z - 11, 29 - z); ea = min(along + half - 3, half - 3 - along)
        if ez < 1 or ea < 1: return m.pick(GOLD, 0.35 + 0.5 * lit(n), 0.2)
        cx = int(along + half - 4); cz = int(28 - z)
        col, gx = divmod(cx, 7); row, gz = divmod(cz, 9)
        key = (side, col, row)
        if key not in layout: layout[key] = glyph_rng.randrange(len(GLYPHS))
        gx -= 1; gz -= 1
        if 0 <= gx < 5 and 0 <= gz < 7 and GLYPHS[layout[key]][gz][gx] == 'x':
            return GLYPH[1] if (gx + gz) % 4 else GLYPH[2]
        return m.pick([1, 2, 3, 4, 5], 0.45, 0.4)
    m.stack(levels, 1.0, plinth_painter(m, None, glyph_panels=panels), 'ped', bottom=True)
    m.save()



# ------------------------------------------------------------------------------------------ mural
MURAL_ART = os.path.join(HERE, 'art')

def mural_ramps():
    """the colours a mural may use (non-fullbright) plus fullbright ice blue for the eye beams"""
    stone = list(range(160, 176)) + list(range(112, 128)) + list(range(0, 15))
    red = list(range(64, 80)) + list(range(96, 106)) + list(range(136, 144))
    gold = list(range(24, 32)) + list(range(86, 96)) + list(range(106, 111)) + [192, 193, 194, 195, 196, 197, 198]
    return stone + red + gold

def reduce_mural(path, w, h):
    src = Image.open(path).convert('RGB')
    if src.size != (w, h):
        src = src.resize((w, h), Image.LANCZOS)
    allowed = sorted(set(mural_ramps()))
    cache = {}
    out = []
    for y in range(h):
        row = []
        for x in range(w):
            c = src.getpixel((x, y))
            if c not in cache:
                r, g, b = c
                if b > r + 45 and b > 120:       # eye beams: fullbright ice blue
                    lum = (r + g + b) / 3
                    cache[c] = 244 if lum < 140 else (245 if lum < 200 else 246)
                else:
                    cache[c] = min(allowed, key=lambda i: (c[0] - PAL[i][0]) ** 2 * 3 + (c[1] - PAL[i][1]) ** 2 * 4 + (c[2] - PAL[i][2]) ** 2 * 2)
            row.append(cache[c])
        out.append(row)
    return out

def mural_seal():
    m = Model('mural_seal', 448, seed=37)
    # stele: base 0..8 (16 x 112), slab 8..120 (12 x 104), cap 120..128 (16 x 112)
    HX, HY = 6.0, 52.0
    MY0, MY1, MZ0, MZ1 = -45.5, 45.5, 13.0, 117.0       # mural 91 x 104 (7:8), recessed 1 unit
    RX = HX - 1.0
    MW, MH = 184, 208
    arts = [reduce_mural(os.path.join(MURAL_ART, 'mural_%s.png' % k), MW, MH) for k in ('a', 'b')]
    for k, side in enumerate((1, -1)):          # +X face shows mural a, -X face mural b
        rect = m.alloc(MW, MH)
        art = arts[k]
        for y in range(MH):
            for x in range(MW):
                m.put(rect[0] + x, rect[1] + y, art[y][x])
        sx = side * RX
        # seen from +X, image right is +Y; from -X it is -Y
        yl, yr = (MY0, MY1) if side > 0 else (MY1, MY0)
        quad = [(sx, yl, MZ1), (sx, yr, MZ1), (sx, yr, MZ0), (sx, yl, MZ0)]
        uvp = lambda u, v: (rect[0] + u * (MW - 1), rect[1] + v * (MH - 1))
        inside = (0, 0, 60)
        m.tri([quad[0], quad[1], quad[2]], [uvp(0, 0), uvp(1, 0), uvp(1, 1)], inside, 'mural%d' % k)
        m.tri([quad[0], quad[2], quad[3]], [uvp(0, 0), uvp(1, 1), uvp(0, 1)], inside, 'mural%d' % k)

    def stone(w, n, u, v, li=0, sd=0):
        l = lit(n)
        lvl = 0.3 + 0.55 * l + (0.08 if (int(w[1] / 7) + int(w[2] / 5)) % 4 == 0 else 0)
        return m.pick(STONE, lvl, 0.35)
    def frame(w, n, u, v, li=0, sd=0):
        # gold rule on the frame's inner edge, red in the corners
        return m.pick(STONE, 0.3 + 0.6 * lit(n), 0.3)
    # frame around each mural: front face of the slab minus the mural window, plus a 1-unit reveal
    for side in (1, -1):
        sx = side * HX; rx = side * RX
        inside = (0, 0, 64)
        outer = [(-HY, 8.0), (HY, 8.0), (HY, 120.0), (-HY, 120.0)]
        inner = [(MY0, MZ0), (MY1, MZ0), (MY1, MZ1), (MY0, MZ1)]
        for k in range(4):
            o0, o1 = outer[k], outer[(k + 1) % 4]; i0, i1 = inner[k], inner[(k + 1) % 4]
            quad = [(sx, o0[0], o0[1]), (sx, o1[0], o1[1]), (sx, i1[0], i1[1]), (sx, i0[0], i0[1])]
            m.quad_patch(quad, 1.0, lambda w, n, u, v: frame(w, n, u, v), 'frame%d_%d' % (side, k), inside)
            rev = [(sx, i0[0], i0[1]), (sx, i1[0], i1[1]), (rx, i1[0], i1[1]), (rx, i0[0], i0[1])]
            # the reveal faces the window: its solid side is away from the mural's centre
            my, mz = (i0[0] + i1[0]) / 2, (i0[1] + i1[1]) / 2
            ref = ((sx + rx) / 2, my + (my - 0.0) * 0.2, mz + (mz - 65.0) * 0.2)
            m.quad_patch(rev, 1.0, lambda w, n, u, v: m.pick(GOLD, 0.3 + 0.4 * lit(n), 0.2), 'reveal%d_%d' % (side, k), ref)
    # slab ends (the 12-unit-thick sides)
    for sy in (1, -1):
        quad = [(HX, sy * HY, 120.0), (-HX, sy * HY, 120.0), (-HX, sy * HY, 8.0), (HX, sy * HY, 8.0)]
        m.quad_patch(quad, 1.0, lambda w, n, u, v: stone(w, n, u, v), 'end%d' % sy, (0, 0, 64))
    # base and cap: chunky stacked boxes
    def base_p(w, n, u, v, li, sd):
        if sd < 4 and 2.0 <= w[2] < 6.0:
            return m.pick(RED, 0.3 + 0.5 * lit(n), 0.25) if int(w[1] + 100 if sd in (0, 2) else w[0] + 100) % 6 else m.pick(GOLD, 0.6, 0.1)
        return stone(w, n, u, v)
    m.stack([(0, 8, 56), (6, 8, 56), (8, 7, 54)], 1.0, base_p, 'base', top=True, bottom=True)
    def cap_p(w, n, u, v, li, sd):
        if sd < 4 and li == 1:
            return m.pick(GOLD, 0.35 + 0.55 * lit(n), 0.2)
        return stone(w, n, u, v)
    m.stack([(120, 6.5, 53), (121.5, 8, 56), (124.5, 8, 56), (126.5, 6, 50), (128, 3, 32)], 1.0, cap_p, 'cap', top=True)
    m.save()


BUILD = {'statue_seal': statue_seal, 'statue_iceseal': statue_iceseal, 'mural_seal': mural_seal}
if __name__ == '__main__':
    for name in sys.argv[1:] or BUILD:
        BUILD[name]()
