#!/usr/bin/env python3
"""Build the original Glacier Titan arena and IDPO model for the embedded pak."""
import argparse
import io
import json
import math
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

import numpy as np
from PIL import Image

from build_giant import brush, miptex, nearest, pak_files, read, wad

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "Misc/workshop_assets"))
import mdltool

HEIGHT = 8000  # 250 m at 32 Quake units per metre
LAYOUT_SCALE = HEIGHT / 5120
ARENA_SCALE = 2.5 * LAYOUT_SCALE
# Deck centers. Z is the top of the deck. Maps and the engine agree by way
# of the origin brushes and targetnames, so these can be tuned in one place.
DECK_LAYOUT = [
    (1700, -850, 12),    # ground lift
    (750, -870, 750),    # shin
    (1050, -1690, 1460),  # knuckles
    (750, -1870, 1900),  # gauntlet relay
    (975, -1035, 2640),   # rib conduits
    (1050, -325, 3020),  # chest relay
    (790, 1050, 3600),   # shoulder firing deck
]
DECKS = [
    (round(x * LAYOUT_SCALE), round(y * LAYOUT_SCALE), round(z * LAYOUT_SCALE) if i else z)
    for i, (x, y, z) in enumerate(DECK_LAYOUT)
]


def unpack_model(path):
    raw = path.read_bytes()
    size, kind = struct.unpack_from("<I4s", raw, 12)
    if raw[:4] != b"glTF" or kind != b"JSON":
        raise ValueError("Expected a glTF 2 binary")
    model = json.loads(raw[20:20 + size])
    if "EXT_meshopt_compression" in model.get("extensionsRequired", []):
        raise ValueError("Decode EXT_meshopt_compression before running this script")
    blob = memoryview(raw)[size + 28:]
    mesh = model["meshes"][0]["primitives"][0]

    def accessor(index, width, formats):
        spec = model["accessors"][index]
        view = model["bufferViews"][spec["bufferView"]]
        dtype = np.dtype(formats[spec["componentType"]])
        return np.ndarray(
            (spec["count"], width), dtype, blob,
            offset=view.get("byteOffset", 0) + spec.get("byteOffset", 0),
            strides=(view.get("byteStride", dtype.itemsize * width), dtype.itemsize),
        )

    if len(model.get("skins", [])) != 1:
        raise ValueError("Expected a single rig from Tripo")
    rig = model["skins"][0]
    joint_ids = accessor(mesh["attributes"]["JOINTS_0"], 4, {5121: "u1", 5123: "<u2"})
    weights = accessor(mesh["attributes"]["WEIGHTS_0"], 4, {5121: "u1", 5123: "<u2", 5126: "<f4"}).astype(float)
    weights /= np.maximum(weights.sum(axis=1, keepdims=True), 1e-6)
    inverse_bind = accessor(rig["inverseBindMatrices"], 16, {5126: "<f4"}).reshape(-1, 4, 4).transpose(0, 2, 1)
    positions = accessor(mesh["attributes"]["POSITION"], 3, {5126: "<f4"})
    uv = accessor(mesh["attributes"]["TEXCOORD_0"], 2, {5126: "<f4"})
    faces = accessor(mesh["indices"], 1, {5123: "<u2", 5125: "<u4"}).reshape(-1, 3)
    view = model["bufferViews"][model["images"][0]["bufferView"]]
    offset = view.get("byteOffset", 0)
    skin = Image.open(io.BytesIO(blob[offset:offset + view["byteLength"]])).convert("RGB")
    return positions, uv, faces, skin, model["nodes"], rig["joints"], joint_ids, weights, inverse_bind


def quat_matrix(q):
    x, y, z, w = q
    return np.array([
        [1 - 2*(y*y + z*z), 2*(x*y - w*z), 2*(x*z + w*y)],
        [2*(x*y + w*z), 1 - 2*(x*x + z*z), 2*(y*z - w*x)],
        [2*(x*z - w*y), 2*(y*z + w*x), 1 - 2*(x*x + y*y)],
    ])


