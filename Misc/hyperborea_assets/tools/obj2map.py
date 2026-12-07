#!/usr/bin/env python3
"""obj2map.py in.obj out.map wad [scale]
A Blender OBJ (one object per convex brush, Z up, 1 Blender unit = 1 Quake unit) to a Quake .map
(Valve 220). Each object becomes one brush: its faces' planes, merged when coplanar; the face's
material name is its texture. Objects named detail_* go into func_detail_illusionary (seen, not
solid), clip_* into the world with the clip texture. Faces are textured world-aligned (box mapping
by the face's dominant axis) at the given scale (texels per unit; 1 = a 128 texture spans 128 units)."""
import sys, numpy as np
src, dst, wad = sys.argv[1:4]
tscale = float(sys.argv[4]) if len(sys.argv) > 4 else 1.0
V = []; objs = []; cur = None; mat = 'hb_stone'
for line in open(src):
    p = line.split()
    if not p: continue
    if p[0] == 'v': V.append([float(x) for x in p[1:4]])
    elif p[0] in ('o', 'g'):
        cur = {'name': p[1] if len(p) > 1 else 'obj', 'faces': []}; objs.append(cur)
    elif p[0] == 'usemtl': mat = p[1]
    elif p[0] == 'f':
        if cur is None: cur = {'name': 'obj', 'faces': []}; objs.append(cur)
        idx = [int(t.split('/')[0]) for t in p[1:]]
        cur['faces'].append(([i - 1 if i > 0 else len(V) + i for i in idx], mat))
V = np.array(V)
# OBJ from Blender with "Y up" export swaps axes; we expect Z up export (forward -Y, up Z)
def fmt(x):
    r = round(float(x), 3)
    return ('%d' % r) if r == int(r) else ('%.3f' % r)
def axes(n):
    a = np.abs(n)
    if a[2] >= a[0] and a[2] >= a[1]: return (1, 0, 0), (0, -1, 0)
    if a[0] >= a[1]: return (0, 1, 0), (0, 0, -1)
    return (1, 0, 0), (0, 0, -1)
world, detail, bad = [], [], []
for o in objs:
    pts = V[sorted({i for f, _ in o['faces'] for i in f})]
    planes = []
    for f, m in o['faces']:
        P = V[f]
        n = np.zeros(3)
        for i in range(len(P)): n += np.cross(P[i], P[(i + 1) % len(P)])  # Newell
        ln = np.linalg.norm(n)
        if ln < 1e-6: continue
        n /= ln; d = float(np.dot(n, P.mean(0)))
        if any(np.dot(n, q[0]) > 0.9999 and abs(d - q[1]) < 0.05 for q in planes): continue
        planes.append((n, d, m, P))
    if len(planes) < 4: bad.append(o['name']); continue
    # convex: every vertex behind every plane
    if max(float(np.max(pts @ n - d)) for n, d, m, P in planes) > 0.5:
        bad.append(o['name'] + ' (not convex)'); continue
    lines = []
    for n, d, m, P in planes:
        # three spread points on the face, ordered so (p0-p1)x(p2-p1) points out
        a = P[0]; b = P[np.argmax(np.linalg.norm(P - a, axis=1))]
        c = P[np.argmax(np.linalg.norm(np.cross(P - a, b - a), axis=1))]
        p0, p1, p2 = a, b, c
        if np.dot(np.cross(p0 - p1, p2 - p1), n) < 0: p1, p2 = p2, p1
        tex = 'clip' if o['name'].startswith('clip_') else m
        u, v = axes(n)
        lines.append(' '.join('( %s %s %s )' % tuple(fmt(x) for x in q) for q in (p0, p1, p2)) +
                     f' {tex} [ {u[0]} {u[1]} {u[2]} 0 ] [ {v[0]} {v[1]} {v[2]} 0 ] 0 {fmt(1/tscale)} {fmt(1/tscale)}')
    (detail if o['name'].startswith('detail_') else world).append(lines)
with open(dst, 'w') as f:
    f.write('{\n"classname" "worldspawn"\n"wad" "%s"\n"mapversion" "220"\n"_minlight" "48"\n"_dirt" "1"\n"_dirtscale" "1.5"\n' % wad)
    for b in world: f.write('{\n' + '\n'.join(b) + '\n}\n')
    f.write('}\n')
    if detail:
        f.write('{\n"classname" "func_detail_illusionary"\n')
        for b in detail: f.write('{\n' + '\n'.join(b) + '\n}\n')
        f.write('}\n')
lo, hi = V.min(0), V.max(0)
print(f'{len(world)} solid brushes, {len(detail)} detail, bounds {lo.round()} .. {hi.round()}')
if bad: print('skipped:', ', '.join(bad))
