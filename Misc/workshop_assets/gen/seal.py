"""v_seal: a glowing Baikal seal (nerpa) held in both hands; it fires the lightning beam from its eyes.

Same conventions as v_lavagun (+X forward, +Y left, +Z up, 1 unit = 1 Quake unit, view origin at 0,0,0,
model inside the lavagun's box). Frames: idle1..idle8 (wriggle loop) then fire1..fire4 (head raised and
held still, eyes wide, mouth open, body squirming). Everything forward of the neck is identical in the
four fire frames, so the eye centres do not move while firing.

The body is one loft of elliptical rings along X; eyes, mouth and the four flippers are separate pieces so
they can be animated. The coat is a Baikal seal's: a dark brownish silver-grey back shading to a pale silver belly,
with the fine fur strokes of a generated swatch (../v_seal/baikal_fur.png, a seamless texture from an image model;
hash noise without it) and a faint sheen of fullbright silver along the back, each pixel the nearest non-fullbright
palette colour. Eyes are big and black (0-2) with a fullbright iris ring of alternating 251/254 (reads pink-red)
and 254 catchlights."""
import math, os, sys
from kit import *

FUR = [6, 7, 8, 9, 10]            # flippers and tail: darker greys
SWATCH = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'v_seal', 'baikal_fur.png')
_swatch = None
def fur_detail(ix, iy):
    """the swatch's lightness about its mean (-1..1), tiled at one swatch pixel per skin pixel"""
    global _swatch
    if _swatch is None:
        try:
            im = Image.open(SWATCH).convert('L')
            px = list(im.getdata()); mean = sum(px) / len(px); dev = (sum((p - mean) ** 2 for p in px) / len(px)) ** 0.5 or 1
            _swatch = (im.width, im.height, [(p - mean) / (2.5 * dev) for p in px])
        except OSError:
            _swatch = False
    if not _swatch:
        return None
    w, h, d = _swatch
    return max(-1.0, min(1.0, d[(iy % h) * w + (ix % w)]))
_near = {}
def nearest(rgb):
    """nearest non-fullbright palette colour, weighted for the eye"""
    key = tuple(int(c) // 3 for c in rgb)
    if key not in _near:
        best, bd = 0, 1 << 30
        for i in range(224):
            p = PAL[i]
            d = (p[0] - rgb[0]) ** 2 * 3 + (p[1] - rgb[1]) ** 2 * 4 + (p[2] - rgb[2]) ** 2 * 2
            if d < bd: best, bd = i, d
        _near[key] = best
    return _near[key]
BACK, FLANK, BELLY = (58, 56, 52), (112, 110, 104), (176, 176, 172)   # a nerpa's coat
DARK = [0, 1, 2, 3]
CREAM = [160, 14, 15]
SKIN = [7, 8, 9, 10]

def add(a, b): return tuple(x + y for x, y in zip(a, b))
def sub(a, b): return tuple(x - y for x, y in zip(a, b))
def mul(a, s): return tuple(x * s for x in a)
def dotp(a, b): return sum(x * y for x, y in zip(a, b))
def cross(a, b): return (a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0])
def unit(a):
    l = math.sqrt(dotp(a, a)) or 1.0
    return mul(a, 1.0 / l)
def rot(p, axis, deg, piv=(0, 0, 0)):
    """Rodrigues rotation of p about axis through piv"""
    k = unit(axis); a = math.radians(deg); c, s = math.cos(a), math.sin(a)
    v = sub(p, piv)
    r = add(add(mul(v, c), mul(cross(k, v), s)), mul(k, dotp(k, v) * (1 - c)))
    return add(r, piv)
def smooth(e0, e1, x):
    t = min(max((x - e0) / (e1 - e0), 0.0), 1.0)
    return t * t * (3 - 2 * t)

