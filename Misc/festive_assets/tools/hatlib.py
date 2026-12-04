"""Shared bits for the festive models: MDL read/write with float frames, Horn rigid fit, the hat."""
import math, struct, os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'workshop_assets'))  # mdltool.py
import mdltool

HDR = '<4si3f3ff3fiiiiiiiif'

def sub(a, b): return [a[i] - b[i] for i in range(3)]
def dot(a, b): return sum(a[i] * b[i] for i in range(3))

def horn(P, Q):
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
    N = [[xx + yy + zz, yz - zy, zx - xz, xy - yx], [yz - zy, xx - yy - zz, xy + yx, zx + xz],
         [zx - xz, xy + yx, -xx + yy - zz, yz + zy], [xy - yx, zx + xz, yz + zy, -xx - yy + zz]]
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
    return lambda p: [sum(R[i][j] * (p[j] - cp[j]) for j in range(3)) + cq[i] for i in range(3)]

def hat_mesh(base, r, height, lean, nv, sw, rows_t0, rows_n, K=8):
    """Cone hat with a fur band and a pompom, base centre `base`, z up, leaning towards -x.
    Its texture is `rows_n` skin rows starting at t=rows_t0: fabric above, fur in the bottom 40%."""
    rings = [(r * 1.12, -0.07 * height), (r * 1.12, 0.11 * height), (r * 0.62, 0.45 * height), (r * 0.30, 0.83 * height)]
    leans = [0, 0, lean * 0.15, lean * 0.45]
    verts = []
    for k, (rad, z) in enumerate(rings):
        for j in range(K):
            a = 2 * math.pi * j / K
            verts.append([base[0] + leans[k] + rad * math.cos(a), base[1] + rad * math.sin(a), base[2] + z])
    tip = [base[0] + lean, base[1], base[2] + height]
    verts.append(tip)
    pr = max(1.2, r * 0.32)
    for d in ((1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)):
        verts.append([tip[i] + d[i] * pr for i in range(3)])
    fur0 = rows_t0 + int(rows_n * 0.62); fur1 = rows_t0 + rows_n - 1
    fab = lambda f: rows_t0 + int(f * (rows_n * 0.58))
    s_of = lambda j: int(j * (sw - 1) / K)
    st = []
    for k in range(4):
        for j in range(K):
            st.append([0, s_of(j), fur1 if k == 0 else fur0 if k == 1 else fab(0.75 if k == 2 else 0.25)])
    st.append([0, s_of(K // 2), fab(0.0)])
    for j in range(6):
        st.append([0, s_of(j + 1), (fur0 + fur1) // 2])
    tris = []
    ring = lambda k, j: nv + k * K + (j % K)
    for k in range(3):
        for j in range(K):
            a0, a1, c0, c1 = ring(k, j), ring(k, j + 1), ring(k + 1, j), ring(k + 1, j + 1)
            tris += [[1, a0, c0, a1], [1, a1, c0, c1]]
    t = nv + 4 * K
    for j in range(K):
        tris.append([1, ring(3, j), t, ring(3, j + 1)])
    for j in range(1, K - 1):
        tris.append([1, ring(0, 0), ring(0, j + 1), ring(0, j)])
    p = t + 1
    for (x, y) in ((0, 2), (2, 1), (1, 3), (3, 0)):
        tris.append([1, p + x, p + 4, p + y])
        tris.append([1, p + y, p + 5, p + x])
    return verts, st, tris

def write_mdl(path, h, skins, sw, sh, st, tris, frames, norms=None):
    """frames: [(name16bytes, [[x,y,z],...])]; normals recomputed."""
    allv = [v for _, vs in frames for v in vs]
    mins = [min(v[a] for v in allv) for a in range(3)]
    maxs = [max(v[a] for v in allv) for a in range(3)]
    scale = [max((maxs[a] - mins[a]) / 255.0, 1e-4) for a in range(3)]
    h = list(h)
    h[2:5] = scale; h[5:8] = mins
    h[8] = max(math.sqrt(dot(v, v)) for v in allv)
    h[12] = len(skins); h[13] = sw; h[14] = sh; h[15] = len(st); h[16] = len(tris); h[17] = len(frames)
    an = mdltool.anorms()
    body = bytearray(struct.pack(HDR, *h))
    for sk in skins:
        body += struct.pack('<i', 0) + bytes(sk)
    for q in st: body += struct.pack('<iii', *q)
    for q in tris: body += struct.pack('<iiii', *q)
    for name, vs in frames:
        acc = [[0.0, 0.0, 0.0] for _ in vs]
        for _, a, b, c in tris:
            e1 = sub(vs[b], vs[a]); e2 = sub(vs[c], vs[a])
            n = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]]
            for i in (a, b, c):
                for k in range(3): acc[i][k] -= n[k]  # Quake winding is clockwise
        packed = []
        for v, n in zip(vs, acc):
            l = math.sqrt(dot(n, n)) or 1
            n = [x / l for x in n]
            ni = max(range(162), key=lambda j: dot(n, an[j]))
            packed.append([min(255, max(0, int(round((v[a] - mins[a]) / scale[a])))) for a in range(3)] + [ni])
        fmin = [min(q[a] for q in packed) for a in range(3)] + [0]
        fmax = [max(q[a] for q in packed) for a in range(3)] + [0]
        body += struct.pack('<i', 0) + bytes(fmin) + bytes(fmax) + name
        for q in packed: body += bytes(q)
    open(path, 'wb').write(body)
    return len(body)

def read_mdl(path):
    """header, skins(bytes), sw, sh, st, tris, frames [(name16, verts float)] (simple frames only)."""
    d = open(path, 'rb').read()
    h = list(struct.unpack_from(HDR, d, 0))
    m = mdltool.parse(path)
    off = struct.calcsize(HDR)
    # frame names as raw 16 bytes
    frames = []
    for name, verts in m['frames']:
        frames.append((name.encode()[:15].ljust(16, b'\0'), [list(v) for v in verts]))
    return h, [bytearray(s) for s in m['skins']], m['sw'], m['sh'], [list(s) for s in m['st']], [list(t) for t in m['tris']], frames

def palette(path):
    raw = open(path, 'rb').read()
    return [tuple(raw[i * 3:i * 3 + 3]) for i in range(256)]

def quantize_img(im, pal, allow_fb=False):
    """PIL RGB image -> palette indices (0..223 unless allow_fb)."""
    n = 255 if allow_fb else 224
    cache = {}
    out = bytearray()
    for px in im.getdata():
        px = px[:3]
        if px not in cache:
            best, bd = 0, 1 << 30
            for i in range(n):
                p = pal[i]
                dd = (p[0] - px[0]) ** 2 * 3 + (p[1] - px[1]) ** 2 * 4 + (p[2] - px[2]) ** 2 * 2
                if dd < bd: bd, best = dd, i
            cache[px] = best
        out.append(cache[px])
    return out