def axis_rotation(axis, degrees):
    q = np.zeros(4)
    a = math.radians(degrees) * .5
    q[axis], q[3] = math.sin(a), math.cos(a)
    return quat_matrix(q)


def skin_poses(positions, nodes, joints, joint_ids, weights, inverse_bind):
    # Rig moves in glTF axes (+X forward, +Y up, +Z lateral). Convert
    # these world-space directions to each joint's bind axes for posing.
    rest_local = []
    parents = {}
    names = {}
    for i, node in enumerate(nodes):
        local = np.eye(4)
        local[:3, :3] = quat_matrix(node.get("rotation", (0, 0, 0, 1))) @ np.diag(node.get("scale", (1, 1, 1)))
        local[:3, 3] = node.get("translation", (0, 0, 0))
        if "matrix" in node:
            local = np.asarray(node["matrix"]).reshape(4, 4).T.copy()
        rest_local.append(local)
        names[node.get("name", "").split(":")[-1]] = i
        parents.update((child, i) for child in node.get("children", []))

    def hierarchy(locals):
        worlds = {}
        def visit(i):
            if i not in worlds:
                worlds[i] = visit(parents[i]) @ locals[i] if i in parents else locals[i]
            return worlds[i]
        return np.array([visit(i) for i in range(len(locals))])

    rest = hierarchy(rest_local)
    homogeneous = np.column_stack((positions, np.ones(len(positions))))
    poses = []
    # Torso pitch, yaw, arm swing, elbow curl, chin, torso drop.
    # Boardable parts translate only a short distance in game; the arms
    # do most of the work in the wind-up and strike.
    sequences = {
        "stand": [(0,0,0,0,0,0), (1,-1,2,0,-1,0), (0,0,0,0,0,0), (-1,1,-2,1,1,0)],
        "charge": [(-2,1,9,14,-2,0), (-6,3,20,27,-4,0), (-9,4,26,34,-6,0)],
        "strike": [(10,-5,33,9,8,0), (6,-2,16,3,4,-.015), (1,0,2,0,0,0)],
        "fall": [(3,0,2,8,5,-.01), (9,2,-9,6,11,-.035),
                 (18,4,-18,4,17,-.065), (30,6,-27,2,24,-.125)],
    }
    for prefix, keys in sequences.items():
        for frame, (pitch, yaw, swing, elbow, chin, drop) in enumerate(keys, start=1):
            local = [m.copy() for m in rest_local]
            def turn(name, axis, degrees):
                i = names[name]
                basis = rest[i, :3, :3]
                tilt = np.linalg.solve(basis, axis_rotation(axis, degrees) @ basis)
                local[i][:3, :3] = local[i][:3, :3] @ tilt
            turn("Spine", 2, -pitch)
            turn("Spine1", 1, yaw)
            turn("Head", 2, -chin)
            for side in ("Left", "Right"):
                turn(side + "Arm", 2, swing)
                turn(side + "ForeArm", 2, elbow)
            i = names["Spine"]
            local[i][:3, 3] += np.linalg.solve(rest[parents[i], :3, :3], (0, drop, 0))
            transforms = hierarchy(local)[joints] @ inverse_bind
            points = (np.einsum("nkij,nj->nki", transforms[joint_ids], homogeneous) * weights[:, :, None]).sum(axis=1)
            # Preserve winding while mapping left and up to Quake Y and Z.
            points = points[:, [0, 2, 1]]
            points[:, 1] *= -1
            poses.append((f"{prefix}{frame}", points))

    # Measure the evaluated rig so the height in the final MDL, including
    # its tallest pose, stays at the authored size.
    floor = min(points[:, 2].min() for _, points in poses)
    ceiling = max(points[:, 2].max() for _, points in poses)
    scale = HEIGHT / (ceiling - floor)
    for name, points in poses:
        points[:, 2] -= floor
        yield name, points * scale


def write_obj(path, points, uv, faces):
    with path.open("w") as out:
        for x, y, z in points:
            print(f"v {x:.4f} {y:.4f} {z:.4f}", file=out)
        for u, v in uv:
            print(f"vt {u:.6f} {1 - v:.6f}", file=out)
        for face in faces:
            print("f", *(f"{i}/{i}" for i in face.astype(int) + 1), file=out)


