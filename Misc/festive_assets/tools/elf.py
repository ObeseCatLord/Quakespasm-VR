#!/usr/bin/env python3
"""Prototype of the engine's elf transform: soldier/enforcer.mdl -> elf mdl (recolour + hat).
usage: elf.py in.mdl out.mdl palette.lmp [tunic=green|red]"""
import struct, sys, math

HDR = '<4si3f3ff3fiiiiiiiif'

def load(path):
    d = open(path, 'rb').read()
    h = list(struct.unpack_from(HDR, d, 0))
    scale, origin = h[2:5], h[5:8]
    nskins, sw, sh, nv, nt, nf = h[12:18]
    off = struct.calcsize(HDR)
    skins = []
    for _ in range(nskins):
        g = struct.unpack_from('<i', d, off)[0]; off += 4
        assert g == 0
        skins.append(bytearray(d[off:off + sw * sh])); off += sw * sh
    st = [list(struct.unpack_from('<iii', d, off + 12 * i)) for i in range(nv)]; off += 12 * nv
    tris = [list(struct.unpack_from('<iiii', d, off + 16 * i)) for i in range(nt)]; off += 16 * nt
    frames = []
    for _ in range(nf):
        t = struct.unpack_from('<i', d, off)[0]; off += 4
        assert t == 0
        off += 8; name = d[off:off + 16]; off += 16
        vs = []
        for i in range(nv):
            q = d[off + 4 * i:off + 4 * i + 4]
            vs.append([q[a] * scale[a] + origin[a] for a in range(3)] + [q[3]])
        off += 4 * nv
        frames.append((name, vs))
    return dict(h=h, skins=skins, sw=sw, sh=sh, st=st, tris=tris, frames=frames)

def sub(a, b): return [a[i] - b[i] for i in range(3)]
def dot(a, b): return sum(a[i] * b[i] for i in range(3))
def norm(a):
    l = math.sqrt(dot(a, a)) or 1
    return [x / l for x in a]

def horn(P, Q):
    """rotation (as 3x3) + translation that best maps points P onto Q (Horn's quaternion method)."""
    n = len(P)
    cp = [sum(p[i] for p in P) / n for i in range(3)]
    cq = [sum(q[i] for q in Q) / n for i in range(3)]
    S = [[0.0] * 3 for _ in range(3)]
    for p, q in zip(P, Q):
        a, b = sub(p, cp), sub(q, cq)
        for i in range(3):
            for j in range(3):
                S[i][j] += a[i] * b[j]
    (xx, xy, xz), (yx, yy, yz), (zx, zy, zz) = S
    N = [[xx + yy + zz, yz - zy, zx - xz, xy - yx],
         [yz - zy, xx - yy - zz, xy + yx, zx + xz],
         [zx - xz, xy + yx, -xx + yy - zz, yz + zy],
         [xy - yx, zx + xz, yz + zy, -xx - yy + zz]]
    c = sum(abs(N[i][j]) for i in range(4) for j in range(4)) + 1e-6
    for i in range(4): N[i][i] += c
    v = [1.0, 0.0, 0.0, 0.0]
    for _ in range(200):
        w = [sum(N[i][j] * v[j] for j in range(4)) for i in range(4)]
        l = math.sqrt(sum(x * x for x in w)); v = [x / l for x in w]
    q0, qx, qy, qz = v
    R = [[1 - 2 * (qy * qy + qz * qz), 2 * (qx * qy - q0 * qz), 2 * (qx * qz + q0 * qy)],
         [2 * (qx * qy + q0 * qz), 1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz - q0 * qx)],
         [2 * (qx * qz - q0 * qy), 2 * (qy * qz + q0 * qx), 1 - 2 * (qx * qx + qy * qy)]]
    return R, cp, cq

def apply(R, cp, cq, p):
    a = sub(p, cp)
    return [sum(R[i][j] * a[j] for j in range(3)) + cq[i] for i in range(3)]

