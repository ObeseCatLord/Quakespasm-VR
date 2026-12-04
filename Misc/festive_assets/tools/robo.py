#!/usr/bin/env python3
"""Festive enforcer-layout bodies (102 frames, the progs' enforcer animations play on them).
usage: robo.py floyd|walker|centurion src.mdl skin.png hat.png palette.lmp out.mdl"""
import sys, math
from PIL import Image
from hatlib import *

kind, src, skin_png, hat_png, palp, out = sys.argv[1:7]
pal = palette(palp)
h, skins, sw, sh, st, tris, frames = read_mdl(src)
byname = {n.rstrip(b'\0').decode(): v for n, v in frames}
def seq(prefix, n): return [byname['%s%d' % (prefix, i)] for i in range(1, n + 1)]
def resample(src, n): return [src[round(i * (len(src) - 1) / max(n - 1, 1))] for i in range(n)]
def cycle(src, n): return [src[(i * len(src)) // n] for i in range(n)]
def moved(v, dx=0, dy=0, dz=0): return [[p[0] + dx, p[1] + dy, p[2] + dz] for p in v]
def rotx(v, ang, pivot):  # roll about an axis along x through pivot (y, z)
    c, s = math.cos(ang), math.sin(ang)
    return [[p[0], pivot[0] + (p[1] - pivot[0]) * c - (p[2] - pivot[1]) * s, pivot[1] + (p[1] - pivot[0]) * s + (p[2] - pivot[1]) * c] for p in v]
def scaled(v, k): return [[p[0] * k, p[1] * k, (p[2] + 24) * k - 24] for p in v]  # feet stay at -24

ENF = [('stand', 7), ('walk', 16), ('run', 8), ('attack', 10), ('death', 14), ('fdeath', 11), ('paina', 4), ('painb', 5), ('painc', 8), ('paind', 19)]
hat_scale = None
if kind == 'floyd':
    walk, run, attack = seq('walk', 16), seq('run', 8), seq('attack', 9)
    paina, painb, painc, death = seq('paina', 6), seq('painb', 10), seq('painc', 14), seq('death', 16)
    lay = {'stand': [byname['idle1']] * 7, 'walk': walk, 'run': run, 'attack': resample(attack, 10), 'death': resample(death, 14),
           'fdeath': resample(death, 11), 'paina': resample(paina, 4), 'painb': resample(painb, 5), 'painc': resample(painc, 8),
           'paind': resample(painc, 19)}
    hat_spec = ('lid', 11.5, 25.0, -11.0)
elif kind == 'centurion':
    stand = seq('stand', 8)
    lay = {'stand': stand[:7], 'walk': cycle(stand, 16), 'run': cycle(stand, 8)}
    for p, n in ENF[3:]:
        lay[p] = seq(p, n)
    hat_spec = ('head', None, None, None)
elif kind == 'walker':
    K = 0.85
    stand = scaled(byname['stand1'], K)
    walk = [scaled(v, K) for v in seq('walk', 6)]
    wtwo = [scaled(v, K) for v in seq('wtwo', 6)]
    ymax = max(p[1] for p in stand)
    def topple(n, side):
        frames = []
        for i in range(n):
            t = min(1.0, (i + 1) / (n * 0.7))
            ang = side * (math.pi / 2) * (t * t)           # falls faster and faster
            bounce = 0 if t < 1 else 2.0 * math.sin((i - n * 0.7) * 1.3) * math.exp(-(i - n * 0.7) * 0.6)
            frames.append(moved(rotx(stand, ang, (side * ymax, -24.0)), dz=bounce))
        return frames
    def shake(n, amp):
        return [moved(stand, dx=-amp * math.sin(i * 2.1), dy=amp * 0.5 * math.sin(i * 3.3)) for i in range(n)]
    attack = [moved(stand, dx=(-3.0 if i in (4, 5, 6) else -1.5 if i in (3, 7) else 0)) for i in range(10)]  # recoil at the shot
    lay = {'stand': [stand] * 7, 'walk': cycle(walk, 16), 'run': cycle(wtwo, 8), 'attack': attack, 'death': topple(14, 1),
           'fdeath': topple(11, -1), 'paina': shake(4, 2), 'painb': shake(5, 2.5), 'painc': shake(8, 2), 'paind': shake(19, 1.5)}
    hat_spec = ('lid', 12.0, 25.0, -11.0)
else:
    raise SystemExit('kind?')

names, fverts = [], []
for prefix, n in ENF:
    fl = lay[prefix]
    assert len(fl) == n, (prefix, len(fl))
    for i, v in enumerate(fl):
        names.append(('%s%d' % (prefix, i + 1)).encode().ljust(16, b'\0')); fverts.append(v)
f0 = fverts[0]; nv = len(f0)
zt = max(v[2] for v in f0)
top = max(range(nv), key=lambda i: f0[i][2])
if hat_spec[0] == 'lid':
    fitset = [i for i in range(nv) if f0[i][2] > zt - 4]
    base = [sum(f0[i][0] for i in fitset) / len(fitset), sum(f0[i][1] for i in fitset) / len(fitset), zt - 2.5]
    r, hh, lean = hat_spec[1:]
else:  # a head: grow the circle until it holds enough vertices
    R = 7.0
    while True:
        fitset = [i for i in range(nv) if math.dist(f0[i], f0[top]) < R]
        crown = [i for i in fitset if f0[i][2] > zt - 3.0 * R / 7]
        if (len(fitset) >= 6 and len(crown) >= 3) or R > 14: break
        R += 1
    base = [sum(f0[i][0] for i in crown) / len(crown), sum(f0[i][1] for i in crown) / len(crown), zt - 3.0]
    r = min(max(max(math.hypot(f0[i][0] - base[0], f0[i][1] - base[1]) for i in fitset if f0[i][2] > zt - 5.5 * R / 7), 3.0), 6.5 * R / 7)
    r *= 0.93; hh, lean = 12.0 * max(1, r / 7), -8.5 * max(1, r / 7)
    print('head', len(fitset), 'r', round(r, 1), 'base', [round(x, 1) for x in base])
HAT_ROWS = 32
hv, hst, htris = hat_mesh(base, r, hh, lean, nv, sw, sh, HAT_ROWS)
nsh = sh + HAT_ROWS
img = Image.open(skin_png).convert('RGB').resize((sw, sh), Image.LANCZOS)
hat = Image.open(hat_png).convert('RGB').resize((sw, HAT_ROWS), Image.LANCZOS)
full = Image.new('RGB', (sw, nsh)); full.paste(img, (0, 0)); full.paste(hat, (0, sh))
skin = quantize_img(full, pal)
orig = skins[0]
for i in range(sw * sh):  # the original's fullbright pixels stay (lights, flames, visors)
    if orig[i] >= 224:
        skin[i] = orig[i]
P0 = [f0[i] for i in fitset]
outframes = []
for name, vs in zip(names, fverts):
    fit = horn(P0, [vs[i] for i in fitset])
    outframes.append((name, [list(v) for v in vs] + [fit(q) for q in hv]))
n = write_mdl(out, h, [skin], sw, nsh, st + hst, tris + htris, outframes)
print(out, len(st) + len(hst), 'verts', len(tris) + len(htris), 'tris', n, 'bytes')