def write_model(source, stage, out, palette):
    points, uv, faces, skin, *rig = unpack_model(source)
    spec = dict(frames=[], frame_names=[], skins=["skin.png"], fullbright="emission.png")
    skin = skin.resize((1024, 1024), Image.Resampling.LANCZOS)
    rgb = np.asarray(skin, dtype=float)
    red, green, blue = rgb.transpose(2, 0, 1)
    emission = np.clip((np.minimum(red, blue) - 1.65 * green - 27) / 88, 0, 1)
    skin.save(out / "glacier_titan.mdl_0.png", optimize=True)
    glow = Image.fromarray(np.uint8(rgb * emission[:, :, None]))
    glow.save(out / "glacier_titan.mdl_0_glow.png", optimize=True)
    # A low-colour fallback skin for clients with external textures disabled.
    skin.resize((512, 512)).quantize(colors=128).convert("RGB").save(stage / "skin.png")
    Image.fromarray(np.uint8(emission * 255)).resize((512, 512)).save(stage / "emission.png")
    for name, posed in skin_poses(points, *rig):
        spec["frames"].append(name + ".obj")
        spec["frame_names"].append(name)
        write_obj(stage / spec["frames"][-1], posed, uv, faces)
    (stage / "titan.json").write_text(json.dumps(spec))
    mdltool.build(stage / "titan.json", out / "glacier_titan.mdl", palette)


def write_relays(stage, out, palette, albedo):
    # An octagonal stone and lost-tech socket, facing forward on the body.
    angles = np.arange(8) * math.pi / 4 + math.pi / 8
    rings = [(-48, 32), (-21, 49), (14, 49), (26, 38)]
    points = np.array([(x, math.cos(a) * r, math.sin(a) * r) for x, r in rings for a in angles])
    uv = np.column_stack((.5 + points[:, 1] / 108, .5 - points[:, 2] / 108))
    tris = []
    for ring in range(3):
        for i in range(8):
            a, b = ring*8 + i, ring*8 + ((i+1) % 8)
            tris.extend(((a, b, a+8), (b, b+8, a+8)))
    tris.extend((24, 24+i, 25+i) for i in range(1, 7))
    tris.extend((0, i+1, i) for i in range(1, 7))
    write_obj(stage / "relay.obj", points * 1.45, uv, np.array(tris))

    active = Image.open(albedo).convert("RGB").resize((256, 256), Image.Resampling.LANCZOS)
    rgb = np.asarray(active, dtype=float)
    red, green, blue = rgb.transpose(2, 0, 1)
    emission = np.clip((np.minimum(red, blue) - 1.50 * green - 22) / 74, 0, 1)
    # This reuses the exact same material under both states, with the
    # powered crystal and channels darkened while the shield is closed.
    shielded = Image.fromarray(np.uint8(rgb * (1 - .79 * emission[:, :, None])))
    Image.fromarray(np.uint8(rgb * emission[:, :, None])).save(out / "relay.mdl_0_glow.png", optimize=True)
    for i, skin in enumerate((active, shielded)):
        skin.resize((128, 128), Image.Resampling.LANCZOS).quantize(colors=144).convert("RGB").save(stage / f"relay{i}.png")
        skin.save(out / f"relay.mdl_{i}.png", optimize=True)
    spec = dict(frames=["relay.obj"], frame_names=["relay1"], skins=["relay0.png", "relay1.png"])
    (stage / "relay.json").write_text(json.dumps(spec))
    mdltool.build(stage / "relay.json", out / "relay.mdl", palette)


def entity(classname, **keys):
    return "\n".join(["{", f'"classname" "{classname}"',
                      *(f'"{k}" "{v}"' for k, v in keys.items()), "}"])


