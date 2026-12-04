#!/usr/bin/env python3
"""Software render of MDL frames: mdlview.py model.mdl palette.lmp out.png frame,frame,... [yaw ...]"""
import os, sys, math, struct
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'workshop_assets'))  # mdltool.py
import mdltool

def render(m, pal, fi, yaw, pitch=12, size=256):
    sw, sh = m['sw'], m['sh']
    skin = np.array([pal[b] for b in m['skins'][0]], dtype=np.float32).reshape(sh, sw, 3)
    name, verts = m['frames'][fi]
    V = np.array(verts, dtype=np.float64)
    cy, sy = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
    cp, sp = math.cos(math.radians(pitch)), math.sin(math.radians(pitch))
    # camera looks along -X rotated by yaw (yaw 0 = looking at the model's front)
    x, y, z = V[:, 0], V[:, 1], V[:, 2]
    rx = cy * x + sy * y; ry = -sy * x + cy * y
    depth = rx * cp + z * sp; up = -rx * sp + z * cp
    allv = np.concatenate([np.array(f[1]) for f in m['frames']])
    ext = max(np.ptp(allv, axis=0)) * 0.62
    cen = (allv.max(0) + allv.min(0)) / 2
    sx = (-ry) / ext * size / 2 + size / 2
    syy = size / 2 - (up - cen[2] * cp) / ext * size / 2
    img = np.full((size, size, 3), 40, np.float32); zb = np.full((size, size), -1e9)
    for front, a, b, c in m['tris']:
        P = [(sx[i], syy[i], depth[i]) for i in (a, b, c)]
        UV = []
        for i in (a, b, c):
            s, t = m['st'][i][1], m['st'][i][2]
            if m['st'][i][0] and not front: s += sw // 2
            UV.append((s, t))
        e1 = V[b] - V[a]; e2 = V[c] - V[a]; n = np.cross(e2, e1); n /= (np.linalg.norm(n) or 1)
        light = 0.45 + 0.55 * max(0, n @ np.array([0.5 * cy + 0.3, 0.5 * sy + 0.4, 0.75]) / 1.1)
        xs = [p[0] for p in P]; ys = [p[1] for p in P]
        x0, x1 = max(int(min(xs)), 0), min(int(max(xs)) + 1, size)
        y0, y1 = max(int(min(ys)), 0), min(int(max(ys)) + 1, size)
        (ax, ay, az), (bx, by, bz), (qx, qy, qz) = P
        d = (bx - ax) * (qy - ay) - (qx - ax) * (by - ay)
        if abs(d) < 1e-9: continue
        for py in range(y0, y1):
            for px in range(x0, x1):
                u = ((px + .5 - ax) * (qy - ay) - (qx - ax) * (py + .5 - ay)) / d
                v = ((bx - ax) * (py + .5 - ay) - (px + .5 - ax) * (by - ay)) / d
                if u < 0 or v < 0 or u + v > 1: continue
                zz = az + u * (bz - az) + v * (qz - az)
                if zz <= zb[py, px]: continue
                zb[py, px] = zz
                s = UV[0][0] + u * (UV[1][0] - UV[0][0]) + v * (UV[2][0] - UV[0][0])
                t = UV[0][1] + u * (UV[1][1] - UV[0][1]) + v * (UV[2][1] - UV[0][1])
                img[py, px] = skin[min(int(t), sh - 1), min(int(s), sw - 1) % sw] * light
    return Image.fromarray(np.clip(img, 0, 255).astype(np.uint8))

if __name__ == '__main__':
    path, palp, out, frames = sys.argv[1:5]
    yaws = [float(a) for a in sys.argv[5:]] or [30]
    raw = open(palp, 'rb').read(); pal = [tuple(raw[i * 3:i * 3 + 3]) for i in range(256)]
    m = mdltool.parse(path)
    fl = [int(f) for f in frames.split(',')]
    S = 256
    sheet = Image.new('RGB', (S * len(fl), S * len(yaws)))
    for j, yw in enumerate(yaws):
        for i, f in enumerate(fl):
            sheet.paste(render(m, pal, f, yw, size=S), (i * S, j * S))
    sheet.save(out)