def main():
    src, out, palp = sys.argv[1:4]
    tunic = sys.argv[4] if len(sys.argv) > 4 else 'green'
    pal = open(palp, 'rb').read()
    m = load(src)
    sw, sh, st, tris = m['sw'], m['sh'], m['st'], m['tris']
    f0 = m['frames'][0][1]
    nv = len(f0)
    # --- the head: everything near the topmost vertex of the first (standing) frame
    top = max(range(nv), key=lambda i: f0[i][2])
    T = f0[top]
    R = 7.0
    while True:
        head = [i for i in range(nv) if math.dist(f0[i][:3], T[:3]) < R]
        crown = [i for i in head if f0[i][2] > T[2] - 3.0 * R / 7.0]
        if (len(head) >= 6 and len(crown) >= 3) or R > 14: break
        R += 1.0
    base = [sum(f0[i][a] for i in crown) / len(crown) for a in range(3)]
    base[2] = T[2] - 1.5
    r = max(math.hypot(f0[i][0] - base[0], f0[i][1] - base[1]) for i in head if f0[i][2] > T[2] - 5.5 * R / 7.0)
    r = min(max(r, 3.0), 6.5 * R / 7.0)
    print('head verts', len(head), 'crown', len(crown), 'base', [round(x, 1) for x in base], 'r', round(r, 2))
    # --- hat in frame-0 space: rings (radius, height, backward lean)
    K = 8
    rings = [(r * 1.12, -1.0), (r * 1.12, 1.5), (r * 0.62, 6.5), (r * 0.30, 12.0)]
    lean = [0.0, 0.0, -1.5, -4.5]
    hat = []
    for k, (rad, z) in enumerate(rings):
        for j in range(K):
            a = 2 * math.pi * j / K
            hat.append([base[0] + lean[k] + rad * math.cos(a), base[1] + rad * math.sin(a), base[2] + z])
    tip = [base[0] - 10.0, base[1], base[2] + 14.5]
    hat.append(tip)
    pom = []
    for d in ((1.6, 0, 0), (-1.6, 0, 0), (0, 1.6, 0), (0, -1.6, 0), (0, 0, 1.6), (0, 0, -1.6)):
        pom.append([tip[i] + d[i] for i in range(3)])
    hat += pom
    # skin rows added below: 6 red rows then 4 white rows
    RED_ROWS, WHITE_ROWS = 6, 4
    nsh = sh + RED_ROWS + WHITE_ROWS
    def red_st(j, k):   # s across, t by ring
        return [0, int((j + 0.5) * (sw - 1) / K), sh + min(k, RED_ROWS - 1)]
    white = lambda j: [0, int((j + 0.5) * (sw - 1) / K), sh + RED_ROWS + 1 + (j % 3)]
    hst = []
    for k in range(4):
        for j in range(K):
            hst.append(white(j) if k < 2 else red_st(j, 2 + k * 1))
    hst.append(red_st(0, 5))
    for j in range(6):
        hst.append(white(j))
    htris = []
    b = nv
    def ring(k, j): return b + k * K + (j % K)
    for k in range(3):
        for j in range(K):
            # outward faces, Quake clockwise seen from outside
            a0, a1, c0, c1 = ring(k, j), ring(k, j + 1), ring(k + 1, j), ring(k + 1, j + 1)
            htris += [[1, a0, c0, a1], [1, a1, c0, c1]]
    t = b + 4 * K
    for j in range(K):
        htris.append([1, ring(3, j), t, ring(3, j + 1)])
    # under-brim cap so the brim is not see-through from below
    for j in range(1, K - 1):
        htris.append([1, ring(0, 0), ring(0, j + 1), ring(0, j)])
    p = t + 1  # pompom octahedron: +x,-x,+y,-y,+z,-z
    for (x, y) in ((0, 2), (2, 1), (1, 3), (3, 0)):
        htris.append([1, p + x, p + 4, p + y])
        htris.append([1, p + y, p + 5, p + x])
    # --- skins: recolour by body part
    labels = bytearray(sw * sh)  # 0 keep, 1 tunic, 2 trousers, 3 belt, 4 boots
    zmin = min(v[2] for v in f0); zmax = T[2]; H = zmax - zmin
    hip = zmin + H * 0.46; boot = zmin + H * 0.14
    ys = sorted(abs(v[1]) for v in f0 if v[2] > hip and v[2] < zmax - 9)
    body_w = ys[int(len(ys) * 0.55)]
    xs_t = sorted(v[0] for v in f0 if hip < v[2] < zmax - 9 and abs(v[1]) < body_w)
    front_x = xs_t[int(len(xs_t) * 0.8)]
    for front, a, bb, c in tris:
        P = [f0[i] for i in (a, bb, c)]
        cx = sum(q[0] for q in P) / 3
        cz = sum(q[2] for q in P) / 3; cy = sum(abs(q[1]) for q in P) / 3
        if any(i in head for i in (a, bb, c)) and cz > zmax - 10:
            continue
        if cz < boot: lab = 4
        elif abs(cz - hip) < 1.6: lab = 3
        elif cz < hip: lab = 2
        elif cy > body_w or cx > front_x + 1.5: lab = 0  # arms and the gun held in front
        else: lab = 1
        UV = []
        for i in (a, bb, c):
            s, tt = st[i][1], st[i][2]
            if st[i][0] and not front: s += sw // 2
            UV.append((s, tt))
        xs = [u[0] for u in UV]; yy = [u[1] for u in UV]
        for y in range(max(min(yy), 0), min(max(yy) + 1, sh)):
            for x in range(max(min(xs), 0), min(max(xs) + 1, sw)):
                (x0, y0), (x1, y1), (x2, y2) = UV
                d = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
                if d == 0: continue
                px, py = x + 0.5, y + 0.5
                w1 = ((px - x0) * (y2 - y0) - (x2 - x0) * (py - y0)) / d
                w2 = ((x1 - x0) * (py - y0) - (px - x0) * (y1 - y0)) / d
                if w1 >= -0.02 and w2 >= -0.02 and w1 + w2 <= 1.02:
                    labels[y * sw + x] = lab
    open(out + '.labels', 'wb').write(bytes(labels))
    cols = {'green': (52, 150, 60), 'red': (190, 36, 36)}
    other = 'red' if tunic == 'green' else 'green'
    target = {1: cols[tunic], 2: cols[other], 3: (40, 30, 24), 4: (70, 44, 30)}
    def nearest(rgb):
        best, bd = 0, 1 << 30
        for i in range(224):
            dr, dg, db = pal[3 * i] - rgb[0], pal[3 * i + 1] - rgb[1], pal[3 * i + 2] - rgb[2]
            dd = dr * dr * 3 + dg * dg * 4 + db * db * 2
            if dd < bd: bd, best = dd, i
        return best
    lut = {}
    def recol(ix, lab):
        key = (ix, lab)
        if key not in lut:
            rr, gg, bb2 = pal[3 * ix:3 * ix + 3]
            l = (rr * 3 + gg * 6 + bb2) / 10 / 255.0
            k = min(0.30 + l * 2.2, 1.35)
            lut[key] = nearest([min(255, int(c * k)) for c in target[lab]])
        return lut[key]
    newskins = []
    for sk in m['skins']:
        o = bytearray(sw * nsh)
        for i in range(sw * sh):
            o[i] = recol(sk[i], labels[i]) if labels[i] else sk[i]
        for y in range(RED_ROWS):
            for x in range(sw):
                o[(sh + y) * sw + x] = nearest([int(c * (0.75 + 0.35 * y / RED_ROWS + 0.1 * math.sin(x * 0.3))) for c in (200, 30, 34)])
        for y in range(WHITE_ROWS):
            for x in range(sw):
                o[(sh + RED_ROWS + y) * sw + x] = nearest([232 - 8 * ((x + y) % 3)] * 3)
        newskins.append(o)
    # --- frames: rigid-fit the head and carry the hat with it
    P0 = [f0[i][:3] for i in head]
    allf = []
    for name, vs in m['frames']:
        R, cp, cq = horn(P0, [vs[i][:3] for i in head])
        hv = [apply(R, cp, cq, q) for q in hat]
        allf.append((name, [v[:3] for v in vs] + hv, [v[3] for v in vs]))
    mins = [min(v[a] for _, vs, _ in allf for v in vs) for a in range(3)]
    maxs = [max(v[a] for _, vs, _ in allf for v in vs) for a in range(3)]
    scale = [(maxs[a] - mins[a]) / 255.0 for a in range(3)]
    nnv = nv + len(hat)
    h = m['h']
    h[2:5] = scale; h[5:8] = mins
    h[8] = max(math.sqrt(dot(v, v)) for _, vs, _ in allf for v in vs)
    h[14] = nsh; h[15] = nnv; h[16] = len(tris) + len(htris)
    body = bytearray(struct.pack(HDR, *h))
    for sk in newskins:
        body += struct.pack('<i', 0) + sk
    for q in st + hst:
        body += struct.pack('<iii', *q)
    for q in tris + htris:
        body += struct.pack('<iiii', *q)
    for name, vs, ns in allf:
        # hat normals: point away from the hat's axis (cheap); use the 'up' normal index 5 otherwise
        packed = [[int(round((v[a] - mins[a]) / scale[a])) for a in range(3)] for v in vs]
        nrm = ns + [5] * len(hat)
        fmin = [min(q[a] for q in packed) for a in range(3)] + [0]
        fmax = [max(q[a] for q in packed) for a in range(3)] + [0]
        body += struct.pack('<i', 0) + bytes(fmin) + bytes(fmax) + name
        for q, n in zip(packed, nrm):
            body += bytes(q + [n])
    open(out, 'wb').write(body)
    print(out, nnv, 'verts', len(tris) + len(htris), 'tris', len(body), 'bytes')

main()