def socket_brush(x, y, z, lower, upper, sides, cap, yaw=0):
    """Beveled octagonal brush with independent side and horizontal UVs."""
    corners = ((-1,-.66),(-.72,-1),(.72,-1),(1,-.66),(1,.66),(.72,1),(-.72,1),(-1,.66))
    cs, sn = math.cos(yaw), math.sin(yaw)
    def ring(spec):
        height, width, depth, shift = spec
        ring = []
        for u, v in corners:
            forward, left = shift + u*width, v*depth
            ring.append((x + forward*cs - left*sn, y + forward*sn + left*cs, z + height))
        return ring
    low, high = ring(lower), ring(upper)
    def face(a, b, c, tex):
        return " ".join("( " + " ".join(f"{v:.3f}" for v in p) + " )" for p in (a,b,c)) + " " + tex
    faces = [face(low[0], low[1], low[2], sides), face(high[2], high[1], high[0], cap)]
    for i in range(8):
        faces.append(face(low[i], high[i], low[(i+1) % 8], sides))
    return "{\n" + "\n".join(faces) + "\n}"


def mount_lumps(pal, assets):
    out = assets / "textures/giant_glacier"
    out.mkdir(parents=True, exist_ok=True)
    source = REPO / "Misc/titan_assets"
    band = Image.open(source / "lift-fascia.png").convert("RGB").resize((256, 256), Image.Resampling.LANCZOS)
    plate = Image.open(source / "relay-albedo.png").convert("RGB").resize((256, 256), Image.Resampling.LANCZOS)
    lumps = []
    for name, image in (("titan_fascia", band), ("titan_stone", band.crop((0,0,256,74)).resize((256,256))),
                        ("titan_rune", plate)):
        rgb = np.asarray(image, dtype=float)
        r, g, b = rgb.transpose(2, 0, 1)
        emission = np.clip((np.minimum(r, b) - 1.5*g - 22) / 65, 0, 1)
        image.save(out / (name + ".png"), optimize=True)
        if name != "titan_stone":
            Image.fromarray(np.uint8(rgb * emission[:, :, None])).save(out / (name + "_glow.png"), optimize=True)
        reduced = image.resize((64,64), Image.Resampling.LANCZOS).quantize(colors=96).convert("RGB")
        cache = {c: nearest(pal,c) for c in set(reduced.getdata())}
        lumps.append((name, miptex(name, 64, 64, bytes(cache[c] for c in reduced.getdata()))))
    return lumps


def socket_mounts(bind):
    # Locate the nearest forward stone around each mount. Store that point
    # in the map so the server can reuse the same bind-pose attachment.
    result = []
    for x, y, z in DECKS:
        dz = bind[:, 2] - (z - 88)
        dy = bind[:, 1] - y
        candidates = np.argsort(dy * dy + dz * dz)[:32]
        best = candidates[np.argmax(bind[candidates, 0])]
        result.append(tuple(round(v) for v in bind[best]))
    return result