# ---- body stations: x, half-width, top height, bottom depth, centre z
ST = [(-11.0, 1.6, 1.3, 1.1, -12.4),
      (-9.0, 3.3, 2.9, 2.4, -12.6),
      (-6.0, 5.5, 4.7, 4.0, -12.7),
      (-2.0, 6.8, 5.6, 5.0, -12.6),
      (2.5, 7.2, 6.0, 5.4, -12.4),
      (7.0, 6.7, 5.7, 5.2, -12.0),
      (10.5, 5.7, 5.2, 4.7, -11.5),
      (12.8, 5.2, 5.0, 4.4, -11.0),     # neck
      (15.2, 5.4, 5.2, 4.3, -10.4),
      (17.6, 5.2, 5.0, 4.0, -10.2),     # widest part of the head
      (19.8, 4.4, 4.3, 3.5, -10.3),     # face, eyes here
      (21.3, 3.2, 2.9, 2.7, -10.9),     # muzzle / whisker pads
      (22.6, 2.5, 2.1, 2.3, -11.3),
      (23.5, 1.6, 1.4, 1.6, -11.4)]
TIP = (24.0, 0.0, -11.3)              # nose tip
N = 12                                # sides per ring
X0, X1 = ST[0][0], TIP[0]

def station(x):
    """interpolated (ry, rzt, rzb, cz) of the smooth body at x"""
    if x >= ST[-1][0]:
        f = 1.0 - (x - ST[-1][0]) / (TIP[0] - ST[-1][0])
        s = ST[-1]
        return (s[1] * f, s[2] * f, s[3] * f, s[4] + (TIP[2] - s[4]) * (1 - f))
    x = max(x, ST[0][0])
    for a, b in zip(ST, ST[1:]):
        if a[0] <= x <= b[0]:
            t = (x - a[0]) / (b[0] - a[0])
            return tuple(a[i] + (b[i] - a[i]) * t for i in range(1, 5))
def surf(x, th):
    ry, rt, rb, cz = station(x)
    return (x, ry * math.cos(th), cz + (rt if math.sin(th) > 0 else rb) * math.sin(th))
def ring(s):
    x, ry, rt, rb, cz = s
    out = []
    for j in range(N):
        th = -math.pi / 2 + 2 * math.pi * j / N
        out.append((x, ry * math.cos(th), cz + (rt if math.sin(th) > 0 else rb) * math.sin(th)))
    return out
def inside(p):
    ry, rt, rb, cz = station(p[0])
    if ry <= 0: return False
    dz = p[2] - cz; rz = rt if dz > 0 else rb
    return (p[1] / ry) ** 2 + (dz / rz) ** 2 < 1.0
def hit(c, d):
    """first point leaving the smooth body along the ray c + t d"""
    t = 0.0
    while inside(add(c, mul(d, t))): t += 0.01
    return add(c, mul(d, t))

HEADC = (16.5, 0.0, -10.2)
EYE_DIR = unit((0.73, 0.52, 0.44))     # left eye; right eye mirrors y
EYE_R = 1.4
MOUTHC = (22.2, 0.0, -11.3); MOUTH_DIR = unit((0.6, 0.0, -0.8))
def eye_frame(side):
    d = (EYE_DIR[0], EYE_DIR[1] * side, EYE_DIR[2])
    s = hit(HEADC, d)
    a = unit(cross(d, (0, 0, 1))); b = unit(cross(a, d))   # ring axes in the tangent plane
    return s, d, a, b
EYES = {1: eye_frame(1), -1: eye_frame(-1)}
def eye_apex(side, scale=1.0):
    s, d, a, b = EYES[side]
    return add(s, mul(d, 0.45 * scale))

def flat(m, O, S, W, outline, th, rT, rB, grp):
    """flat closed prism: outline (s, w) convex, along axes S (length) and W (width) from O, thickness th"""
    Nn = unit(cross(S, W))
    if Nn[2] < 0: Nn = mul(Nn, -1)                      # top (rT) always faces up
    smin = min(p[0] for p in outline); smax = max(p[0] for p in outline)
    wmin = min(p[1] for p in outline); wmax = max(p[1] for p in outline)
    uv = lambda p: ((p[0] - smin) / (smax - smin), (p[1] - wmin) / (wmax - wmin))
    P = lambda p, t: add(add(O, mul(S, p[0])), add(mul(W, p[1]), mul(Nn, t)))
    top = [P(p, th / 2) for p in outline]; bot = [P(p, -th / 2) for p in outline]
    cen = add(O, add(mul(S, (smin + smax) / 2), mul(W, (wmin + wmax) / 2)))
    n = len(outline)
    for k in range(1, n - 1):
        idx = (0, k, k + 1)
        m.tri([top[i] for i in idx], rT, [uv(outline[i]) for i in idx], cen, grp=grp)
        m.tri([bot[i] for i in idx], rB, [uv(outline[i]) for i in idx], cen, grp=grp)
    for k in range(n):
        k1 = (k + 1) % n
        u0, u1 = uv(outline[k]), uv(outline[k1])
        m.tri([top[k], top[k1], bot[k1]], rT, [u0, u1, u1], cen, grp=grp)
        m.tri([top[k], bot[k1], bot[k]], rT, [u0, u1, u0], cen, grp=grp)

