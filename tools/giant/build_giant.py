#!/usr/bin/env python3
"""Builds the giant spike's game data into run/id1 (never into the repo):

  progs/giant_hknight.mdl  the progs' hknight.mdl with its vertex scale multiplied (entity scale on
                           the wire stops near 16x, so the size is baked into the model)
  maps/giant.bsp           a wide flat plain under a sky box, from giant.map written here

Usage: tools/giant/build_giant.py [--height 6400] [--half 14000] [--sky 12000] [--run run]
The pak is read from run/id1/pak0.pak; ericw-tools comes from tools/agartha/ericw-tools.nix (as the
Agartha kit builds it) unless GIANT_TOOLS names a directory holding qbsp and light.
"""
from __future__ import annotations

import argparse
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
STOCK_HEIGHT = 102.76  # hknight.mdl, lowest to highest vertex over all frames (sv_giant.c agrees)


def pak_files(path):
    d = open(path, "rb").read()
    magic, off, ln = struct.unpack("<4sii", d[:12])
    assert magic == b"PACK", path
    out = {}
    for i in range(ln // 64):
        n, o, l = struct.unpack("<56sii", d[off + i * 64:off + i * 64 + 64])
        out[n.split(b"\0")[0].decode()] = (d, o, l)
    return out


def read(files, name):
    d, o, l = files[name]
    return d[o:o + l]


def scale_mdl(src: bytes, factor: float) -> bytes:
    b = bytearray(src)
    assert b[:4] == b"IDPO"
    vals = list(struct.unpack_from("<3f3ff3f", b, 8))
    for i in range(6):  # scale and scale_origin
        vals[i] *= factor
    vals[6] *= factor  # bounding radius
    for i in range(7, 10):  # eye position
        vals[i] *= factor
    struct.pack_into("<3f3ff3f", b, 8, *vals)
    return bytes(b)


def miptex(name: str, w: int, h: int, pix: bytes) -> bytes:
    """A WAD2 miptex lump with all four levels (box-filtered by picking every 2^n-th texel)."""
    levels = [pix]
    for m in range(1, 4):
        s = 1 << m
        levels.append(bytes(pix[y * s * w + x * s] for y in range(h // s) for x in range(w // s)))
    head = struct.pack("<16sII", name.encode(), w, h)
    offs, pos = [], 40
    for lv in levels:
        offs.append(pos)
        pos += len(lv)
    return head + struct.pack("<4I", *offs) + b"".join(levels)


def wad(lumps):
    body, infos, pos = b"", b"", 12
    for name, data in lumps:
        infos += struct.pack("<iiibbh16s", pos, len(data), len(data), 0x44, 0, 0, name.encode())
        body += data
        pos += len(data)
    return struct.pack("<4sii", b"WAD2", len(lumps), pos) + body + infos


def nearest(pal, rgb):
    return min(range(224), key=lambda i: sum((pal[i * 3 + k] - rgb[k]) ** 2 for k in range(3)))  # 224+ are fullbright


def textures(pal):
    # a dusty plain with a faint grid every 256 units (texture scale 4) and a brighter line every 512
    w = h = 128
    dirt = [nearest(pal, (96 + d, 84 + d, 64 + d)) for d in (-10, -4, 0, 6)]
    line, major = nearest(pal, (128, 114, 88)), nearest(pal, (150, 136, 104))
    ground = bytearray(w * h)
    for y in range(h):
        for x in range(w):
            c = dirt[((x * 7 + y * 13) ^ (x * y >> 3)) % 4]
            if x % 64 == 0 or y % 64 == 0:
                c = line
            if x == 0 or y == 0:
                c = major
            ground[y * w + x] = c
    # sky: a plain gradient (the left half, the cloud layer, is all index 0, which shows the backdrop through)
    sky = bytearray(256 * 128)
    for y in range(128):
        back = nearest(pal, (150 - y // 2, 170 - y // 3, 200 - y // 4))
        for x in range(256):
            sky[y * 256 + x] = back if x >= 128 else 0
    return [("giant_ground", miptex("giant_ground", w, h, bytes(ground))), ("sky_giant", miptex("sky_giant", 256, 128, bytes(sky)))]


def brush(x0, y0, z0, x1, y1, z1, tex, scale=1.0):
    t = "%s 0 0 0 %g %g" % (tex, scale, scale)
    return "\n".join([
        "{",
        "( %d 0 0 ) ( %d 1 0 ) ( %d 0 1 ) %s" % (x0, x0, x0, t),
        "( %d 0 0 ) ( %d 0 1 ) ( %d 1 0 ) %s" % (x1, x1, x1, t),
        "( 0 %d 0 ) ( 0 %d 1 ) ( 1 %d 0 ) %s" % (y0, y0, y0, t),
        "( 0 %d 0 ) ( 1 %d 0 ) ( 0 %d 1 ) %s" % (y1, y1, y1, t),
        "( 0 0 %d ) ( 1 0 %d ) ( 0 1 %d ) %s" % (z0, z0, z0, t),
        "( 0 0 %d ) ( 0 1 %d ) ( 1 0 %d ) %s" % (z1, z1, z1, t),
        "}"])


def write_map(path, half, sky):
    t = 64
    parts = [
        '{\n"classname" "worldspawn"\n"message" "Giant plain"\n"wad" "giant.wad"\n"_minlight" "70"\n'
        '"_sunlight" "220"\n"_sunlight_mangle" "30 -50 0"\n"_sunlight2" "90"',
        brush(-half, -half, -t, half, half, 0, "giant_ground", 4.0),  # the plain, its top at z 0
        brush(-half - t, -half - t, -t, -half, half + t, sky, "sky_giant"),
        brush(half, -half - t, -t, half + t, half + t, sky, "sky_giant"),
        brush(-half, -half - t, -t, half, -half, sky, "sky_giant"),
        brush(-half, half, -t, half, half + t, sky, "sky_giant"),
        brush(-half - t, -half - t, sky, half + t, half + t, sky + t, "sky_giant"),
        "}",
        # the player starts in the middle, looking east toward where the giant begins its circle
        '{\n"classname" "info_player_start"\n"origin" "0 0 32"\n"angle" "0"\n}',
    ]
    open(path, "w").write("\n".join(parts) + "\n")


def tool_dir():
    if os.environ.get("GIANT_TOOLS"):
        return os.environ["GIANT_TOOLS"]
    out = subprocess.run(["nix-build", "--no-out-link", "-E", "import %s" % os.path.join(REPO, "tools", "agartha", "ericw-tools.nix")],
                         capture_output=True, text=True)
    if out.returncode:
        # the Agartha kit lives on its own branch; fall back to a sibling worktree's copy
        alt = os.path.expanduser("~/code/Quakespasm-VR-agartha/tools/agartha/ericw-tools.nix")
        out = subprocess.run(["nix-build", "--no-out-link", "-E", "import %s" % alt], capture_output=True, text=True)
    if out.returncode:
        sys.exit("ericw-tools: " + out.stderr[-800:])
    return os.path.join(out.stdout.strip().splitlines()[-1], "bin")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--height", type=float, default=6400, help="giant height in units (32 a metre: 6400 is about 200 m)")
    ap.add_argument("--half", type=int, default=14000, help="half the plain's width")
    ap.add_argument("--sky", type=int, default=12000, help="sky height")
    ap.add_argument("--run", default=os.path.join(REPO, "run"))
    a = ap.parse_args()
    id1 = os.path.join(a.run, "id1")
    files = pak_files(os.path.join(id1, "pak0.pak"))
    factor = a.height / STOCK_HEIGHT
    os.makedirs(os.path.join(id1, "progs"), exist_ok=True)
    os.makedirs(os.path.join(id1, "maps"), exist_ok=True)
    open(os.path.join(id1, "progs", "giant_hknight.mdl"), "wb").write(scale_mdl(read(files, "progs/hknight.mdl"), factor))
    print("giant_hknight.mdl: %.1fx, %.0f units tall" % (factor, a.height))
    maps = os.path.join(id1, "maps")
    open(os.path.join(maps, "giant.wad"), "wb").write(wad(textures(read(files, "gfx/palette.lmp"))))
    mp, bsp = os.path.join(maps, "giant.map"), os.path.join(maps, "giant.bsp")
    write_map(mp, a.half, a.sky)
    tools = tool_dir()
    for cmd in ([os.path.join(tools, "qbsp"), "-bsp2", "-worldextent", "65536", "-wadpath", maps, mp, bsp], [os.path.join(tools, "light"), "-extra", bsp]):
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            sys.exit("%s failed:\n%s" % (cmd[0], (r.stdout + r.stderr)[-2000:]))
    print("giant.bsp: %d bytes" % os.path.getsize(bsp))


if __name__ == "__main__":
    main()