def write_arena(stage, pal, assets, bind):
    # Original block masonry, packed into the BSP as miptextures.
    names = {"ice_floor": (75, 110, 139), "ice_wall": (65, 96, 125),
             "forge": (70, 57, 70), "forge_band": (137, 86, 138)}
    textures = []
    for name, rgb in names.items():
        colors = [nearest(pal, [max(0, c + d) for c in rgb]) for d in (-31, -15, -7, 0, 7, 18)]
        pixels = []
        for y in range(64):
            for x in range(64):
                row = y // 16
                col = (x + 16 * (row % 2)) // 32
                border = y % 16 == 0 or (x + 16 * (row % 2)) % 32 == 0
                stone = (5 * row + 7 * col) % 3 + ((x * 11 + y * 23) ^ (x * y >> 3)) % 3 + 1
                pixels.append(colors[0 if border else stone])
        textures.append((name, miptex(name, 64, 64, bytes(pixels))))
    textures.extend(mount_lumps(pal, assets))
    (stage / "titan.wad").write_bytes(wad(textures))

    pieces = ['{\n"classname" "worldspawn"\n"message" "Glacier Titan - The Heart of the Ice"\n'
              '"wad" "titan.wad"\n"_minlight" "78"\n"fog" "0.00512 0.21 0.29 0.43"']
    def world_brush(x0, y0, z0, x1, y1, z1, tex, scale):
        coords = (x0, y0, z0, x1, y1, z1)
        return brush(*(round(p * ARENA_SCALE) for p in coords), tex, scale * ARENA_SCALE)

    x0, y0, x1, y1, top = -1900, -1750, 2200, 1750, 2640
    pieces += [
        world_brush(x0-64, y0-64, -64, x1+64, y1+64, 0, "ice_floor", 4),
        world_brush(x0-64, y0-64, top, x1+64, y1+64, top+64, "ice_wall", 7),
        world_brush(x0-64, y0-64, 0, x0, y1+64, top, "ice_wall", 7),
        world_brush(x1, y0-64, 0, x1+64, y1+64, top, "ice_wall", 7),
        world_brush(x0, y0-64, 0, x1, y0, top, "ice_wall", 7),
        world_brush(x0, y1, 0, x1, y1+64, top, "ice_wall", 7),
    ]
    # Staggered ice buttresses and horizontal strata frame the forge.
    for i, x in enumerate(range(-1600, 1850, 470)):
        for side in (-1, 1):
            y = side * 1650
            for tier in range(3):
                w = 176 - 39 * tier + 16 * ((i + tier) % 3)
                depth = 208 - tier * 36
                pieces.append(world_brush(x-w, y-depth, tier*650, x+w, y+depth,
                                    (tier+1)*650, "ice_wall", 5))
    for y in (-950, 0, 950):
        pieces.append(world_brush(-1760, y-135, 0, -1350, y+135, 1760, "ice_wall", 5))
        pieces.append(world_brush(-1755, y-145, 940, -1340, y+145, 981, "forge_band", 3))
    for x in (555, 1050, 1545):
        for y in (-1020, 1020):
            pieces.append(world_brush(x-100, y-100, 0, x+100, y+100, 148, "forge", 3))
    pieces.append("}")
    mounts = socket_mounts(bind)
    for i, ((x, y, z), (ax, ay, az)) in enumerate(zip(DECKS, mounts)):
        fascia = "titan_fascia 0 0 0 2.4 1.6"
        stone = "titan_stone 0 0 0 2.5 2.5"
        pieces.append('{\n"classname" "func_wall"\n' + f'"targetname" "titan_deck_{i}"')
        if i:
            # An armor shoe fitted to the sampled stone surface, then a
            # tapered socket neck extending from the shoe into the deck.
            root_x, root_y = min(ax - 87, x - 184), ay
            dx, dy = x - root_x, y - root_y
            yaw = math.atan2(dy, dx)
            half = math.hypot(dx, dy) * .5
            pieces += [
                socket_brush(root_x, root_y, z-64, (-66, 101, 76, 30),
                             (40, 113, 104, 45), stone, fascia, yaw),
                socket_brush((x+root_x)*.5, (y+root_y)*.5, z,
                             (-109, half+17, 61, 0), (-38, half+52, 96, 0), fascia, stone, yaw),
            ]
        else:
            pieces.append(socket_brush(x, y, z, (-42, 149, 210, 0), (-8, 172, 226, 0), stone, fascia))
        pieces += [
            socket_brush(x, y, z, (-50, 155, 205, 0), (-16, 181, 232, 0), fascia, stone),
            socket_brush(x, y, z, (-16, 181, 232, 0), (0, 176, 225, 0), stone, stone),
        ]
        # Local rune inlay. The receiver on the final deck marks the inward
        # firing position. The other inlays mark the six launch triggers.
        px, py = (x+16, y-185) if i == len(DECKS)-1 else (x+95, y)
        rune = f"titan_rune {32 - px/2:.2f} {32 + py/2:.2f} 0 2 2"
        pieces += [
            socket_brush(px, py, z, (-2, 62, 61, 0), (3, 55, 54, 0), fascia, rune),
            brush(x-8, y-8, z-8, x+8, y+8, z+8, "origin"), "}",
        ]
        if i:
            pieces.append(entity("info_notnull", targetname=f"titan_mount_{i}", origin=f"{ax} {ay} {az}"))
    for i, (x, y) in enumerate(((4150, 0), (4080, -240), (4080, 240), (3970, 0))):
        pieces.append(entity("info_player_start" if i == 0 else "info_player_coop",
                             origin=f"{round(x*LAYOUT_SCALE)} {round(y*LAYOUT_SCALE)} 28", angles="-29 180 0"))
    for x, y in [(1350,-1400),(1350,1400),(2390,875),(2390,-875),(3675,990),(3675,-990)]:
        pieces.append(entity("item_health", origin=f"{round(x*LAYOUT_SCALE)} {round(y*LAYOUT_SCALE)} 30", spawnflags=2))
    for side in (-1, 1):
        pieces.append(entity("item_armor2", origin=f"{round(3980*LAYOUT_SCALE)} {round(side*315*LAYOUT_SCALE)} 30"))
    for x, y, z in [(730,0,550),(900,-1000,1250),(900,1000,1250),(-675,0,2100),(800,0,2130),(1620,0,820)]:
        pieces.append(entity("light", origin=f"{round(x*ARENA_SCALE)} {round(y*ARENA_SCALE)} {round(z*ARENA_SCALE)}",
                             light=round(1220 * LAYOUT_SCALE), delay=2))
    (stage / "giant_glacier.map").write_text("\n".join(pieces) + "\n")