# flipper rigs: root, length axis, width axis (left side; right mirrors y)
FF_O = (9.0, 4.3, -14.6); FF_S = unit((-0.4, 0.72, -0.56))
FF_W = unit(sub((1, 0, 0), mul(FF_S, FF_S[0])))
FF_OUT = [(0, -1.2), (2.2, -1.6), (4.1, -1.4), (5.1, -0.7), (5.3, 0.2), (4.6, 1.1), (2.2, 1.4), (0, 1.1)]
RF_O = (-10.2, 0.8, -12.3); RF_S = unit((-1.0, 0.36, 0.05))
RF_W = unit(cross((0, 0, 1), RF_S))
RF_OUT = [(0, -0.8), (2.6, -1.3), (5.2, -2.5), (6.1, -1.6), (6.4, 0.0), (6.1, 1.6), (5.2, 2.5), (2.6, 1.3), (0, 0.8)]
def mir(v): return (v[0], -v[1], v[2])

def seal():
    m = M('v_seal', 256, 128, bg=13)
    rng = m.rng
    R_body = (0, 0, 194, 98); R_tail = (194, 0, 14, 14); R_eye = (208, 0, 24, 24); R_mouth = (232, 0, 14, 14)
    R_ffT = (194, 24, 30, 22); R_ffB = (224, 24, 30, 22); R_rfT = (194, 48, 30, 30); R_rfB = (224, 48, 30, 30)
    eyeL, eyeR = eye_apex(1), eye_apex(-1)

    # ---------------- skin: body
    def hn(i, j, k=0):
        """cheap hash noise 0..1"""
        h = (i * 374761393 + j * 668265263 + k * 2147483647) & 0xffffffff
        h = ((h ^ (h >> 13)) * 1274126177) & 0xffffffff
        return (h & 0xffff) / 65535.0
    def body(u, v, ix, iy):
        x = X0 + u * (X1 - X0); th = -math.pi / 2 + 2 * math.pi * v
        ry, rt, rb, cz = station(x)
        p = surf(x, th)
        nz = math.sin(th) * (ry / max(rt if math.sin(th) > 0 else rb, 0.01))
        ny = math.cos(th)
        nn = math.hypot(nz, ny) or 1; nz /= nn; ny /= nn
        r = hn(ix, iy)
        blob = hn(ix // 3, iy // 2, 7)                     # clumpy fur noise (3x2 pixel clumps)
        # nose: small black inverted triangle on top of the snout tip, glossy dot
        if x > 22.9 and nz > -0.15 and abs(ny) < 0.75 - 0.3 * (23.9 - x):
            if x < 23.4 and nz > 0.75 and abs(ny) < 0.25: return 7
            return DARK[0] if r < 0.6 else DARK[1]
        # philtrum and mouth line
        if x > 22.7 and -0.55 < nz < -0.15 and abs(ny) < 0.12: return 4
        if 21.3 < x < 23.6 and abs(nz - (-0.55 - 0.18 * (23.6 - x))) < 0.1 and abs(ny) < 0.85: return 5
        # eyes: dark socket around each eye disc
        for e in (eyeL, eyeR):
            d = math.dist(p, e)
            if d < EYE_R + 0.35: return DARK[2] if r < 0.7 else 4
            if d < EYE_R + 0.75: return 9 if r < 0.5 else 10
        # little eyebrow whiskers
        for side in (1, -1):
            s0 = EYES[side][0]
            for (ox, oz) in ((-0.7, 2.05), (0.2, 2.2)):
                if math.dist(p, (s0[0] + ox, s0[1] * 0.92, s0[2] + oz)) < 0.3: return 5
        # whisker pads: cream with rows of dark whisker dots
        if 21.0 < x < 23.6 and -0.6 < nz < 0.5 and abs(ny) > 0.2:
            if ix % 3 == 0 and iy % 3 == 1 and 21.5 < x < 23.3: return 5
            return nearest(tuple(c * (0.95 + 0.1 * r) for c in BELLY))     # pale silver muzzle
        # whiskers trailing back from the pads
        if 19.0 < x < 21.2 and abs(ny) > 0.55 and -0.6 < nz < 0.1:
            for wz in (-0.45, -0.2, 0.05):
                if abs(nz - wz + (21.2 - x) * 0.05) < 0.03: return 8
        # the coat: dark back, silver flanks and belly, the swatch's fur strokes, a faint silver sheen
        t = min(max((1.0 - nz) / 2.0, 0.0), 1.0)                                    # 0 on the back, 1 under the belly
        col = [BACK[k] + (FLANK[k] - BACK[k]) * min(t * 2, 1) for k in range(3)] if t < 0.5 else \
              [FLANK[k] + (BELLY[k] - FLANK[k]) * (t * 2 - 1) for k in range(3)]
        det = fur_detail(ix, iy)
        if det is None:
            det = (blob - 0.5) * 0.8 + (hn(ix, iy) - 0.5) * 0.5
        shade = 1.0 + 0.32 * det
        if t < 0.35 and hn(ix // 4, iy // 3, 21) > 0.86: shade *= 0.8                # faint darker mottling on the back
        if t < 0.3 and det > 0.75 and hn(ix, iy, 9) < 0.35:
            return (254 if hn(ix, iy, 12) < 0.5 else 253, True)                      # sheen: the seal glows
        return nearest(tuple(min(255, c * shade) for c in col))
    m.paint(R_body, body)
    m.paint(R_tail, lambda u, v, ix, iy: m.pick(FUR, 0.5 + 0.3 * math.hypot(u - .5, v - .5), 0.4))

    # ---------------- skin: eyes (black, red-white fullbright iris glow, catchlights)
    def eye(u, v, ix, iy):
        x, y = (u - 0.5) * 2, (v - 0.5) * 2
        r = math.hypot(x, y)
        if r > 0.92: return 1
        if math.hypot(x + 0.28, y + 0.3) < 0.24: return (254, True)               # big catchlight
        if math.hypot(x - 0.32, y - 0.28) < 0.11: return (254, True)
        if 0.6 < r <= 0.76: return (251 if (ix + iy) % 2 else 254, True)
        if 0.76 < r <= 0.92: return 2
        return 0
    m.paint(R_eye, eye)
    m.paint(R_mouth, lambda u, v, ix, iy: 146 if math.hypot(u - .5, v - .35) < 0.3 else (151 if math.hypot(u - .5, v - .5) < 0.45 else 154))

    # ---------------- skin: flippers
    def flip(claws, tip, glow):
        def fn(u, v, ix, iy):
            if u > tip + 0.1 and claws(v): return 3
            if u > tip: return m.pick(SKIN + [11, 12], 0.75, 0.2)
            if hn(ix, iy, 11) < glow * (1 - u): return (254 if hn(ix, iy, 12) < 0.7 else 253, True)
            return m.pick(FUR, 0.85 - 0.3 * u, 0.15)
        return fn
    m.paint(R_ffT, flip(lambda v: int(v * 10) % 2 == 1 and 0.1 < v < 0.9, 0.78, 0.12))
    m.paint(R_ffB, flip(lambda v: False, 0.7, 0.0))
    m.paint(R_rfT, flip(lambda v: abs(v - 0.5) < 0.04 or abs(abs(v - 0.5) - 0.24) < 0.04, 0.72, 0.12))
    m.paint(R_rfB, flip(lambda v: False, 0.6, 0.0))

    # ---------------- geometry: body loft, tail cap, nose cone
    rings = [ring(s) for s in ST]
    us = [((a[0] - X0) / (X1 - X0), (b[0] - X0) / (X1 - X0)) for a, b in zip(ST, ST[1:])]
    m.loft(rings, R_body, us=us, grp='body')
    m.fan(rings[0], R_tail, (1, 2), (X0 + 1.5, 0, ST[0][4]), grp='body')
    u_last = us[-1][1]
    cen = (ST[-1][0] - 1.0, 0, ST[-1][4])
    for j in range(N):
        j1 = (j + 1) % N
        m.tri([rings[-1][j], rings[-1][j1], TIP], R_body, [(u_last, j / N), (u_last, (j + 1) / N), (1.0, (j + 0.5) / N)], cen, grp='body')

    # ---------------- eyes: shallow domes on the head
    for side, g in ((1, 'eyeL'), (-1, 'eyeR')):
        s, d, a, b = EYES[side]
        base = add(s, mul(d, -0.12)); apex = eye_apex(side)
        rr = [add(base, add(mul(a, EYE_R * math.cos(2 * math.pi * k / 8)), mul(b, EYE_R * math.sin(2 * math.pi * k / 8)))) for k in range(8)]
        for k in range(8):
            k1 = (k + 1) % 8
            uvs = [(0.5, 0.5)] + [(0.5 + 0.5 * math.cos(2 * math.pi * q / 8) * side, 0.5 - 0.5 * math.sin(2 * math.pi * q / 8)) for q in (k, k1)]
            m.tri([apex, rr[k], rr[k1]], R_eye, uvs, HEADC, grp=g)

    # ---------------- mouth: a dark pink oval below the nose, closed (collapsed inside) except when firing
    ms = hit(MOUTHC, MOUTH_DIR)
    ma = (0, 1, 0); mb = unit(cross(MOUTH_DIR, ma))
    mr = [add(add(ms, mul(MOUTH_DIR, 0.08)), add(mul(ma, 1.0 * math.cos(2 * math.pi * k / 6)), mul(mb, 0.45 * math.sin(2 * math.pi * k / 6)))) for k in range(6)]
    for k in range(1, 5):
        idx = (0, k, k + 1)
        m.tri([mr[i] for i in idx], R_mouth, [(0.5 + 0.5 * math.cos(2 * math.pi * i / 6), 0.5 - 0.5 * math.sin(2 * math.pi * i / 6)) for i in idx], MOUTHC, grp='mouth')

    # ---------------- flippers
    flat(m, FF_O, FF_S, FF_W, FF_OUT, 0.8, R_ffT, R_ffB, 'ffL')
    flat(m, mir(FF_O), mir(FF_S), mir(FF_W), FF_OUT, 0.8, R_ffT, R_ffB, 'ffR')
    flat(m, RF_O, RF_S, RF_W, RF_OUT, 0.5, R_rfT, R_rfB, 'rfL')
    flat(m, mir(RF_O), mir(RF_S), mir(RF_W), RF_OUT, 0.5, R_rfT, R_rfB, 'rfR')

    # ---------------- animation
    HP = (11.0, 0.0, -11.2)               # neck pivot
    ZOFF = -0.8                            # whole model sits a little lower than modelled (top level with the lavagun)
    def pose(P):
        def head(p):
            q = rot(p, (0, 0, 1), P['yaw'], HP)
            q = rot(q, (0, 1, 0), -P['pitch'], HP)        # positive pitch lifts the nose
            q = rot(q, (1, 0, 0), P['roll'], HP)
            return add(q, P['lift'])
        def sway(x):
            return P['sway'](x)
        def fn(p, g):
            x0 = p[0]
            side = 1 if p[1] >= 0 else -1
            if g in ('ffL', 'ffR', 'rfL', 'rfR'):
                left = g.endswith('L')
                q = p if left else mir(p)
                if g[0] == 'f':
                    O, S, raise_, sweep = FF_O, FF_S, P['ff_raise'][0 if left else 1], P['ff_sweep'][0 if left else 1]
                else:
                    O, S, raise_, sweep = RF_O, RF_S, P['rf_raise'][0 if left else 1], P['rf_sweep'][0 if left else 1]
                q = rot(q, cross(S, (0, 0, 1)), raise_, O)       # + lifts the tip
                q = rot(q, (0, 0, 1), sweep, O)                 # + swings the tip forward/outward
                p = q if left else mir(q)
                x0 = O[0]
            if g in ('eyeL', 'eyeR'):
                sd = 1 if g == 'eyeL' else -1
                c = EYES[sd][0]
                p = add(c, mul(sub(p, c), P['eye']))
            if g == 'mouth':
                p = add(ms, mul(sub(p, ms), P['mouth'])) if P['mouth'] > 0.01 else add(MOUTHC, (-0.5, 0, 0))
            # breathing (body only), head, sway
            if g == 'body' and P['breath']:
                ry, rt, rb, cz = station(x0)
                k = P['breath'] * smooth(-10, -4, x0) * (1 - smooth(8, 12, x0))
                p = (p[0], p[1] * (1 + k), cz + (p[2] - cz) * (1 + k))
            w = 1.0 if g in ('eyeL', 'eyeR', 'mouth') else smooth(9.0, 13.0, x0)
            if w > 0:
                h = head(p); p = add(p, mul(sub(h, p), w))
            dy = sway(x0); dz = P['bob'](x0)
            psi = math.atan((sway(x0 + 0.5) - sway(x0 - 0.5)) / 1.0)
            return (p[0] - (p[1]) * math.sin(psi) * 0.6, p[1] * math.cos(psi) + dy, p[2] + dz + ZOFF)
        return fn

    frames = []
    for i in range(8):
        t = 2 * math.pi * i / 8
        P = dict(
            yaw=-7.0 * math.sin(t), pitch=4.0 * math.sin(2 * t), roll=6.0 * math.cos(t), lift=(0, 0, 0.25 * math.sin(2 * t)),
            sway=lambda x, t=t: (1.3 * math.sin(t) * math.tanh((x - 3.0) / 7.0) + 0.45 * math.sin(2 * t - 0.25 * x) * min(1.0, abs(x - 3.0) / 6.0) * (1 if x < 3 else 0.3)),
            bob=lambda x, t=t: 0.45 * math.sin(2 * t + 0.5) * (1 - smooth(-10, -2, x)),
            ff_raise=(24 * math.sin(t), 24 * math.sin(t + math.pi)), ff_sweep=(14 * math.cos(t), 14 * math.cos(t + math.pi)),
            rf_raise=(26 * math.sin(2 * t), 26 * math.sin(2 * t + 0.6)), rf_sweep=(8 * math.sin(t), -8 * math.sin(t)),
            eye=1.0, mouth=0.0, breath=0.05 * math.sin(2 * t))
        frames.append(('idle%d' % (i + 1), pose(P)))
    for j in range(4):
        t = 2 * math.pi * j / 4
        P = dict(
            yaw=0.0, pitch=0.0, roll=0.0, lift=(0.6, 0.0, 1.1),
            sway=lambda x, t=t: 0.7 * math.sin(t) * math.tanh((x - 3.0) / 5.0) * (1 - smooth(4.0, 9.0, x)) + 0.35 * math.cos(2 * t) * min(1.0, abs(x - 3.0) / 6.0) * (1 - smooth(4.0, 9.0, x)),
            bob=lambda x, t=t: 0.4 * math.cos(2 * t) * (1 - smooth(-4.0, 4.0, x)),
            ff_raise=(30 + 10 * math.sin(t), 30 + 10 * math.sin(t + math.pi)), ff_sweep=(22, 22),
            rf_raise=(28 * (1 if j % 2 else -1), 28 * (-1 if j % 2 else 1)), rf_sweep=(-18, -18),
            eye=1.22, mouth=1.0, breath=0.0)
        frames.append(('fire%d' % (j + 1), pose(P)))
    m.save(frames)
    # report eye apexes in the fire frames (rest apex moved like the eye group)
    for nm, fn in frames[8:9]:
        for side, g in ((1, 'eyeL'), (-1, 'eyeR')):
            print('  %s %s apex %s' % (nm, g, tuple(round(c, 2) for c in fn(eye_apex(side), g))))

if len(sys.argv) < 2 or 'v_seal' in sys.argv[1:] or 'seal' in sys.argv[1:]:
    seal()