def write_sounds(out):
    out.mkdir(parents=True, exist_ok=True)
    rng = np.random.default_rng(424)
    rate = 22050
    for name, duration in (("charge", 2.5), ("strike", .90)):
        t = np.arange(int(rate * duration)) / rate
        if name == "charge":
            phase = 2 * np.pi * (44*t + 32*t**2)
            signal = .54*np.sin(phase) + .17*np.sin(2*phase) + .12*np.sin(3*phase)
            signal *= np.minimum(t*12, 1) * np.minimum((duration-t)*9, 1) * (.31+.55*t/duration)
        else:
            noise = np.convolve(rng.normal(0, 1, len(t)), np.ones(25)/25, mode="same")
            signal = (.42*np.sin(2*np.pi*(79*t - 27*t*t)) + .6*noise) * np.exp(-6*t) * np.minimum(t*180, 1)
        with wave.open(str(out / (name + ".wav")), "wb") as audio:
            audio.setparams((1, 2, rate, 0, "NONE", "not compressed"))
            audio.writeframes((np.clip(signal, -1, 1) * 32767).astype("<i2").tobytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("decoded_glb", type=Path)
    parser.add_argument("--pak", type=Path, required=True, help="local Quake pak supplying the palette")
    parser.add_argument("--tools", type=Path, required=True, help="directory containing ericw-tools qbsp and light")
    args = parser.parse_args()
    tools = args.tools.resolve()
    pal = read(pak_files(args.pak), "gfx/palette.lmp")
    assets = REPO / "Misc/vq_pak"
    out = assets / "progs/titan"
    out.mkdir(parents=True, exist_ok=True)
    write_sounds(assets / "sound/titan")
    with tempfile.TemporaryDirectory() as path:
        stage = Path(path)
        palette = stage / "palette.lmp"
        palette.write_bytes(pal)
        write_model(args.decoded_glb, stage, out, palette)
        write_relays(stage, out, palette, REPO / "Misc/titan_assets/relay-albedo.png")
        points, _, _, _, *rig = unpack_model(args.decoded_glb)
        _, bind = next(skin_poses(points, *rig))
        write_arena(stage, pal, assets, bind)
        bsp = "giant_glacier.bsp"
        subprocess.run([tools / "qbsp", "-bsp2", "-worldextent", "65536", "-wadpath", stage, "giant_glacier.map", bsp], cwd=stage, check=True)
        subprocess.run([tools / "vis", "-fast", bsp], cwd=stage, check=True)
        subprocess.run([tools / "light", bsp], cwd=stage, check=True)
        (assets / "maps" / bsp).write_bytes((stage / bsp).read_bytes())


if __name__ == "__main__":
    main()
